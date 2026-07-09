# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目概述

网盘系统（NetDisk），C++ 实现的客户端-服务端架构云存储系统。

## 构建与运行

### 服务端（Linux，纯 C++）
```bash
cd NetDisk_Server
qmake NetDisk.pro        # 生成 Makefile
make                     # 编译
./src/server             # 运行（默认端口 8003）
```
依赖：MySQL Client 库 (`libmysqlclient`)、pthread、epoll（Linux 环境）。

### 客户端（Qt5 + Windows）
```bash
cd NetDisk_Client
qmake NetDisk.pro        # 生成 Makefile（或直接在 Qt Creator 中打开 .pro 文件）
make                     # 编译
```
或者用 Qt Creator 打开 `NetDisk.pro` 直接构建。

依赖：Qt5（Core、Gui、Widgets）、SQLite（Qt SQL 模块）、FFmpeg 4.2.2（avcodec/avformat/avutil/swresample/swscale）、SDL2 2.0.10。

FFmpeg 和 SDL2 的 .lib/.dll 放在 `RadioPlayerDemo/ffmpeg-4.2.2/` 和 `RadioPlayerDemo/SDL2-2.0.10/` 目录下，客户端 .pro 已配置好 include/lib 路径。

### 配置文件
客户端启动后在同级目录查找 `config.ini`，不存在则自动创建默认配置：
```ini
[net]
ip=192.168.1.168
port=8003
```

## 架构总览

### 客户端分层

```
UI 层（Qt Widgets）
  └─ MainDialog / LoginDialog  ── 信号/槽机制
       └─ CKernel（单例，核心调度）
            ├─ INetMediator（网络抽象层，Mediator 模式）
            │    └─ TcpClientMediator → TcpClient（QTcpSocket）
            ├─ CSqlite（本地 SQLite，文件信息缓存/断点续传记录）
            └─ MD5（文件校验 + 密码加密）
```

- **CKernel** (`NetDisk_Client/ckernel.h`) 是客户端唯一核心单例，持有网络中介、数据库、UI 窗口指针，所有业务逻辑通过信号槽连接。
- **协议映射表**: `m_netPackMAP[_DEF_PACK_COUNT]` — 函数指针数组，协议头偏移量索引到对应的处理函数。
- **文件传输状态**: `m_mapTimestampToFileInfo`（`map<int, FileInfo>`）以 timestamp 为 key 跟踪文件上传/下载进度。
- 网络层使用 **Mediator 模式**，`INetMediator` 抽象基类屏蔽 TCP/UDP 差异。

### 服务端分层

```
网络层（Epoll + ThreadPool）
  └─ Block_Epoll_Net
       ├─ Epoll 事件循环（LT 模式 + EPOLLONESHOT）
       ├─ thread_pool（自实现，生产者-消费者）
       └─ MyMap<K,V>（线程安全的 std::map 封装）
       └─ TcpKernel（单例，核心调度）
            ├─ CLogic（业务逻辑处理）
            └─ CMysql（数据库操作封装）
```

- **TcpKernel** (`NetDisk_Server/include/TCPKernel.h`) 服务端单例核心，持有网络层和数据库。
- **CLogic** 持有 `TcpKernel` 指针，所有业务（注册/登录/上传/下载/分享）在此处理。
- **Block_Epoll_Net** 使用 epoll LT + EPOLLONESHOT 模式，接收和处理分离到线程池的不同线程，避免单个套接字并发问题。
- 数据传输：先发 4 字节包头（总长度），再发协议结构体（二进制直接内存拷贝）。
- **MyMap** (`block_epoll_net.h:44`) 是对 `std::map` 的 pthread_mutex 线程安全封装，用于存储 Socket→Event 映射和文件信息。

### 协议体系

二进制自定义协议，`packdef.h` 中定义（客户端和服务端各有一份副本，**需保持同步**）：

- 协议头范围：`_DEF_PACK_BASE(10000)` ~ `_DEF_PACK_BASE + _DEF_PACK_COUNT(100)`
- 每个协议包 = `PackType type` + 结构体数据
- 支持可变长包（柔性数组 `fileInfo[]`、`fileidArray[]`）

关键协议（共 32 个）：
- 注册/登录：`_DEF_PACK_REGISTER_RQ/RS`, `_DEF_PACK_LOGIN_RQ/RS`
- 文件上传：`UPLOAD_FILE_RQ/RS`, `FILE_CONTENT_RQ/RS`（4096 字节块），`QUICK_UPLOAD_RS`（秒传）
- 文件下载：`DOWNLOAD_FILE_RQ`, `FILE_HEADER_RQ/RS`, `DOWNLOAD_FOLDER_RQ`, `FOLDER_HEADER_RQ`
- 文件管理：`ADD_FOLDER_RQ/RS`, `DELETE_FILE_RQ/RS`, `CHANGE_NAME_RQ/RS`
- 分享：`SHARE_FILE_RQ/RS`, `MY_SHARE_RQ/RS`, `GET_SHARE_RQ/RS`
- 断点续传：`CONTINUE_UPLOAD_RQ/RS`, `CONTINUE_DOWNLOAD_RQ`

### 数据存储

- **服务端**: MySQL 数据库 `NetDisk`，存储用户信息（`t_user`）、文件元数据（`t_file`）、用户文件关系（`t_user_file`），使用触发器维护文件引用计数。实际文件存储在 `/home/colin/NetDisk/<userid>/`。
- **客户端**: 本地 SQLite 缓存上传/下载任务信息（`t_upload`, `t_download`），实现断点续传的任务恢复。

### 秒传机制

上传文件时先发送 MD5，服务端查询 `f_MD5` 是否已有 `f_state=1` 的记录，若存在则无需传输文件内容，直接插入用户文件关系记录（引用计数触发器 +1）。

### 暂停/续传机制

暂停时客户端设置 `isPause=1` 标志位，上传/下载循环检测到暂停标志时 `QThread::msleep(100)` 等待，同时 `processEvents` 保持 UI 响应。续传时发送 `CONTINUE_UPLOAD_RQ` / `CONTINUE_DOWNLOAD_RQ`，服务端通过 `lseek` 跳转到对应位置继续传输。

### UI 窗口

- `LoginDialog`：登录/注册界面
- `MainDialog`：主界面，含文件列表、上传中、下载中、分享四个标签页，右键菜单操作

## 注意事项

- 客户端 packdef.h 路径：`NetDisk_Client/netapi/net/packdef.h`
- 服务端 packdef.h 路径：`NetDisk_Server/include/packdef.h`
- 修改协议时需要同时更新这两份文件
- 服务端 `DEF_PATH` 硬编码为 `/home/colin/NetDisk/`，部署时需修改 `clogic.cpp:25`
- 文件传输使用 GB2312 编码兼容中文文件名（不兼容 Unicode）
- `FileInfo::size` 为 32 位 int，单文件上限约 2GB
- `CKernel` 和 `TcpKernel` 均为单例模式（静态局部变量实现线程安全）

### 视频播放（HTTP 流式点播）

视频播放不经过 NetDisk 自定义协议，而是走 HTTP 协议通过 Nginx 直接获取视频数据：

```
客户端 VideoPlayer（FFmpeg + SDL2）
  │ avformat_open_input("http://nginx/video?md5=xxx&ts=xxx")
  ▼
Nginx（静态文件服务 + secure_link 鉴权）
  │ 鉴权通过后返回视频文件（支持 HTTP Range）
  ▼
服务端磁盘 /home/colin/NetDisk/<userid>/<md5>/
```

**核心文件**：
- `videoplayer.h/cpp`：FFmpeg 解码 + SDL2 渲染，独立线程分别处理解封装、音频解码、视频解码
- `playerdialog.h/cpp/ui`：播放窗口，进度条拖动、暂停/恢复
- `packetqueue.h/cpp`：线程安全的 AVPacket 链表队列（SDL 锁+条件变量），解封装线程入队，音视频解码线程出队

**Seek 机制**：用户拖动进度条 → `av_seek_frame` 跳转 → `avcodec_flush_buffers` 清空解码器缓冲 → `packet_queue_flush` 清空包队列（`SDL_CondBroadcast` 唤醒阻塞线程）→ 设 `seek_reset=1` 让同步循环跳过旧帧。

**Nginx 配置要点**：
- `secure_link` 鉴权公式：`base64url(MD5(时间戳 + 用户ID + "密钥"))`，有效期 5 分钟
- FFmpeg 4.0+ 需要 `protocol_whitelist` 显式放行 HTTP 协议
- URL 构建用 `QUrl` 避免 `/` 被编码

**RadioPlayerDemo/**：独立的 Qt 工程，视频播放功能的前期原型验证程序，可单独编译运行，依赖 FFmpeg 和 SDL2 的 .dll。
