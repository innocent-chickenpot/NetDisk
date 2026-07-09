# 服务端 Epoll + 线程池 实现详解

## 一、整体架构概览

```
                        ┌──────────────────────────────┐
                        │        main()                 │
                        │  TcpKernel::Open(port)        │
                        │  TcpKernel::EventLoop()       │
                        └──────────┬───────────────────┘
                                   │
              ┌────────────────────┼────────────────────┐
              │                    │                    │
              ▼                    ▼                    ▼
     ┌────────────┐     ┌──────────────┐      ┌──────────────┐
     │  CMysql    │     │ TcpKernel    │      │ Block_Epoll  │
     │  (数据库)   │     │ (核心调度)    │      │ _Net (网络层) │
     └────────────┘     └──────┬───────┘      └──────┬───────┘
                               │                     │
                               │ 持有指针，设置回调     │
                               ├────────────────────►│
                               │                     │
                               ▼                     ▼
                        ┌──────────┐         ┌──────────────┐
                        │ CLogic   │         │ thread_pool  │
                        │ (业务逻辑) │         │ (线程池)      │
                        └──────────┘         └──────────────┘
```

**设计理念**：分层解耦。网络层只负责收发字节流，不关心业务含义；业务层只处理协议逻辑，不关心网络细节。两者通过**静态回调函数 + 函数指针数组**连接。

---

## 二、核心设计决策

### 2.1 为什么选择 Epoll LT + EPOLLONESHOT？

| 选项 | 决策 | 原因 |
|------|------|------|
| LT vs ET | **LT（水平触发）** | LT 只要缓冲区有数据就反复通知，不会因为某次没读完而丢事件。ET 需要循环读到 EAGAIN，编程更容易出错。 |
| EPOLLONESHOT | **开启** | 每个 socket 被通知一次后自动从 epoll 监听中移除，直到数据处理完再重新注册。保证同一时刻只有一个线程操作同一个 socket，避免并发问题。 |
| 阻塞 vs 非阻塞 | **listenfd 非阻塞，clientfd 阻塞** | listenfd 用非阻塞避免 accept 惊群；clientfd 用阻塞模式简化接收逻辑（靠 EPOLLONESHOT 保证不阻塞其他连接） |

### 2.2 为什么接收和处理分离到不同线程？

```
传统单线程模型：
  epoll_wait → recv → 处理业务(可能耗时) → 重新注册 → epoll_wait
  问题：处理业务慢会阻塞其他连接的数据接收

本项目模型：
  epoll_wait → 提交 recv_task 到线程池 → 立即返回继续 epoll_wait
  线程A: recv_task → 收数据 → 提交 Buffer_Deal 到线程池
  线程B: Buffer_Deal → m_recv_callback → CLogic 业务处理
```

**好处**：网络 I/O 和业务处理完全解耦。即使某个请求的业务处理很慢（如大文件读写），也不影响其他连接的收包。

### 2.3 为什么用函数指针数组做协议分发？

```cpp
// TcpKernel::DealData 核心：O(1) 时间复杂度
PackType type = *(PackType*)szbuf;                // 取前4字节作为协议类型
int index = type - _DEF_PACK_BASE;                // 偏移映射到 0~99
PFUN pf = m_netPackMAP[index];                    // 函数指针数组查找
if (pf) (m_logic->*pf)(clientfd, szbuf, nlen);   // 成员函数指针调用
```

对比 switch-case：
- switch-case 也是跳转表，但函数指针数组语义更清晰
- 新增协议只需加一行 `NetPackMap(xxx) = &CLogic::dealXxx;`，不影响已有逻辑
- 可运行时动态修改映射（虽然本项目未使用）

---

## 三、类的层次与职责

```
类层次结构（从底层到上层）：

  thread_pool          — 通用线程池，任务队列 + 工作线程 + 管理线程
       ↑ 持有
  Block_Epoll_Net      — Epoll 事件循环，连接管理，接收/发送数据
       ↑ 持有
  TcpKernel            — 单例核心，协议分发，持有所有子系统
       ↑ 持有
  CLogic               — 业务逻辑（注册/登录/上传/下载/分享/删除）
       ↑ 使用
  CMysql               — MySQL 数据库操作封装
  MyMap<K,V>           — 线程安全的 std::map 封装
  myevent_s            — 封装 socket fd + epoll 事件状态
  DataBuffer           — 接收到的数据包临时缓存
```

---

## 四、thread_pool — 线程池详解

### 4.1 数据结构

```cpp
// 任务定义
typedef struct {
    void *(*task)(void*);  // 函数指针
    void *arg;             // 参数
} task_t;

// 线程池核心结构
struct pool_t {
    int thread_max;        // 最大线程数 (200)
    int thread_min;        // 最小线程数 (10)
    int thread_alive;      // 当前存活线程数
    int thread_busy;       // 当前忙碌线程数
    int thread_shutdown;   // 关闭标志 (TRUE=运行)
    int thread_wait;       // 待销毁线程数

    int queue_max;         // 队列最大容量 (50000)
    int queue_cur;         // 队列当前任务数
    int queue_front;       // 队头指针(生产者写入位置)
    int queue_rear;        // 队尾指针(消费者读取位置)

    task_t *queue_task;    // 环形任务队列
    pthread_t *tids;       // 工作线程 ID 数组(最大200)
    pthread_t manager_tid; // 管理线程 ID

    pthread_mutex_t lock;      // 全局互斥锁
    pthread_cond_t not_full;   // 队列非满条件变量
    pthread_cond_t not_empty;  // 队列非空条件变量
};
```

**环形队列示意**：

```
    queue_front (生产者写入)
        ↓
  ┌───┬───┬───┬───┬───┬───┬───┐
  │ T │ T │ T │   │   │   │   │    queue_max = 50000
  └───┴───┴───┴───┴───┴───┴───┘
        ↑
    queue_rear (消费者读取)
```

### 4.2 函数详解

#### `thread_pool::if_thread_alive(pthread_t tid)` — 线程存活检查

```cpp
static int if_thread_alive(pthread_t tid)
```

**功能**：检查指定线程是否还存活。

**实现**：使用 `pthread_kill(tid, 0)` 发送信号 0（不实际发信号，只做错误检查）。如果返回 `ESRCH`（线程不存在），返回 `FALSE`；否则返回 `TRUE`。

**调用者**：`Manager()` 管理线程。

---

#### `thread_pool::Pool_create(max, min, que_max)` — 创建线程池

```cpp
bool Pool_create(int max, int min, int que_max)
```

**功能**：初始化线程池结构、创建工作线程和管理线程。

**流程**：
1. `new pool_t(max, min, que_max)` — 创建 pool_t，构造函数中：
   - 初始化互斥锁 + 两个条件变量
   - `malloc` 分配 `pthread_t[max]` 线程 ID 数组
   - `malloc` 分配 `task_t[que_max]` 环形任务队列
2. 循环创建 `min` 个 `Custom` 工作线程，`thread_alive += min`
3. 创建 1 个 `Manager` 管理线程

**参数**：本项目调用 `Pool_create(200, 10, 50000)` — 最大 200 线程，初始 10 线程，队列容量 50000。

---

#### `thread_pool::Producer_add(task_func, arg)` — 生产者

```cpp
int Producer_add(void *(*task)(void *arg), void *arg)
```

**功能**：向任务队列添加一个任务（由网络层调用）。

**流程**：
```
  pthread_mutex_lock(&lock)
    │
    ├─ while (queue_cur == queue_max && thread_shutdown)
    │      pthread_cond_wait(&not_full, &lock)   // 队列满，等待消费者取走任务
    │
    ├─ if (!thread_shutdown) return -1           // 线程池已关闭，放弃添加
    │
    ├─ queue_task[queue_front].task = task       // 放入队头
    ├─ queue_task[queue_front].arg = arg
    ├─ queue_front = (queue_front + 1) % max     // 队头前移（环形）
    ├─ queue_cur++                                // 任务计数 +1
    │
    ├─ pthread_cond_signal(&not_empty)            // 唤醒一个消费者
    │
    └─ pthread_mutex_unlock(&lock)
```

**阻塞策略**：队列满时阻塞等待，直到有消费者取走任务腾出空位。

---

#### `thread_pool::Custom(arg)` — 工作线程（消费者）

```cpp
static void *Custom(void *arg)
```

**功能**：每个工作线程的主循环，不断从队列取任务执行。

**流程**：
```
  while (thread_shutdown)  // 线程池运行中
  {
      pthread_mutex_lock(&lock)
        │
        ├─ while (queue_cur == 0 && thread_shutdown)
        │      pthread_cond_wait(&not_empty, &lock)  // 队列空，等待任务
        │
        ├─ if (!thread_shutdown)  // 池已关闭
        │      pthread_exit(NULL)
        │
        ├─ if (thread_wait > 0 && thread_alive > thread_min)  // Manager 通知缩容
        │      thread_wait--
        │      thread_alive--
        │      pthread_exit(NULL)    // 本线程退出
        │
        ├─ 从 queue_rear 取任务
        ├─ queue_rear = (queue_rear + 1) % max    // 队尾后移
        ├─ queue_cur--                              // 任务计数 -1
        ├─ pthread_cond_signal(&not_full)           // 通知生产者有空位
        ├─ thread_busy++                            // 标记忙碌
        │
        pthread_mutex_unlock(&lock)
        │
        (*task.task)(task.arg)   // ═══ 执行任务 ═══
        │
        pthread_mutex_lock(&lock)
        thread_busy--                                // 标记空闲
        pthread_mutex_unlock(&lock)
  }
```

**关键点**：
- 取任务和解锁之间的窗口极小，保证并发效率
- 缩容退出前检查 `thread_alive > thread_min`，不会低于最小线程数
- 缩容触发信号是由 Manager 发送 `pthread_cond_signal(&not_empty)` 来唤醒的，被唤醒的线程检查 `thread_wait > 0` 后自行退出

---

#### `thread_pool::Manager(arg)` — 管理线程

```cpp
static void *Manager(void *arg)
```

**功能**：每 10 秒检查一次线程池状态，动态扩缩容。

**扩容条件**：
```
条件1: queue_cur > (alive - busy)    → 排队任务多于空闲线程
条件2: busy / alive >= 80%           → 忙碌率超过 80%
满足任一条件 && alive < thread_max
→ 创建 min(10) 个新线程
```

**扩容流程**：
1. 遍历 `tids[]` 数组找空闲槽位（值为 0 或线程已死亡）
2. `pthread_create` 创建新 `Custom` 线程
3. `thread_alive++`
4. 循环创建 `thread_min(10)` 个

**缩容条件**：
```
busy * 2 < (alive - busy)   → 忙碌线程不到空闲线程的一半（即空闲率 > 66%）
&& alive > thread_min        → 存活线程多于最小值
→ 销毁 _DEF_COUNT(10) 个线程
```

**缩容流程**：
1. 设置 `thread_wait = _DEF_COUNT`
2. 循环发送 `_DEF_COUNT` 次 `pthread_cond_signal(&not_empty)` 唤醒工作线程
3. 被唤醒的工作线程检测到 `thread_wait > 0 && thread_alive > thread_min` 后自行 `pthread_exit`

**为什么用信号唤醒而不是 pthread_cancel？**
> `pthread_cancel` 是异步强制终止，可能导致线程正在持有的锁未释放、内存未回收。通过条件变量信号让线程自行检查并退出，是优雅的协作式退出方式。

**轮询间隔**：`sleep(_DEF_TIMEOUT)` = 10 秒（定义在 packdef.h）。缩容不会太激进，避免频繁创建销毁线程。

---

## 五、MyMap<K,V> — 线程安全 Map 详解

### 5.1 设计动机

服务端多个线程可能同时访问共享数据（如 `m_mapSockfdToEvent`、`m_mapTimestampToFileInfo`），直接用 `std::map` 非线程安全。MyMap 在 `std::map` 外包了一层 `pthread_mutex_t`。

### 5.2 函数详解

| 函数 | 操作 | 说明 |
|------|------|------|
| `MyMap()` | `pthread_mutex_init` | 构造时初始化互斥锁 |
| `find(K, V&)` | lock → count 检查 → 取值 → unlock | 找不到返回 false，找到则把值拷贝到引用参数 |
| `insert(K, V)` | lock → `m_map[k]=v` → unlock | 插入或覆盖 |
| `erase(K)` | lock → `m_map.erase(k)` → unlock | 删除键值对 |
| `IsExist(K)` | lock → count 检查 → unlock | 返回 bool，只判断不取值 |

**注意 `find` 的语义**：拷贝输出而非返回指针/引用。因为在 unlock 之后原指针可能已经被其他线程释放，拷贝到栈上才是安全的。

**使用场景**：

| 成员 | 所在类 | 用途 |
|------|--------|------|
| `m_mapSockfdToEvent` | Block_Epoll_Net | fd → myevent_s*，管理所有连接的 epoll 事件 |
| `m_mapIDToUserInfo` | CLogic | userid → UserInfo*，会话管理 |
| `m_mapTimestampToFileInfo` | CLogic | (userid×1e9+timestamp) → FileInfo*，传输中的文件 |

---

## 六、myevent_s — Epoll 事件封装详解

### 6.1 数据结构

```cpp
struct myevent_s {
    int fd;              // socket 文件描述符
    int epoll_fd;        // epoll_create 返回的 epoll 句柄
    int events;          // 当前监听的事件类型 (EPOLLIN/EPOLLOUT)
    int status;          // 1=已在 epoll 监听树中, 0=不在
    Block_Epoll_Net* pNet; // 回指指针，用于访问 Block_Epoll_Net 的方法
};
```

**设计要点**：`myevent_s` 的指针被存入 `epoll_event.data.ptr`，当 `epoll_wait` 返回时可以直接拿到对应的 `myevent_s`，进而获取 fd、归属的 Block_Epoll_Net 实例等信息。

### 6.2 函数详解

#### `eventset(fd, efd)` — 初始化

```cpp
void eventset(int fd, int efd) {
    this->fd = fd;
    this->events = 0;
    this->status = 0;    // 初始不在监听树中
    epoll_fd = efd;
}
```

仅设置字段，不注册到 epoll。需要后续调用 `eventadd` 才能真正开始监听。

---

#### `eventadd(events)` — 注册/修改监听事件

```cpp
void eventadd(int events) {
    struct epoll_event epv = {0};
    epv.data.ptr = this;                // 关键：把自己指针存入，epoll_wait 返回时取出
    epv.events = this->events = events;

    if (status == 1)
        op = EPOLL_CTL_MOD;             // 已在树中 → 修改
    else {
        op = EPOLL_CTL_ADD;             // 未在树中 → 添加
        status = 1;
    }

    epoll_ctl(epoll_fd, op, fd, &epv);
}
```

**智能判断 ADD/MOD**：根据 `status` 自动选择操作类型，调用者不需要关心当前状态。

**EPOLLONESHOT 的使用**：
- 服务端 accept 创建 clientEv 后调用 `eventadd(EPOLLIN | EPOLLONESHOT)`
- 收到一次读事件后，该 fd 自动从 epoll 监听中移除
- 数据处理完成后由 `recv_task` 末尾重新调用 `eventadd(ev->events)` 恢复监听
- 如果不加 EPOLLONESHOT，同一个 fd 可能被多个线程并发处理（LT 模式持续触发）

---

#### `eventdel()` — 移除监听

```cpp
void eventdel() {
    epv.data.ptr = this;
    status = 0;
    epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, &epv);
}
```

**调用场景**：客户端断开时，`recv_task` 检测到 `recv ≤ 0`，调用 `eventdel` 移除监听再 close fd。

---

## 七、Block_Epoll_Net — Epoll 网络引擎详解

### 7.1 成员变量

```cpp
class Block_Epoll_Net {
    void (*m_recv_callback)(int, char*, int);  // 数据接收回调 (指向 TcpKernel::DealData)
    myevent_s *m_listenEv;                      // 监听 socket 对应的事件
    int m_listenfd;                             // 监听 socket fd
    int m_epoll_fd;                             // epoll_create 返回的句柄
    MyMap<int, myevent_s*> m_mapSockfdToEvent;  // fd → myevent_s* 映射(线程安全)
    struct epoll_event events[MAX_EVENTS+1];    // epoll_wait 返回的就绪事件数组(4097)
    thread_pool *m_threadpool;                  // 线程池指针
};
```

### 7.2 函数详解

#### `InitNet(port, recv_callback)` — 初始化网络

```cpp
bool InitNet(int port, void (*recv_callback)(int, char*, int))
```

**流程**：

```
  1. m_recv_callback = recv_callback          // 保存回调函数指针
  2. InitThreadPool()                          // 创建线程池
  3. socket(AF_INET, SOCK_STREAM, 0)           // 创建 TCP socket
  4. setsockopt(SO_REUSEADDR)                  // 端口复用(重启后快速绑定)
  5. setNonBlockFd(m_listenfd)                // 监听 socket 设为非阻塞
  6. bind(m_listenfd, port)                   // 绑定端口
  7. listen(m_listenfd, 128)                   // 开始监听，backlog=128
  8. epoll_create(MAX_EVENTS)                  // 创建 epoll 句柄(大小 4096)
  9. m_listenEv->eventset(m_listenfd, m_epoll_fd)  // 初始化事件结构
  10. m_listenEv->eventadd(EPOLLIN)            // 注册到 epoll，监听新连接
```

**回调函数来源**：`TcpKernel::Open()` 中调用 `m_tcp->InitNet(port, &TcpKernel::DealData)`，将 `DealData` 静态函数注册为回调。这样网络层收到数据后通过回调交给协议层，实现解耦。

---

#### `InitThreadPool()` — 初始化线程池

```cpp
bool InitThreadPool() {
    m_threadpool = new thread_pool;
    m_threadpool->Pool_create(200, 10, 50000);
}
```

参数含义：最大 200 线程，初始 10 线程，任务队列最大 50000。

---

#### `EventLoop()` — 主事件循环

```cpp
void EventLoop()
```

**流程**：

```
  while (1) {
      nfd = epoll_wait(m_epoll_fd, events, MAX_EVENTS+1, 1000);
      //  超时 1000ms，即使没事件也会返回（防止无限阻塞）

      for (i = 0; i < nfd; i++) {
          ev = (myevent_s*)events[i].data.ptr;  // 取出事件结构指针
          fd = ev->fd;

          if (events[i].events & EPOLLIN) {     // 可读事件
              if (fd == m_listenfd)
                  accept_event();               // 新连接
              else
                  recv_event(ev);               // 数据到达
          }

          if (events[i].events & EPOLLOUT) {    // 可写事件
              epollout_event(ev);               // 本项目未使用(LT+阻塞模式不需要)
          }
      }
  }
```

**为什么用 1000ms 超时而不是 -1 永久阻塞？**
> `epoll_wait` 在信号中断（如 GDB 调试）后会返回 -1。用超时机制可以在出错后自动重试，而不是永久卡死。

**为什么 epollout_event 是空函数？**
> 因为 clientfd 使用阻塞模式，`send()` 是阻塞的，不需要通过 epoll 监听 EPOLLOUT 事件来判断是否可写。只有 listenfd 是非阻塞的。

---

#### `accept_event()` — 处理新连接

```cpp
void accept_event()
```

**流程**：

```
  1. clientfd = accept(m_listenfd, &caddr, &len)
     │ 如果返回 -1 且 errno == EAGAIN/EINTR，忽略(非阻塞模式下可能发生)
     │
  2. setRecvBufSize(clientfd)     → 设置接收缓冲区 256KB
  3. setSendBufSize(clientfd)     → 设置发送缓冲区 128KB  ⚠️ 这里有 bug，重复调用了 setRecvBufSize
  4. setNoDelay(clientfd)         → 关闭 Nagle 算法(TCP_NODELAY)
  5. new myevent_s(this)          → 创建事件结构
  6. clientEv->eventset(clientfd, m_epoll_fd)     → 初始化
  7. clientEv->eventadd(EPOLLIN | EPOLLONESHOT)   → 注册到 epoll
  8. m_mapSockfdToEvent.insert(clientfd, clientEv) → 存入线程安全 map
```

**TCP_NODELAY 为什么重要？**
> Nagle 算法会将小包合并发送以减少网络开销，但会增加延迟。对于网盘的分块传输（每块 4096 字节立即需要对方确认），关闭 Nagle 保证数据立即发送，避免不必要的延迟。

---

#### `recv_event(ev)` — 触发数据接收

```cpp
void recv_event(myevent_s *ev)
```

**功能**：将接收任务提交到线程池，自身立即返回。

```cpp
m_threadpool->Producer_add(recv_task, (void*)ev);
```

**为什么不在当前线程接收？** 当前线程是 epoll_wait 的主循环线程，如果在此接收数据，大包会阻塞其他连接的事件处理。提交到线程池后主线程立即回到 epoll_wait 继续监听。

---

#### `recv_task(arg)` — 线程池中的接收函数（静态）

```cpp
static void *recv_task(void *arg)
```

**这是网络层最核心的函数之一。** 运行在线程池的工作线程中。

**流程**：

```
  1. ev = (myevent_s*)arg
  2. pthis = ev->pNet          // 获取 Block_Epoll_Net 实例指针

  3. nRelReadNum = read(ev->fd, &nPackSize, 4)  // ═══ 读 4 字节包头(包长度) ═══
     │  如果 ≤ 0 → 跳转到错误处理(客户端断开)

  4. pSzBuf = new char[nPackSize]                // 按包长度分配缓冲区
  5. nOffSet = 0

  6. while (nPackSize > 0) {                      // ═══ 循环接收直到收完完整包 ═══
         nRelReadNum = recv(ev->fd, pSzBuf + nOffSet, nPackSize, 0)
         │  如果 ≤ 0 → break
         nOffSet += nRelReadNum
         nPackSize -= nRelReadNum
     }

  7. buffer = new DataBuffer(pthis, ev->fd, pSzBuf, nOffSet)
  8. pthis->m_threadpool->Producer_add(Buffer_Deal, buffer)
     //  ↑ 将处理任务再次提交到线程池，由其他线程处理业务逻辑

  9. ev->eventadd(ev->events)  // ═══ 重新注册到 epoll ═══
     //  因为 EPOLLONESHOT 之前自动移除了，必须重新注册才能继续接收

  10. return 0

  ──── 错误处理（do...while(0) 尾部统一处理）────
  ev->eventdel()             // 从 epoll 移除
  close(ev->fd)              // 关闭 socket
  pthis->m_mapSockfdToEvent.erase(ev->fd)  // 从 map 中删除
  delete ev                   // 释放事件结构
  return NULL
```

**do...while(0) 技巧**：允许在中间任何步骤 `break` 后跳到末尾统一执行清理逻辑，避免使用 `goto`。

**关键设计决策 — 两次提交线程池**：

```
  epoll_wait 线程:
    recv_event(ev) → Producer_add(recv_task, ev)     [第1次提交]

  线程池线程A (recv_task):
    read 包头 → recv 数据 → Producer_add(Buffer_Deal, buf)   [第2次提交]
    → eventadd 重新注册
    → 线程A可以去处理下一个接收任务

  线程池线程B (Buffer_Deal):
    m_recv_callback → TcpKernel::DealData → CLogic 业务处理
    → delete[] buf → delete buffer
```

这样做的原因是：业务处理（尤其是文件 I/O 操作）可能耗时较长，如果在 `recv_task` 中同步处理，会长时间占用线程池中的接收线程。通过**接收和处理分离到不同的线程池任务**，接收线程快速完成并释放，处理线程独立运行。

---

#### `Buffer_Deal(arg)` — 业务处理分发（静态）

```cpp
static void *Buffer_Deal(void *arg)
```

**功能**：调用上层回调处理完整数据包，然后释放缓冲区。

```cpp
DataBuffer *buffer = (DataBuffer *)arg;
buffer->pNet->m_recv_callback(buffer->sockfd, buffer->buf, buffer->nlen);
//                          ↑ 即 TcpKernel::DealData(fd, buf, len)

delete[] buffer->buf;   // 释放数据缓冲区
delete buffer;           // 释放 DataBuffer
```

**DataBuffer 结构**：
```cpp
struct DataBuffer {
    Block_Epoll_Net* pNet;  // 回指指针
    int sockfd;             // socket fd（用于回复数据）
    char* buf;              // 数据包内容(已在 recv_task 中分配)
    int nlen;               // 数据包长度
};
```

---

#### `SendData(fd, szbuf, nlen)` — 发送数据

```cpp
int SendData(int fd, char *szbuf, int nlen)
```

**流程**：

```
  输入: szbuf 指向协议结构体, nlen = 结构体大小

  1. nPackSize = nlen + 4                    // 总长度 = 4字节包头 + 数据
  2. vector<char> vecbuf(nPackSize, 0)       // 分配连续缓冲区
  3. *(int*)buf = nlen                        // 前4字节写入数据长度
  4. memcpy(buf + 4, szbuf, nlen)            // 后 nlen 字节拷贝协议内容
  5. send(fd, buf, nPackSize, 0)              // 一次性发送完整包
```

**为什么用 vector<char> 而不是 malloc？**
> RAII 自动释放，不会因为函数中途 return 而泄漏。且 vector 保证内存连续。

**发送格式**：

```
┌────────────────────┬──────────────────────────────┐
│   4 字节 (int)      │      nlen 字节                │
│   数据部分长度       │      协议结构体内容             │
│   (小端)            │                              │
└────────────────────┴──────────────────────────────┘
```

---

#### Socket 配置函数

| 函数 | 操作 | 参数 | 作用 |
|------|------|------|------|
| `setNonBlockFd(fd)` | `fcntl(fd, F_SETFL, O_NONBLOCK)` | — | 设置非阻塞（仅用于 listenfd） |
| `setRecvBufSize(fd)` | `setsockopt(SO_RCVBUF)` | 256KB | 增大接收缓冲，减少丢包 |
| `setSendBufSize(fd)` | `setsockopt(SO_SNDBUF)` | 128KB | 增大发送缓冲 |
| `setNoDelay(fd)` | `setsockopt(TCP_NODELAY)` | 1 | 关闭 Nagle，降低延迟 |

---

## 八、TcpKernel — 核心调度层详解

### 8.1 单例模式

```cpp
static TcpKernel* GetInstance() {
    static TcpKernel kernel;  // C++11 保证线程安全的 Meyer's Singleton
    return &kernel;
}
```

### 8.2 函数详解

#### `Open(port)` — 启动服务

```cpp
int Open(int port)
```

**流程**：

```
  1. initRand()                             // 用 gettimeofday 初始化随机数种子
  2. new CMysql                             // 创建数据库对象
  3. m_sql->ConnectMysql(ip, user, pwd, db) // 连接 MySQL
  4. new Block_Epoll_Net                    // 创建网络引擎
  5. m_tcp->InitNet(port, &TcpKernel::DealData)  // 初始化网络，注册回调
  6. new CLogic(this)                       // 创建业务逻辑层
  7. setNetPackMap()                        // 建立协议→函数映射表
```

---

#### `setNetPackMap()` — 建立协议映射

```cpp
void setNetPackMap() {
    bzero(m_NetPackMap, sizeof(m_NetPackMap));  // 全部清零
    m_logic->setNetPackMap();                    // 委托 CLogic 注册 17 个处理函数
}
```

`CLogic::setNetPackMap()` 中通过宏 `NetPackMap(x)` 将协议号映射到成员函数指针：

```cpp
NetPackMap(_DEF_PACK_REGISTER_RQ) = &CLogic::dealRegisterRq;
NetPackMap(_DEF_PACK_LOGIN_RQ)    = &CLogic::dealLoginRq;
// ... 共 17 个协议
```

宏展开后等价于：

```cpp
TcpKernel::GetInstance()->m_netPackMap[_DEF_PACK_REGISTER_RQ - _DEF_PACK_BASE]
    = &CLogic::dealRegisterRq;
```

---

#### `DealData(clientfd, szbuf, nlen)` — 协议分发（静态回调）

```cpp
static void DealData(sock_fd clientfd, char *szbuf, int nlen)
```

**这是整个数据流的枢纽。** 被 `Buffer_Deal` 回调调用。

```cpp
PackType type = *(PackType*)szbuf;           // 从缓冲区前 4 字节取协议类型
if (type >= _DEF_PACK_BASE && type < _DEF_PACK_BASE + _DEF_PACK_COUNT) {
    PFUN pf = NetPackMap(type);              // 函数指针查表 O(1)
    if (pf) {
        (GetInstance()->m_logic->*pf)(clientfd, szbuf, nlen);  // 调用 CLogic 成员函数
    }
}
```

**为什么是静态函数？** 普通成员函数有隐式 `this` 指针，函数签名不匹配 C 风格回调。静态函数没有 `this`，可以通过 `GetInstance()` 获取单例实例。

---

#### `SendData(clientfd, szbuf, nlen)` — 发送数据

```cpp
void SendData(sock_fd clientfd, char *szbuf, int nlen) {
    m_tcp->SendData(clientfd, szbuf, nlen);
}
```

直接委托给 `Block_Epoll_Net::SendData`。业务层不需要知道底层是 epoll 还是 select。

---

## 九、CMysql — 数据库操作层

```cpp
class CMysql {
    MYSQL m_mysql;               // MySQL C API 连接句柄
    pthread_mutex_t m_lock;      // 互斥锁，保护所有数据库操作
};
```

| 函数 | 功能 | 线程安全机制 |
|------|------|-------------|
| `ConnectMysql(host, user, pwd, db)` | `mysql_init` → 设置 UTF-8 → `mysql_real_connect` | 初始化阶段，单线程无竞争 |
| `SelectMysql(sql, nColumn, list)` | `mysql_query` → `mysql_store_result` → 逐行读取各列值 → push 到 `list<string>` | `pthread_mutex_lock` 全程 |
| `UpdataMysql(sql)` | `mysql_query` 执行 INSERT/UPDATE/DELETE | `pthread_mutex_lock` 全程 |

**为什么需要加锁？** MySQL C API 的 `mysql_query`/`mysql_store_result` 不是线程安全的，多个线程同时操作同一个 MYSQL 连接会导致数据混乱。此处使用简单粗暴的全局互斥锁，保证所有 DB 操作串行化。

---

## 十、设计缺陷与改进建议

| 问题 | 位置 | 改进方案 |
|------|------|---------|
| `accept_event` 中 `setSendBufSize` 调用错误，实际调用了两次 `setRecvBufSize` | block_epoll_net.cpp:126 | 改为 `setSendBufSize(clientfd)` |
| 接收缓冲区写死 256KB，大文件无法一次缓冲 | block_epoll_net.cpp:266 | 根据文件大小动态调整 |
| `recv_task` 中只读一次包就重新注册，LT 模式下可能漏掉后续数据 | block_epoll_net.cpp:163 | 用 while 循环读完所有可读数据 |
| 线程池 Manager 使用 `sleep` 固定间隔，响应滞后 | Thread_pool.cpp:202 | 用 `pthread_cond_timedwait` 可被立即唤醒 |
| CMysql 全局单锁，并发瓶颈 | Mysql.cpp | 使用连接池，每个线程持有一个连接 |
| 线程池 `queue_max=50000` 无上限内存保护 | Thread_pool.cpp:33 | 添加任务总内存上限或降级策略 |
