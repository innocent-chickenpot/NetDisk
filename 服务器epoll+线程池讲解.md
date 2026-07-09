# 服务端网络层与线程池代码详解

## 一、从 main() 开始的完整调用链

```
main()
 ├─ TcpKernel::GetInstance()          // 获取单例
 ├─ TcpKernel::Open(port)
 │   ├─ initRand()                     // 随机数种子
 │   ├─ CMysql::ConnectMysql()         // 连接 MySQL
 │   ├─ new Block_Epoll_Net            // 创建网络引擎
 │   ├─ Block_Epoll_Net::InitNet()
 │   │   ├─ InitThreadPool()           // 初始化线程池
 │   │   │   └─ thread_pool::Pool_create(200, 10, 50000)
 │   │   │       ├─ new STRU_POOL_T(200,10,50000)  // 创建线程池结构体
 │   │   │       ├─ pthread_create ×10 → Custom()   // 10个工作线程
 │   │   │       └─ pthread_create ×1  → Manager()  // 1个管理线程
 │   │   ├─ socket()                   // 创建监听 socket
 │   │   ├─ setsockopt(SO_REUSEADDR)   // 端口复用
 │   │   ├─ setNonBlockFd()            // 设为非阻塞
 │   │   ├─ bind()                     // 绑定地址
 │   │   ├─ listen()                   // 开始监听 (backlog=128)
 │   │   ├─ epoll_create(4096)         // 创建 epoll 实例
 │   │   └─ myevent_s::eventadd(EPOLLIN) // 将 listenfd 注册到 epoll
 │   ├─ new CLogic(this)               // 创建业务逻辑层
 │   └─ setNetPackMap()                // 注册协议→函数映射表
 │       └─ CLogic::setNetPackMap()    // 17个 NetPackMap 宏赋值
 │
 └─ TcpKernel::EventLoop()
     └─ Block_Epoll_Net::EventLoop()   // 无限循环
         └─ while(1) {
                epoll_wait()            // 阻塞等待事件 (超时1000ms)
                ├─ EPOLLIN + listenfd  → accept_event()
                ├─ EPOLLIN + clientfd  → recv_event()
                │   └─ Producer_add(recv_task)    // 线程1: 接收数据
                │       └─ Producer_add(Buffer_Deal) // 线程2: 处理数据
                │           └─ TcpKernel::DealData()  // 协议分发
                │               └─ CLogic::dealXxxRq() // 业务处理
                └─ EPOLLOUT           → epollout_event() (空函数)
            }
```

---

## 二、main.cpp — 程序入口

[main.cpp:5-23](NetDisk_Server/src/main.cpp)

```cpp
int main(int argc, char *argv[]) {
    int port = 8000;                          // 默认端口
    if (argc >= 2) port = atoi(argv[1]);      // 命令行可覆盖端口

    TcpKernel *pKernel = TcpKernel::GetInstance(); // 1. 获取单例
    pKernel->Open(port);                           // 2. 初始化
    pKernel->EventLoop();                          // 3. 进入事件循环（阻塞在此）
    pKernel->Close();                              // 4. 清理（实际不会执行到）
    return 0;
}
```

只有 4 步：**获取单例 → 初始化 → 事件循环 → 退出**。EventLoop 内部是死循环，`Close()` 理论上不会被执行到。

---

## 三、TcpKernel — 核心调度器

### 3.1 单例模式（Meyer's Singleton）

[TCPKernel.cpp:32-36](NetDisk_Server/src/TCPKernel.cpp)

```cpp
TcpKernel *TcpKernel::GetInstance() {
    static TcpKernel kernel;   // C++11 保证静态局部变量初始化线程安全
    return &kernel;
}
```

这是 Meyer's Singleton，利用了 C++11 标准规定的静态局部变量初始化的线程安全性。无需手动加锁。

### 3.2 Open — 启动流程

[TCPKernel.cpp:38-64](NetDisk_Server/src/TCPKernel.cpp)

```
Open(port)
 ├─ initRand()           // gettimeofday 作为随机种子
 ├─ CMysql::ConnectMysql // 连接 MySQL 数据库
 ├─ new Block_Epoll_Net  // 创建网络引擎对象
 ├─ InitNet(port, &TcpKernel::DealData)  // 初始化网络 + 注册回调
 ├─ new CLogic(this)     // 创建业务逻辑对象
 └─ setNetPackMap()      // 调用 CLogic 注册17个协议处理函数
```

**关键设计**: `InitNet` 的第二个参数是 `&TcpKernel::DealData`，这是一个**静态成员函数指针**。当网络层收到完整数据包时，通过此回调将数据交给 TcpKernel 做协议分发。

### 3.3 DealData — 协议分发

[TCPKernel.cpp:80-93](NetDisk_Server/src/TCPKernel.cpp)

```cpp
void TcpKernel::DealData(sock_fd clientfd, char *szbuf, int nlen) {
    PackType type = *(PackType *)szbuf;          // 取前4字节 = 协议类型
    if (type >= _DEF_PACK_BASE &&
        type < _DEF_PACK_BASE + _DEF_PACK_COUNT) // 范围校验
    {
        PFUN pf = NetPackMap(type);              // 查函数指针表
        if (pf)
            (m_logic->*pf)(clientfd, szbuf, nlen); // 成员函数指针调用
    }
}
```

`NetPackMap(type)` 展开为 `m_NetPackMap[type - 10000]`，用协议号做数组下标，O(1) 查找。

---

## 四、Block_Epoll_Net — 网络引擎（核心）

共 13 个函数：

| 函数 | 类别 | 作用 |
|------|------|------|
| `InitNet` | 初始化 | 创建 socket、绑定、监听、初始化 epoll |
| `InitThreadPool` | 初始化 | 创建线程池 |
| `EventLoop` | 主循环 | epoll_wait 循环，分发事件 |
| `accept_event` | 事件处理 | 接受新连接，注册到 epoll |
| `recv_event` | 事件处理 | 将接收任务提交到线程池 |
| `recv_task` | 线程函数 | 读取数据，组装完整包 |
| `Buffer_Deal` | 线程函数 | 调用回调处理业务 |
| `epollout_event` | 事件处理 | EPOLLOUT 处理（空） |
| `SendData` | 数据发送 | 发送数据（4字节长度 + 数据体） |
| `setNonBlockFd` | Socket配置 | 设置非阻塞 |
| `setRecvBufSize` | Socket配置 | 设置接收缓冲区 256KB |
| `setSendBufSize` | Socket配置 | 设置发送缓冲区 128KB |
| `setNoDelay` | Socket配置 | 关闭 Nagle 算法 |

### 4.1 InitNet — 网络初始化

[block_epoll_net.cpp:4-61](NetDisk_Server/src/block_epoll_net.cpp)

```
InitNet(port, recv_callback)
 ├─ m_recv_callback = recv_callback    // 保存回调函数指针
 ├─ InitThreadPool()                   // 创建线程池
 ├─ socket(AF_INET, SOCK_STREAM, 0)   // TCP socket
 ├─ setsockopt(SO_REUSEADDR)           // 端口复用，重启不等待
 ├─ setNonBlockFd(m_listenfd)          // 监听 socket 设为非阻塞
 ├─ bind()                             // 绑定 0.0.0.0:port
 ├─ listen(m_listenfd, 128)            // 全连接队列最大128
 ├─ epoll_create(4096)                 // 创建 epoll，最多4096事件
 ├─ new myevent_s(this)                // 创建 listenfd 对应的事件对象
 └─ myevent_s::eventadd(EPOLLIN)       // 将 listenfd 注册到 epoll (LT模式)
```

**关键点**:
- 监听 socket 是**非阻塞**的，因为 accept 可能在边缘情况下返回 EAGAIN
- `SO_REUSEADDR` 允许服务重启时立即绑定端口，不等待 TIME_WAIT
- epoll_create 参数 4096 只是内核提示大小，实际动态分配

### 4.2 InitThreadPool — 初始化线程池

[block_epoll_net.cpp:63-76](NetDisk_Server/src/block_epoll_net.cpp)

```cpp
m_threadpool = new thread_pool;
m_threadpool->Pool_create(200, 10, 50000);
//                       最大  最小  队列容量
```

参数含义：最大 200 个线程，最小 10 个，环形队列最多存 50000 个任务。

### 4.3 EventLoop — 事件主循环

[block_epoll_net.cpp:78-105](NetDisk_Server/src/block_epoll_net.cpp)

```cpp
void Block_Epoll_Net::EventLoop() {
    while (1) {
        int nfd = epoll_wait(m_epoll_fd, events, MAX_EVENTS+1, 1000);
        //                                       超时1000ms
        for (i = 0; i < nfd; i++) {
            myevent_s *ev = (myevent_s *)events[i].data.ptr;
            if (events[i].events & EPOLLIN) {
                if (fd == m_listenfd)
                    accept_event();    // 新连接
                else
                    recv_event(ev);    // 客户端数据
            }
            if (events[i].events & EPOLLOUT) {
                epollout_event(ev);    // 可写事件（空处理）
            }
        }
    }
}
```

**设计要点**:
- `epoll_wait` 超时 1000ms，防止无限阻塞（虽然这里 while(1) 无所谓）
- `events[i].data.ptr` 是注册事件时传入的 `myevent_s*`，通过它获取 fd、epoll_fd 等信息
- EPOLLOUT 处理是空函数 — 因为发送使用阻塞模式，不需要监听可写事件

### 4.4 accept_event — 接受新连接

[block_epoll_net.cpp:107-141](NetDisk_Server/src/block_epoll_net.cpp)

```
accept_event()
 ├─ accept()                              // 接受连接
 ├─ setRecvBufSize(clientfd) → 256KB      // 设置接收缓冲
 ├─ setRecvBufSize(clientfd) → 256KB      // 注意：实际也是设置接收缓冲（疑似 bug，应为 setSendBufSize）
 ├─ setNoDelay(clientfd)                  // 关闭 Nagle 算法
 ├─ new myevent_s(this)                   // 创建客户端的 myevent_s
 ├─ myevent_s::eventset(clientfd, m_epoll_fd)
 └─ myevent_s::eventadd(EPOLLIN | EPOLLONESHOT)  // 注册读事件
```

**关键设计 — EPOLLONESHOT**:

```
epoll_wait 触发 fd 可读
    ↓
recv_event() → 提交 recv_task 到线程池
    ↓
epoll 再次触发 fd 可读    ← 如果没有 EPOLLONESHOT，这里会再次触发！
    ↓（导致同一个 fd 被多个线程同时处理 → 数据错乱）
```

**EPOLLONESHOT 作用**: 触发一次后自动从 epoll 移除，直到 `eventadd` 重新注册。确保同一时刻只有一个线程处理某个 fd。

**已知 bug**: `setRecvBufSize` 被调用了两次（行 124、126），第二次应为 `setSendBufSize`。

### 4.5 recv_event — 接收事件入口

[block_epoll_net.cpp:146-150](NetDisk_Server/src/block_epoll_net.cpp)

```cpp
void Block_Epoll_Net::recv_event(myevent_s *ev) {
    m_threadpool->Producer_add(recv_task, (void *)ev);
}
```

只有一行：将 `recv_task` 函数和 `ev` 参数打包成任务，提交到线程池队列。**不在此线程做任何 IO**，立即返回让 epoll 继续监听。

### 4.6 recv_task — 接收线程函数（两阶段处理核心）

[block_epoll_net.cpp:152-201](NetDisk_Server/src/block_epoll_net.cpp)

这是整个网络层最核心的函数，用 `do...while(0)` 模式统一错误处理：

```
recv_task(ev)
 ├─ read(ev->fd, &nPackSize, 4)     // 第一步：读4字节包头 = 包体长度
 │   └─ 如果 <= 0 → break（客户端断开）
 │
 ├─ new char[nPackSize]             // 第二步：分配缓冲区
 ├─ while(nPackSize > 0)             // 第三步：循环接收直到收完整个包
 │   └─ recv(ev->fd, buf+offset, nPackSize, 0)
 │       └─ 如果 <= 0 → break（断开）
 │
 ├─ new DataBuffer(ev->pNet, fd, buf, len)  // 第四步：封装数据
 ├─ Producer_add(Buffer_Deal, buffer)       // 第五步：提交处理任务到线程池
 │
 └─ eventadd(ev->events)            // 第六步：重新注册 EPOLLIN|EPOLLONESHOT
                                    //   （因为 EPOLLONESHOT 触发后自动摘除）
```

**错误处理路径（do...while(0) 的 break 跳到这里）**:
```
eventdel()           → 从 epoll 移除
close(ev->fd)        → 关闭 socket
map.erase(ev->fd)    → 从 socket→event 映射中删除
delete ev            → 释放 myevent_s 对象
```

**设计精髓 — 接收和处理分离到两个线程**:

```
    线程A (recv_task)         →        线程B (Buffer_Deal)
    ─────────────────                    ─────────────────
    read 收包头                        （空，等待任务）
    recv 收包体                            ↓
    Producer_add(Buffer_Deal) ──→     从队列取出任务
    eventadd 重新注册                      ↓
    return 结束                        调用 DealData 处理业务
```

如果接收和处理在同一个线程：处理慢（比如查数据库耗时 50ms）会阻塞接收，导致 TCP 接收缓冲区积压甚至丢包。

### 4.7 Buffer_Deal — 处理线程函数

[block_epoll_net.cpp:203-218](NetDisk_Server/src/block_epoll_net.cpp)

```cpp
void *Block_Epoll_Net::Buffer_Deal(void *arg) {
    DataBuffer *buffer = (DataBuffer *)arg;
    if (!buffer) return NULL;

    // 调用回调 → TcpKernel::DealData → 协议分发 → 业务处理
    buffer->pNet->m_recv_callback(buffer->sockfd, buffer->buf, buffer->nlen);

    // 清理
    delete[] buffer->buf;
    delete buffer;
    return 0;
}
```

`m_recv_callback` 就是 `TcpKernel::DealData`（在 InitNet 时注册）。处理完成后释放 buf 和 DataBuffer。

### 4.8 SendData — 发送数据

[block_epoll_net.cpp:227-252](NetDisk_Server/src/block_epoll_net.cpp)

```
SendData(fd, szbuf, nlen)
 ├─ nPackSize = nlen + 4                     // 总长度 = 数据 + 4字节协议头
 ├─ vector<char> vecbuf(nPackSize)           // 分配缓冲区
 ├─ *(int*)buf = nlen                         // 前4字节写入数据长度
 ├─ memcpy(buf+4, szbuf, nlen)               // 后面拷贝数据
 └─ send(fd, buf, nPackSize, 0)              // 一次性发送
```

**发送格式**:
```
+──────────────+────────────────────────────+
| 4字节: nlen  |  nlen 字节: 协议包数据      |
+──────────────+────────────────────────────+
```

与接收端 `recv_task` 中先 `read` 4 字节包头再 `recv` 包体的逻辑完全对应。

### 4.9 Socket 配置函数（4个）

[block_epoll_net.cpp:254-283](NetDisk_Server/src/block_epoll_net.cpp)

| 函数 | 作用 | 参数 |
|------|------|------|
| `setNonBlockFd(fd)` | 设置非阻塞模式 | `fcntl(fd, F_SETFL, O_NONBLOCK)` |
| `setRecvBufSize(fd)` | 接收缓冲区 256KB | `setsockopt(SO_RCVBUF, 256*1024)` |
| `setSendBufSize(fd)` | 发送缓冲区 128KB | `setsockopt(SO_SNDBUF, 128*1024)` |
| `setNoDelay(fd)` | 关闭 Nagle 算法 | `setsockopt(TCP_NODELAY, 1)` |

`setNoDelay` 关闭 Nagle 算法很重要：网盘传输的是 4096 字节的小块，如果 Nagle 开启会等待 ACK 或攒够 MSS，导致明显延迟。

---

## 五、Thread_pool — 线程池

共 6 个函数：

| 函数 | 说明 |
|------|------|
| `STRU_POOL_T` 构造函数 | 初始化互斥锁、条件变量、tids数组、环形队列 |
| `if_thread_alive` | 用 `pthread_kill(tid, 0)` 检查线程是否存在 |
| `Pool_create` | 创建 min 个 Custom 工作线程 + 1 个 Manager 管理线程 |
| `Producer_add` | 生产者：将任务加入环形队列 |
| `Custom` | 消费者：从队列取任务执行 |
| `Manager` | 管理者：每 10s 检查负载，动态扩缩容 |

### 5.1 数据结构

```cpp
// 任务节点
typedef struct {
    void *(*task)(void *);  // 函数指针
    void *arg;               // 参数
} task_t;

// 线程池核心结构体
typedef struct STRU_POOL_T {
    int thread_max;          // 最大线程数 200
    int thread_min;          // 最小线程数 10
    int thread_alive;        // 存活线程数
    int thread_busy;         // 忙碌线程数（正在执行任务）
    int thread_shutdown;     // 关闭标志
    int thread_wait;         // 需退出的线程数（缩容信号）

    // 环形队列
    int queue_max;           // 队列最大容量 50000
    int queue_cur;           // 当前任务数
    int queue_front;         // 队头（生产者写入位置）
    int queue_rear;          // 队尾（消费者读取位置）
    task_t *queue_task;      // 任务数组

    pthread_cond_t not_full;  // 队列非满条件变量
    pthread_cond_t not_empty; // 队列非空条件变量
    pthread_mutex_t lock;     // 全局互斥锁

    pthread_t *tids;         // 线程 ID 数组
    pthread_t manager_tid;   // 管理线程 ID
} pool_t;
```

**环形队列**：`queue_front` 是生产者写入位置，`queue_rear` 是消费者读取位置。都通过 `% queue_max` 取模实现环形。

### 5.2 STRU_POOL_T 构造函数

[Thread_pool.cpp:5-38](NetDisk_Server/src/Thread_pool.cpp)

```
STRU_POOL_T(max=200, min=10, que_max=50000)
 ├─ 初始化所有数值字段（thread_alive=0, thread_busy=0...）
 ├─ pthread_mutex_init(&lock)          // 初始化互斥锁
 ├─ pthread_cond_init(&not_full)       // 初始化"非满"条件变量
 ├─ pthread_cond_init(&not_empty)      // 初始化"非空"条件变量
 ├─ malloc(tids, sizeof(pthread_t)*200) // 分配线程ID数组
 └─ malloc(queue_task, sizeof(task_t)*50000) // 分配任务队列
```

### 5.3 Pool_create — 创建线程池

[Thread_pool.cpp:54-75](NetDisk_Server/src/Thread_pool.cpp)

```
Pool_create(max=200, min=10, que_max=50000)
 ├─ new STRU_POOL_T(200, 10, 50000)    // 创建结构体
 ├─ for(i=0; i<10; i++)                // 创建 10 个工作线程
 │   └─ pthread_create(&tids[i], Custom, m_pool)
 │       └─ thread_alive++
 └─ pthread_create(&manager_tid, Manager, m_pool)  // 创建 1 个管理线程
```

启动时 10 个 Custom 线程 + 1 个 Manager 线程 = 共 11 个线程。

### 5.4 Producer_add — 生产者

[Thread_pool.cpp:79-106](NetDisk_Server/src/Thread_pool.cpp)

```
Producer_add(task_func, arg)
 ├─ lock()
 ├─ while(队列满 && 线程池未关闭)
 │   └─ pthread_cond_wait(&not_full)     // 等待消费者取走任务
 ├─ if(线程池已关闭) → unlock(), return -1
 ├─ queue_task[queue_front] = {task_func, arg}  // 放入队列
 ├─ queue_front = (queue_front+1) % queue_max    // 头指针前移
 ├─ queue_cur++                                  // 任务计数+1
 ├─ pthread_cond_signal(&not_empty)              // 唤醒一个消费者
 └─ unlock()
```

`not_full` 条件变量防止队列溢出。当 50000 个槽位全满时，生产者阻塞等待。

### 5.5 Custom — 消费者（工作线程）

[Thread_pool.cpp:109-152](NetDisk_Server/src/Thread_pool.cpp)

```
Custom(pool)
 └─ while(pool->thread_shutdown)              // 线程池存活期间循环
     ├─ lock()
     ├─ while(队列空 && 未关闭)
     │   └─ pthread_cond_wait(&not_empty)      // 等待任务
     ├─ if(已关闭) → unlock(), pthread_exit()
     │
     ├─ if(thread_wait>0 && alive > min)       // ★ 缩容退出检查
     │   ├─ thread_wait--
     │   ├─ thread_alive--
     │   ├─ unlock()
     │   └─ pthread_exit()                     // 自愿退出
     │
     ├─ 从 queue_rear 取任务                    // 出队
     ├─ queue_rear = (queue_rear+1) % queue_max
     ├─ queue_cur--
     ├─ pthread_cond_signal(&not_full)          // 唤醒等待的生产者
     ├─ thread_busy++
     ├─ unlock()
     │
     ├─ (*task.task)(task.arg)                  // ★ 执行任务（无锁）
     │
     ├─ lock()
     ├─ thread_busy--
     └─ unlock()
```

**关键设计 — 协作式线程退出**: Manager 不暴力 `pthread_cancel`，而是：
1. 设置 `thread_wait = 10`
2. 发 10 次 `pthread_cond_signal(&not_empty)` 唤醒 10 个阻塞的 Custom
3. Custom 被唤醒后检查 `thread_wait > 0 && alive > min`，满足则自减计数并 `pthread_exit()`

### 5.6 Manager — 管理线程（动态扩缩容）

[Thread_pool.cpp:155-205](NetDisk_Server/src/Thread_pool.cpp)

```
Manager(pool)
 └─ while(pool->thread_shutdown)
     ├─ 读取 alive, busy, cur（快照）
     │
     ├─ ★ 扩容条件：(cur > alive-busy || busy/alive >= 80%) && alive < max
     │   └─ 批量创建 10 个线程
     │       └─ 找 tids 中空闲槽位（tid==0 或线程已死）
     │           └─ pthread_create(Custom)
     │               └─ thread_alive++
     │
     ├─ ★ 缩容条件：busy*2 < alive-busy && alive > min
     │   │         （空闲线程超过存活的2/3，即利用率<33%）
     │   ├─ thread_wait = _DEF_COUNT (10)
     │   └─ 发 10 次 pthread_cond_signal(&not_empty)
     │
     └─ sleep(_DEF_TIMEOUT)  // 10秒检查一次
```

**扩容触发条件（满足任一）**:
- `cur > alive - busy`：排队任务多于空闲线程
- `busy/alive >= 80%`：线程利用率超过 80%

**缩容触发条件（同时满足）**:
- `busy * 2 < alive - busy`：忙碌线程不到空闲线程的一半（利用率很低）
- `alive > min`：存活线程多于最小值

### 5.7 if_thread_alive — 检查线程存活

[Thread_pool.cpp:42-51](NetDisk_Server/src/Thread_pool.cpp)

```cpp
int thread_pool::if_thread_alive(pthread_t tid) {
    if (pthread_kill(tid, 0) == -1) {
        if (errno == ESRCH)   // 线程不存在
            return FALSE;
    }
    return TRUE;
}
```

`pthread_kill(tid, 0)` 不发送任何信号（signo=0），只做错误检查。ESRCH 表示线程不存在，用于扩容时找空闲的 tids 槽位。

---

## 六、辅助数据结构

### 6.1 myevent_s — Epoll 事件封装

[block_epoll_net.h:91-141](NetDisk_Server/include/block_epoll_net.h)

| 字段 | 说明 |
|------|------|
| `fd` | 监听 socket 或客户端 socket |
| `epoll_fd` | epoll_create 返回的句柄 |
| `events` | 监听的事件类型（EPOLLIN\|EPOLLONESHOT） |
| `status` | 1=已注册到 epoll, 0=未注册 |
| `pNet` | 指向 Block_Epoll_Net 的回溯指针 |

**三个方法**:

```
eventset(fd, epoll_fd)
  → 初始化 fd、epoll_fd、events=0、status=0

eventadd(events)
  → if status==1: EPOLL_CTL_MOD  (已在树上→修改)
  → if status==0: EPOLL_CTL_ADD  (不在树上→添加)
  → 自动检测状态，调用方无需关心

eventdel()
  → if status==1: EPOLL_CTL_DEL, status=0
```

**eventadd 的自动 MOD/ADD 检测**：因为 EPOLLONESHOT 触发后事件被摘除（status 并未重置为 0），但 epoll 内部已移除该 fd。所以 `recv_task` 处理完后调用 `eventadd(ev->events)` 时：
- status==1 → 执行 EPOLL_CTL_MOD（实则重新激活）
- MOD 与 ADD 在此场景下等效，内核会自动处理

### 6.2 MyMap<K,V> — 线程安全的 map

[block_epoll_net.h:44-87](NetDisk_Server/include/block_epoll_net.h)

| 方法 | 操作 |
|------|------|
| `find(k, v)` | 查找，结果写入引用参数 v，返回 bool |
| `insert(k, v)` | 插入/覆盖 |
| `erase(k)` | 删除 |
| `IsExist(k)` | 判断是否存在 |

每个方法内部都是 `lock → std::map操作 → unlock`，用 `pthread_mutex_t` 保护。

**find 的拷贝语义**：查找到的值通过 `v = m_map[k]` **拷贝**到引用参数。对于 `MyMap<int, myevent_s*>` 是拷贝指针（浅拷贝），不会造成性能问题。

### 6.3 DataBuffer — 数据缓冲区

[block_epoll_net.h:31-41](NetDisk_Server/include/block_epoll_net.h)

```cpp
struct DataBuffer {
    Block_Epoll_Net *pNet;  // 回溯指针
    int sockfd;              // 客户端 fd
    char *buf;               // 数据指针
    int nlen;                // 数据长度
};
```

用于在 `recv_task` 和 `Buffer_Deal` 之间传递数据。创建在 `recv_task`（new），释放在 `Buffer_Deal`（delete）。

---

## 七、一个请求的完整处理流程（以文件上传为例）

```
客户端发送数据
     ↓
[1] epoll_wait 检测到 fd 可读
     ↓
[2] EventLoop → recv_event()
     ↓
[3] Producer_add(recv_task)          ← 主线程提交
     ↓
[4] 【线程A】recv_task:
     read 4字节包头 → nPackSize
     new char[nPackSize]
     while循环 recv 收完包体
     new DataBuffer
     Producer_add(Buffer_Deal)        ← 再次提交到线程池
     eventadd 重新注册 EPOLLONESHOT
     ↓
[5] 【线程B】Buffer_Deal:
     m_recv_callback(sockfd, buf, nlen)
       ↓
     TcpKernel::DealData              ← 静态函数，协议分发
       ↓
     (m_logic->*pf)(clientfd, buf, nlen)
       ↓
     CLogic::dealFileContentRq        ← 业务处理
       ↓
     SendData → send()                ← 回复客户端
     ↓
     delete[] buf                     ← 释放缓冲区
     delete buffer
```

**线程切换**: 主线程(epoll) → 线程A(recv) → 线程B(deal)，共 3 次切换。

---

## 八、关键设计决策总结

| 决策 | 选择 | 原因 |
|------|------|------|
| Epoll 模式 | LT（水平触发）| 更简单，不会丢失事件 |
| 线程安全 | EPOLLONESHOT | 同一 fd 同时只有一个线程处理 |
| 接收/处理 | 分离到两个线程 | 避免慢处理阻塞接收 |
| 处理模型 | 函数指针回调 | 网络层与业务层解耦 |
| 线程退出 | 协作式（条件变量）| 比 pthread_cancel 更安全 |
| 锁粒度 | 每操作一把大锁 | 简单可靠，map 操作本身很快 |
| 任务队列 | 环形数组（50K） | 比链表 cache 友好，固定内存 |
| 发送 | 阻塞 send | 简单，LT 模式下不需要 EPOLLOUT |
| 监听 socket | 非阻塞 | 防止 accept 边缘情况 |
| 客户端 socket | 默认阻塞 | recv_task 中用 while 循环保证收完 |

---

## 九、已知问题

1. **accept_event 中第 126 行**：应为 `setSendBufSize(clientfd)` 却写了 `setRecvBufSize`，导致发送缓冲区未设置
2. **recv_task 只处理一个包**：即使 TCP 缓冲区有多个完整包，也只收一个就重新注册事件，频繁 epoll_ctl
3. **无主动回收**：`~Block_Epoll_Net()` 是空的，线程池、epoll fd、事件对象均未释放
4. **closed fd 通知**：客户端断开后 `recv_task` 返回 -1，走 error 路径关闭 fd — 但没有通知上层业务逻辑
