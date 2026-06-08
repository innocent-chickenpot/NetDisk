# 网盘客户端在线视频播放 — 设计文档

日期：2026-06-08 | 状态：已确认

## 目标

网盘客户端双击视频文件直接在线播放，不下载到本地磁盘，全程内存流式传输。

## 方案

方案 A：FFmpeg 自定义 AVIO + StreamBuffer 内存缓冲。纯内存，不落盘，服务端无改动。

## 架构

```
网盘服务端 <──TCP──> CKernel <──信号/槽──> VideoPlayer(FFmpeg+SDL2) ──QImage──> PlayerDialog
                        │                      ▲
                        │    ┌─────────────────┐
                        └───>│  StreamBuffer   │<── FFmpeg 自定义 AVIO read/seek
                             └─────────────────┘
```

## 播放流程

1. 用户在 MainDialog 文件列表中双击视频文件（或右键菜单"在线播放"）
2. CKernel 发送 DOWNLOAD_FILE_RQ，服务端回复 FILE_HEADER_RS（含文件大小）
3. CKernel 创建 StreamBuffer → PlayerDialog → VideoPlayer，注入 AVIO
4. FFmpeg 调用 read() 回调 → 触发 CKernel 发 FILE_CONTENT_RQ → 数据写入 StreamBuffer → FFmpeg 解码播放
5. Seek（拖进度条）→ FFmpeg 调 seek() 回调 → 触发 CONTINUE_DOWNLOAD_RQ → 缓冲清空从新位置继续
6. 关闭窗口 → 停止拉取 → 释放所有资源

## 组件设计

### 1. StreamBuffer（新增）

线程安全的环形缓冲区，生产者-消费者模式。

- **生产者**：CKernel 网络线程，收到 4096 字节数据块后写入
- **消费者**：FFmpeg AVIO read 回调，按需读取
- **核心字段**：8MB 环形 buffer、readPos、writePos、dataSize、eof、totalSize
- **同步**：QMutex + QWaitCondition，读写端各自阻塞等待
- **流控**：低水位 2MB 时触发继续请求；高水位 6MB 时暂停请求
- **Seek**：目标在缓冲范围内直接移动 readPos；范围外清空缓冲，触发 CONTINUE_DOWNLOAD_RQ

### 2. VideoPlayer 改造（改造现有）

数据源从"本地文件"改为"StreamBuffer + AVIO"。

- 删除 `m_fileName` 和 `setFileName()`，新增 `setStreamBuffer(StreamBuffer*)`
- `run()` 中删除 `avformat_open_input(filePath)`，改为 `avio_alloc_context()` + `avformat_alloc_context()`
- 读帧循环 `av_read_frame()` 不变，FFmpeg 自动走 AVIO 回调
- 新增两个 C 回调函数：`stream_read_callback`（阻塞读）、`stream_seek_callback`（跳转）
- 暂停/停止逻辑不变，解码线程和音频线程不变

### 3. PlayerDialog 改造

- 删除"打开文件"按钮及相关逻辑
- 关闭窗口时释放 StreamBuffer 并通知 CKernel
- 播放/暂停/停止/进度条逻辑保持不变

### 4. CKernel 集成

- 新增 `slot_playVideo(int fileid, QString dir)` 槽函数
- 新增 `PlayContext` 结构体：持有 StreamBuffer*、PlayerDialog*、VideoPlayer*、fileid
- 用 QMap<int, PlayContext*> 管理播放上下文（key 为 timestamp）
- 现有 FILE_CONTENT_RQ 处理逻辑新增一条路径：数据同时写入 StreamBuffer
- Seek 时触发 CONTINUE_DOWNLOAD_RQ

### 5. MainDialog 集成

- 右键菜单新增"在线播放"选项
- 双击视频类型文件（mp4/avi/mkv/webm/mov/flv/wmv）触发播放，不再触发下载
- 新增信号 `SIG_playVideo(int fileid, QString dir)`

## 线程模型（不变）

| 线程 | 职责 |
|------|------|
| QThread (run) | Demux：从 AVIO 读包分发到视频/音频队列 |
| SDL_Thread (video_thread) | 视频解码渲染 |
| SDL 内部音频线程 | 调用 audio_callback 解码播放 |

## 文件改动清单

| 文件 | 改动类型 | 说明 |
|------|----------|------|
| streambuffer.h/.cpp | **新增** | StreamBuffer 线程安全缓冲区 |
| videoplayer.h/.cpp | **改造** | 本地文件 → AVIO + StreamBuffer |
| playerdialog.h/.cpp/.ui | **改造** | 去掉文件浏览，增加关闭清理 |
| playcontext.h | **新增** | PlayContext 结构体定义 |
| ckernel.h/.cpp | **修改** | 新增播放创建/管理/数据分发逻辑 |
| maindialog.h/.cpp/.ui | **修改** | 右键菜单 + 双击触发 + 视频类型判断 |
| NetDisk.pro | **修改** | 添加 FFmpeg + SDL2 依赖 |
| packdef.h | **不改** | 完全复用现有协议 |
| 服务端 | **不改** | 无任何改动 |

## 关键约束

- 依赖：FFmpeg 4.2.2（`ffmpeg-4.2.2/`）、SDL2 2.0.10（`SDL2-2.0.10/`），已随 RadioPlayerDemo 提供
- 单文件上限：约 2GB（受 FileInfo::size 32 位 int 限制）
- 文件编码：GB2312（与现有系统一致）
- 缓冲区固定 8MB，视频越大消耗内存不变
