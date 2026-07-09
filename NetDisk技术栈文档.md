# NetDisk 网盘系统 — 技术栈全览

---

## 总览

| 维度 | 客户端 | 服务端 |
|------|--------|--------|
| 语言 | C++11 | C++11 |
| 框架 | Qt 5.x | 无 |
| 构建 | qmake | qmake（CONFIG -= qt） |
| 平台 | Windows | Linux |
| GUI | Qt Widgets（.ui 文件） | 无（控制台程序） |
| 网络模型 | 多线程（独立接收线程） | Epoll I/O 多路复用 + 线程池 |
| 数据库 | SQLite（通过 Qt SQL 模块） | MySQL（原生 C API） |
| 协议 | 自定义二进制协议 | 自定义二进制协议 |
| 并发 | Qt 事件循环 + _beginthreadex | pthread + 自实现线程池 |

---

## 一、编程语言

### C++11

项目整体使用 C++11 标准（服务端 .pro 文件中有 `CONFIG += c++11`）。

**实际使用的 C++11 特性**：

| 特性 | 位置 | 说明 |
|------|------|------|
| 静态局部变量线程安全初始化 | `CKernel::GetInstance()` / `TcpKernel::GetInstance()` | Meyer's Singleton 线程安全 |
| `auto` | 各处 | 自动类型推导 |
| `nullptr` | 各处 | 替代 NULL 宏 |
| 范围 for 循环 | 部分使用 | 容器遍历 |
| STL 容器 | 各处 | `std::map`、`std::vector`、`std::string`、`std::list` |
| `CONFIG += c++11` | `NetDisk_Server/NetDisk.pro` | 启用 C++11 编译 |

---

## 二、客户端技术栈

### 2.1 框架层

#### Qt 5（Widgets 模块）

| 技术点 | 使用的类/机制 | 说明 |
|--------|-------------|------|
| 应用程序框架 | `QApplication` | 主事件循环 `a.exec()` |
| 窗口系统 | `QDialog` | LoginDialog、MainDialog 均继承 QDialog |
| UI 设计 | `.ui` 文件（UIC 编译） | 可视化布局，编译时转为 `ui_xxx.h` |
| 信号/槽 | `signal` / `slot` / `QObject::connect` | 核心通信机制，约 25+ 个 connect 调用 |
| 表格控件 | `QTableWidget` / `QTableWidgetItem` | 文件列表、上传中、下载中、分享四个标签页 |
| 进度条 | `QProgressBar` | 上传/下载实时进度 |
| 按钮 | `QPushButton` | 暂停/继续、打开文件夹等 |
| 标签页 | `QTabWidget` | 文件列表/传输/分享分页 |
| 右键菜单 | `QMenu` / `QAction` | 文件操作上下文菜单 |
| 文件对话框 | `QFileDialog` | 选择上传文件/文件夹 |
| 输入对话框 | `QInputDialog` | 新建文件夹命名、输入分享码 |
| 消息框 | `QMessageBox` | 错误/成功提示 |
| 定时器 | 隐式使用（processEvents） | UI 响应保持 |
| 自定义控件 | `MyTableWidgetItem` | 继承 QTableWidgetItem，绑定 FileInfo |

#### Qt Core 模块

| 技术点 | 使用的类/机制 | 说明 |
|--------|-------------|------|
| 字符串 | `QString` | UTF-16 内部编码，`.arg()` 格式化 |
| 配置读写 | `QSettings` | INI 文件读写 `config.ini` |
| 日期时间 | `QDateTime` | 生成 timestamp |
| 目录操作 | `QDir` | `mkdir()` / `mkpath()` 创建本地目录 |
| 文件信息 | `QFileInfo` | 获取文件名、大小等 |
| 进程调用 | `QProcess` | `explorer /select,path` 打开文件夹 |
| 正则表达式 | `QRegExp` | 手机号格式校验 |
| 字符编码 | `QTextCodec` | UTF-8 ↔ GB2312 转换 |

#### Qt SQL 模块

| 技术点 | 使用的类/机制 | 说明 |
|--------|-------------|------|
| 数据库驱动 | `QSqlDatabase` + `QSQLITE` 驱动 | 连接 SQLite |
| 查询 | `QSqlQuery` | `exec()` 执行 SQL，`next()` 遍历结果 |
| SQL 语句 | 字符串拼接 | INSERT / SELECT / DELETE |

### 2.2 网络层

#### Mediator 模式（抽象层）

```
CKernel → INetMediator（抽象接口，QObject 子类）
              └── TcpClientMediator（中介者实现）
                    └── INet（抽象接口）
                          └── TcpClient（Winsock2 实现）
```

| 类 | 职责 |
|----|------|
| `INetMediator` | 定义通信抽象：`OpenNet`、`CloseNet`、`SendData`、`DealData` |
| `TcpClientMediator` | 连接 CKernel 和 TcpClient，断线重连逻辑 |
| `INet` | 底层网络抽象：`InitNet`、`UnInitNet`、`SendData`、`RecvData` |
| `TcpClient` | Winsock2 实现，创建独立线程循环接收数据 |

#### Windows Socket（Winsock2 API）

| 技术点 | API / 机制 | 说明 |
|--------|-----------|------|
| 初始化 | `WSAStartup(MAKEWORD(2,2), ...)` | 加载 Winsock DLL |
| 创建 Socket | `socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)` | TCP 套接字 |
| 连接 | `connect()` | 阻塞连接服务端 |
| 发送 | `send()` | 4字节包头 + 数据一次发送 |
| 接收 | `recv()` 循环 | 先读 4 字节包头，再读 N 字节数据 |
| TCP 选项 | `setsockopt(TCP_NODELAY)` | 禁用 Nagle 算法 |
| 线程 | `_beginthreadex`（Windows 特有） | 创建接收线程 |
| IP 地址 | `gethostbyname` / `inet_ntoa` | DNS 解析 / IP 格式化 |
| 退出清理 | `WSACleanup()` | 卸载 Winsock DLL |

#### 粘包处理

```
发送格式：[4字节长度 N][N 字节数据]
接收流程：先 recv 4 字节 → 得 N → 循环 recv 直到收完 N 字节
```

### 2.3 存储层

#### SQLite（本地持久化）

| 技术点 | 说明 |
|--------|------|
| 数据库文件 | `{exe_dir}/database/{userid}.db`，每个用户独立 |
| 表 | `t_upload`、`t_download`（结构相同） |
| 字段 | timestamp, f_id, f_name, f_dir, f_time, f_size, f_md5, f_type, f_absolutePath |
| 用途 | 断点续传任务持久化，程序重启后恢复未完成任务 |

### 2.4 文件处理

| 技术点 | API / 机制 | 说明 |
|--------|-----------|------|
| 文件读写 | `fopen` / `fread` / `fwrite` / `fclose` | C 标准库 FILE* |
| 文件定位 | `fseek(file, pos, SEEK_SET)` | 断点续传跳转 |
| 文件大小 | `ftell` | 获取当前读写位置 |
| 目录创建 | `QDir::mkdir()` / `QDir::mkpath()` | 递归创建本地目录结构 |
| 文件遍历 | `QDir::entryInfoList()` + 递归 | 文件夹上传时递归遍历本地文件 |

### 2.5 加密/校验

| 技术点 | 说明 |
|--------|------|
| **MD5** | 自实现 `md5.cpp`，用于文件完整性校验和密码哈希 |
| 密码加密 | `MD5(password + "_" + "1234")`（弱安全性，仅教学用途） |
| 文件秒传 | `MD5(文件完整内容)`，发送到服务端查重 |
| 大文件 MD5 | `getFileMD5(path)` 分块计算（避免一次性加载整个文件到内存） |

### 2.6 编码

| 技术点 | API | 说明 |
|--------|-----|------|
| UTF-8 → GB2312 | `QTextCodec::codecForName("GB2312")->fromUnicode()` | 文件名从 UTF-8 转 GB2312 以适应 Windows 文件系统 |
| GB2312 → UTF-8 | `QTextCodec::codecForName("GB2312")->toUnicode()` | 文件名从 GB2312 转 UTF-8 用于网络传输 |

---

## 三、服务端技术栈

### 3.1 网络层

#### Epoll I/O 多路复用（Linux）

| 技术点 | API / 机制 | 说明 |
|--------|-----------|------|
| 创建 epoll 实例 | `epoll_create(MAX_EVENTS)` | 创建 epoll 文件描述符 |
| 添加/修改监听 | `epoll_ctl(EPOLL_CTL_ADD/MOD/DEL)` | 注册/修改/删除 fd |
| 等待事件 | `epoll_wait(events, timeout)` | 阻塞等待 I/O 事件 |
| 触发模式 | **LT（Level Trigger）** | 水平触发，缓冲区有数据就通知 |
| 一次性触发 | **EPOLLONESHOT** | 防止多线程处理同一 fd |
| 事件结构 | `struct epoll_event` | data.ptr 存储 myevent_s* 指针 |

#### Socket API（Linux）

| 技术点 | API | 说明 |
|--------|-----|------|
| 创建 Socket | `socket(AF_INET, SOCK_STREAM, 0)` | TCP 套接字 |
| 地址复用 | `setsockopt(SO_REUSEADDR)` | 重启后立即绑定端口 |
| 非阻塞 | `fcntl(fd, F_SETFL, O_NONBLOCK)` | 设置非阻塞模式 |
| 绑定 | `bind()` | 绑定 IP + 端口 |
| 监听 | `listen(fd, 128)` | 监听队列长度 128 |
| 接受连接 | `accept()` | 返回 clientfd |
| 发送 | `send()` | 4 字节包头 + 数据一次发送 |
| 接收 | `read()` / `recv()` | 接收数据 |
| 接收缓冲区 | `setsockopt(SO_RCVBUF, 256K)` | 256 KB |
| 发送缓冲区 | `setsockopt(SO_SNDBUF, 128K)` | 128 KB |
| 禁用 Nagle | `setsockopt(TCP_NODELAY)` | 实时性优化 |

#### 粘包处理（同客户端）

```
先读 4 字节 → 包长度 N → 循环读 N 字节 → 完整包
```

### 3.2 并发层

#### pthread（Linux 原生线程库）

| 技术点 | API / 机制 | 说明 |
|--------|-----------|------|
| 线程创建 | `pthread_create()` | 创建工作线程 |
| 线程退出 | `pthread_exit()` / `return` | 协作式退出 |
| 线程检测 | `pthread_kill(tid, 0)` | 检测线程是否存活（ESRCH 返回值） |
| 互斥锁 | `pthread_mutex_t` + `pthread_mutex_lock/unlock` | 保护临界区 |
| 条件变量 | `pthread_cond_t` + `pthread_cond_wait/signal/broadcast` | 生产者-消费者同步 |

#### 自实现线程池（thread_pool）

| 组件 | 说明 |
|------|------|
| 环形队列 | 数组 + `front`/`rear` 指针 + 取模运算，最大 50000 |
| 条件变量 | `not_empty`（消费者等待）、`not_full`（生产者等待） |
| Worker 线程 | 10～200 个，动态变化 |
| Manager 线程 | 每 10 秒检测负载并调整线程数 |
| 任务结构 | `task_t { void(*task)(void*); void* arg; }` |
| 两阶段处理 | `recv_task`（接收）→ `Buffer_Deal`（业务处理） |

#### 扩缩容策略

| 条件 | 动作 |
|------|------|
| `queue_cur > (alive - busy)` 任务多于空闲线程 | 扩容 +10 线程 |
| `busy / alive >= 80%` 忙碌率过高 | 扩容 +10 线程 |
| `busy * 2 < (alive - busy)` 忙碌 < 空闲的一半 | 缩容 -10 线程 |
| `alive >= max (200) 或 alive <= min (10)` | 停止扩/缩容 |

### 3.3 业务层

#### 设计模式

| 模式 | 实现 |
|------|------|
| **单例模式** | `TcpKernel::GetInstance()` Meyer's Singleton |
| **命令模式** | `PFUN m_NetPackMap[_DEF_PACK_COUNT]` 函数指针数组协议分发 |
| **外观模式** | `TcpKernel` 封装网络+数据库+业务逻辑 |
| **生产者-消费者** | 线程池 |

#### 协议分发

```cpp
// O(1) 分发
int type = *(int*)buf;                    // 读取协议头
int index = type - _DEF_PACK_BASE;         // 映射到 0～99
PFUN pf = m_netPackMAP[index];            // 查函数指针数组
if (pf) (m_logic->*pf)(clientfd, buf, len); // 调用成员函数
```

### 3.4 存储层

#### MySQL（原生 C API）

| 技术点 | API | 说明 |
|--------|-----|------|
| 初始化 | `mysql_init()` | 获取 MYSQL 句柄 |
| 连接 | `mysql_real_connect()` | 连接数据库服务器 |
| 字符集 | `mysql_set_character_set("utf8")` | UTF-8 编码 |
| 查询 | `mysql_query()` | 执行 SQL |
| 结果存储 | `mysql_store_result()` | 获取完整结果集 |
| 遍历结果 | `mysql_fetch_row()` | 逐行读取 |
| 更新 | `mysql_query()` | INSERT / UPDATE / DELETE |
| 关闭 | `mysql_close()` | 断开连接 |
| 线程安全 | `pthread_mutex_t` 包装 | 所有 SQL 操作加锁 |

#### 数据库设计

| 对象 | 说明 |
|------|------|
| **t_user** | 用户表：u_id, u_tel, u_password, u_name |
| **t_file** | 文件元数据表：f_id, f_size, f_path, f_count（引用计数）, f_MD5, f_state（0=上传中,1=完成）, f_type（file/folder） |
| **t_user_file** | 用户-文件关系表：u_id, f_id, f_dir, f_name, f_uploadtime, s_link（分享码）, s_linkTime |
| **user_file_info** | 视图：JOIN 三表，完整文件信息查询 |
| **触发器** | INSERT t_user_file → f_count+1；DELETE t_user_file → f_count-1，f_count≤0 删除 t_file 记录 |

#### 文件系统存储

| 技术点 | API | 说明 |
|--------|-----|------|
| 创建文件 | `open(path, O_CREAT\|O_WRONLY\|O_TRUNC, 0777)` | Linux 文件描述符 |
| 打开文件 | `open(path, O_RDONLY)` | 读取已有文件 |
| 写入 | `write(fd, buf, len)` | 文件块写入 |
| 读取 | `read(fd, buf, len)` | 文件块读取 |
| 文件定位 | `lseek(fd, offset, whence)` | 断点续传位置跳转 |
| 关闭 | `close(fd)` | 关闭文件描述符 |
| 创建目录 | `mkdir(path, 0777)` | 创建用户/文件夹目录 |
| 删除目录 | `rmdir(path)` | 删除空目录 |
| 删除文件 | `unlink(path)` | 删除物理文件 |
| 路径格式 | `/home/colin/NetDisk/{userid}/{dir}/{MD5}` | 内容寻址存储 |

### 3.5 数据结构

#### MyMap<K,V> — 线程安全 Map

```cpp
template<typename K, typename V>
class MyMap {
    std::map<K, V> m_map;
    pthread_mutex_t m_mutex;
    // insert / find / erase / IsExist — 全部加锁
};
```

**应用场景**：
- `m_mapSockfdToEvent`：socket fd → myevent_s* 映射
- `m_mapIDToUserInfo`：userid → UserInfo* 会话映射
- `m_mapTimestampToFileInfo`：复合 key → FileInfo* 传输任务映射

#### myevent_s — Epoll 事件封装

| 成员 | 说明 |
|------|------|
| `fd` | 文件描述符 |
| `events` | 监听事件类型（EPOLLIN/EPOLLOUT/EPOLLONESHOT） |
| `status` | 是否已在 epoll 树中（决定 ADD 还是 MOD） |
| `epoll_fd` | 所属 epoll 实例 |
| `pNet` | 回指 Block_Epoll_Net |
| `eventadd(events)` | 自动判断 epoll_ctl ADD 或 MOD |
| `eventdel()` | epoll_ctl DEL |

#### DataBuffer — 线程间数据传递

```cpp
struct DataBuffer {
    Block_Epoll_Net* pNet;  // 所属网络层
    int sockfd;             // 客户端 fd
    char* buf;              // 数据缓冲区（堆分配）
    int nlen;               // 数据长度
};
```

---

## 四、自定义二进制协议

### 协议体系

| 维度 | 说明 |
|------|------|
| 协议头范围 | `_DEF_PACK_BASE`（10000）到 `_DEF_PACK_BASE + _DEF_PACK_COUNT`（10100） |
| 协议总数 | 32 个（16 对请求/回复） |
| 包格式 | `[4字节包长度] [4字节PackType] [结构体数据...]` |
| 分发方式 | 函数指针数组，`type - BASE` 直接索引，O(1) |
| 变长支持 | C99 柔性数组成员 `struct Item items[]` |
| 字符编码 | 文件名 GB2312（有局限性） |

### 32 个协议列表

| 编号 | 协议名 | 方向 | 功能 |
|------|--------|------|------|
| 10000 | `REGISTER_RQ` | C→S | 注册请求（手机号+昵称+密码） |
| 10001 | `REGISTER_RS` | S→C | 注册结果 |
| 10002 | `LOGIN_RQ` | C→S | 登录请求（手机号+密码） |
| 10003 | `LOGIN_RS` | S→C | 登录结果（userid+昵称） |
| 10004 | `UPLOAD_FILE_RQ` | C→S | 上传请求（文件名+大小+MD5+目录） |
| 10005 | `UPLOAD_FILE_RS` | S→C | 上传应答（fileid） |
| 10006 | `FILE_CONTENT_RQ` | 双向 | 文件块传输（4096字节+pos） |
| 10007 | `FILE_CONTENT_RS` | 双向 | 文件块确认 |
| 10008 | `GET_FILE_INFO_RQ` | C→S | 请求文件列表 |
| 10009 | `GET_FILE_INFO_RS` | S→C | 返回文件列表（柔性数组） |
| 10010 | `DOWNLOAD_FILE_RQ` | C→S | 请求下载文件 |
| 10011 | `FILE_HEADER_RQ` | S→C | 文件头信息（目录+文件名+大小+MD5） |
| 10012 | `FILE_HEADER_RS` | C→S | 文件头确认（已创建本地文件） |
| 10013 | `ADD_FOLDER_RQ` | C→S | 新建文件夹请求 |
| 10014 | `ADD_FOLDER_RS` | S→C | 新建文件夹应答 |
| 10015 | `QUICK_UPLOAD_RS` | S→C | 秒传通知（MD5匹配，跳过传输） |
| 10016 | `SHARE_FILE_RQ` | C→S | 分享文件请求（fileid数组） |
| 10017 | `SHARE_FILE_RS` | S→C | 分享文件应答 |
| 10018 | `MY_SHARE_RQ` | C→S | 请求我的分享列表 |
| 10019 | `MY_SHARE_RS` | S→C | 返回分享列表（柔性数组） |
| 10020 | `GET_SHARE_RQ` | C→S | 获取分享内容（输入分享码） |
| 10021 | `GET_SHARE_RS` | S→C | 返回分享文件列表 |
| 10022 | `DOWNLOAD_FOLDER_RQ` | C→S | 下载文件夹请求 |
| 10023 | `FOLDER_HEADER_RQ` | S→C | 文件夹头信息 |
| 10024 | `DELETE_FILE_RQ` | C→S | 删除文件/文件夹（fileid数组） |
| 10025 | `DELETE_FILE_RS` | S→C | 删除结果 |
| 10026 | `CHANGE_NAME_RQ` | C→S | 修改昵称请求 |
| 10027 | `CHANGE_NAME_RS` | S→C | 修改昵称应答 |
| 10028 | `CONTINUE_UPLOAD_RQ` | C→S | 续传查询（请求服务端pos） |
| 10029 | `CONTINUE_UPLOAD_RS` | S→C | 续传应答（返回当前pos） |
| 10030 | `CONTINUE_DOWNLOAD_RQ` | C→S | 续传下载（告知服务端已下载pos） |

---

## 五、文件 IO 体系

### 客户端（C 标准库）

| API | 用途 |
|-----|------|
| `fopen(path, "rb")` | 打开文件供上传读取 |
| `fopen(path, "wb")` | 创建文件供下载写入 |
| `fopen(path, "ab")` | 追加模式，供续传下载 |
| `fread(buf, 1, size, file)` | 读取文件块 |
| `fwrite(buf, 1, size, file)` | 写入文件块 |
| `fseek(file, offset, SEEK_SET)` | 跳到指定位置（续传） |
| `ftell(file)` | 获取当前读写位置 |
| `fclose(file)` | 关闭文件 |

### 服务端（POSIX 系统调用）

| API | 用途 |
|-----|------|
| `open(path, O_CREAT\|O_WRONLY\|O_TRUNC, 0777)` | 创建文件供上传写入 |
| `open(path, O_RDONLY)` | 打开文件供下载读取 |
| `open(path, O_WRONLY)` | 追加写入（续传） |
| `read(fd, buf, len)` | 读取文件块 |
| `write(fd, buf, len)` | 写入文件块 |
| `lseek(fd, offset, whence)` | 跳到指定位置（续传） |
| `close(fd)` | 关闭文件描述符 |
| `mkdir(path, 0777)` | 创建用户目录/文件夹 |
| `rmdir(path)` | 删除空目录 |
| `unlink(path)` | 物理删除文件 |

---

## 六、开发工具与构建

| 工具 | 说明 |
|------|------|
| **qmake** | Qt 项目构建工具，`.pro` 文件定义项目 |
| **Qt Creator** | 客户端 IDE（可选，可直接 qmake + make） |
| **GCC / g++** | Linux 服务端编译器 |
| **MSVC / MinGW** | Windows 客户端编译器 |
| **Git** | 版本控制 |
| **Wireshark / tcpdump** | 调试网络协议 |

### 构建配置（客户端 .pro 文件关键项）

```qmake
QT += core gui widgets sql network
TARGET = client
TEMPLATE = app
```

### 构建配置（服务端 .pro 文件关键项）

```qmake
CONFIG += console c++11
CONFIG -= qt          # 去掉 Qt 依赖
LIBS += -lpthread -lmysqlclient
```

---

## 七、技术栈按领域汇总

### 网络编程
- TCP Socket API（Winsock2 / Linux socket）
- Epoll I/O 多路复用（LT 模式 + EPOLLONESHOT）
- 自定义二进制协议（4 字节包头 + 结构体数据）
- 粘包处理（定长包头 + 循环接收）
- TCP_NODELAY 优化
- SO_REUSEADDR 地址复用
- SO_RCVBUF / SO_SNDBUF 缓冲区调优
- 非阻塞 I/O（`fcntl(O_NONBLOCK)`）

### 并发编程
- pthread 线程创建/销毁
- pthread_mutex_t 互斥锁
- pthread_cond_t 条件变量（not_empty / not_full）
- 生产者-消费者模型
- 动态线程池（10～200，Manager 线程扩缩容）
- 环形队列（数组 + 取模）
- 协作式线程退出（thread_wait 标志）
- Meyer's Singleton（C++11 线程安全）
- 线程安全的 MyMap<K,V>
- EPOLLONESHOT 避免多线程并发处理同一 Socket
- Windows `_beginthreadex` 创建接收线程
- Qt 跨线程信号/槽（QueuedConnection）

### 数据库
- MySQL C API（mysql_init / mysql_real_connect / mysql_query / mysql_store_result / mysql_fetch_row）
- SQLite（QSqlDatabase + QSQLITE 驱动 + QSqlQuery）
- 数据库视图（user_file_info JOIN 三表）
- 数据库触发器（引用计数自动增减）
- 数据库互斥锁保护（pthread_mutex_t / QMutex）

### 文件处理
- C 标准库：fopen / fread / fwrite / fseek / ftell / fclose
- POSIX 系统调用：open / read / write / lseek / close / mkdir / rmdir / unlink
- 内容寻址存储（文件以 MD5 命名）
- MD5 分块计算（避免大文件全部加载到内存）

### 密码学/哈希
- MD5 消息摘要算法（自实现）
- 文件完整性校验
- 密码哈希（MD5 + 固定盐值）
- 文件秒传去重（基于 MD5 查重）

### 设计模式
- 单例模式（Meyer's Singleton）
- 中介者模式（INetMediator 网络抽象层）
- 命令模式（函数指针数组协议分发）
- 观察者模式（Qt 信号/槽）
- 生产者-消费者模式（线程池）
- 外观模式（TcpKernel / CKernel 入口类）
- Bridge 模式（INet ↔ INetMediator ↔ CKernel）

### 字符编码
- UTF-8（服务端和网络传输）
- UTF-16（Qt QString 内部编码）
- GB2312（Windows 客户端文件系统）
- QTextCodec 编码转换

### C++ STL
- `std::map` — 各种映射表
- `std::vector` — 变长包缓冲区
- `std::string` — 字符串操作
- `std::list<std::string>` — SQL 查询结果
- `QMap` / `QList` / `QVector` — Qt 容器（客户端）

---

## 八、技术栈速查（面试一句话版）

> 项目使用 C++11，客户端基于 Qt5（Widgets + 信号/槽 + 网络/数据库模块）实现 Windows GUI，服务端用纯 C++ 跑在 Linux，基于 epoll（LT + EPOLLONESHOT）+ 自实现动态线程池（pthread + 环形队列 + 条件变量）实现高并发网络处理，MySQL 元数据存储（触发器 + 视图 + 引用计数），文件系统做内容寻址存储。自定义二进制协议（4 字节包头 + 结构体直接内存拷贝），通过函数指针数组做 O(1) 协议分发。支持注册登录、文件上传下载、断点续传、秒传去重（MD5）、文件夹递归操作、文件分享等功能。
