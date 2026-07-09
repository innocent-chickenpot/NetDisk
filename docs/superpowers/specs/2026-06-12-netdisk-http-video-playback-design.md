# 网盘客户端 HTTP 在线音视频播放 — 设计文档

日期：2026-06-12 | 状态：已确认 | 替代 AVIO 方案

## 方案选型

HTTP 渐进式下载替代自定义 TCP + AVIO + StreamBuffer 方案。

**选型理由：**
- FFmpeg 内置 HTTP 协议处理器，`avformat_open_input("http://...")` 一行代码替换数据源
- Seek 自动走 HTTP Range 请求（`Range: bytes=xxx-`），无需手动实现 StreamBuffer::seek()
- 播放器核心解码管线（解封装/音视频解码/同步/SDL渲染）完全不动
- 服务端 nginx 静态文件服务 + auth_request 鉴权，改动量极小
- 不依赖 StreamBuffer，删除约 200 行环形缓冲区代码

## 架构

```
┌─ NetDisk 客户端 ─────────────────────────────────────────┐
│                                                           │
│  MainDialog (双击视频/右键"在线播放")                       │
│    │ SIG_playVideo(fileid, dir)                           │
│    ▼                                                      │
│  CKernel                                                  │
│    ├─ 构造 HTTP URL:                                       │
│    │   http://server:8080/files/<userid>/<path>/<filename> │
│    │   ?token=MD5(userid+timestamp+secret)&ts=<timestamp> │
│    ├─ new PlayerDialog(VideoPlayer)                       │
│    └─ VideoPlayer→setUrl(url)                             │
│            │                                              │
│            ▼                                              │
│  VideoPlayer (QThread + FFmpeg 4.2.2 + SDL2 2.0.10)      │
│    avformat_open_input(http_url)   ← FFmpeg 内置 HTTP     │
│    av_read_frame → 解码 → 渲染                             │
│                                                           │
│  PlayerDialog (Qt Dialog)                                 │
│    m_timer → 每 100ms 更新进度条 + 当前时间                 │
│    slider 拖动 → av_seek_frame → HTTP Range 请求           │
│    pb_stop → stop() + 清理资源                             │
│                                                           │
└──────────────────────┬────────────────────────────────────┘
                       │ HTTP GET + Range (端口 8080)
                       ▼
┌─ 服务端 ─────────────────────────────────────────────────┐
│                                                           │
│  nginx (端口 8080)                                        │
│    location /files/ { alias /home/colin/NetDisk/; }       │
│    auth_request → 子请求发到 127.0.0.1:8003/auth           │
│                                                           │
│  NetDisk Server (端口 8003，现有)                          │
│    新增: 鉴权协议 (_DEF_PACK_AUTH_TOKEN)                   │
│    收到 token + userid + ts → 验证 MD5 → 返回 200/403     │
│    现有 DOWNLOAD_FILE 协议完全不动                          │
│                                                           │
└───────────────────────────────────────────────────────────┘
```

## 播放流程

```
用户双击视频文件 (maindialog.cpp)
  │
  ▼
CKernel::slot_playVideo(fileid, dir)
  ├─ 生成 timestamp + token
  ├─ 拼接 HTTP URL
  ├─ new PlayerDialog
  ├─ m_player->setUrl(httpUrl)
  └─ 显示播放窗口

VideoPlayer::run()
  ├─ SDL_Init + av_register_all
  ├─ avformat_open_input(httpUrl)    ← FFmpeg 发起 HTTP GET
  ├─ avformat_find_stream_info       ← 读头部几 MB 探测格式
  ├─ 找到音视频流 → 创建解码器 → 创建 PacketQueue
  ├─ 音频: SDL_OpenAudioDevice + audio_callback
  ├─ 视频: SDL_CreateThread(video_thread)
  └─ 主循环:
      while (!quit):
        av_read_frame → 分发到 audioq/videoq

用户拖动进度条:
  slider_valueChanged → av_seek_frame
    → FFmpeg HTTP 协议自动发 Range: bytes=xxx-
    → nginx 返回 206 Partial Content

用户关闭窗口:
  closeEvent → m_player->stop() → quit=true
    → 解码线程退出 → 主循环退出
    → 释放 FFmpeg/SDL 资源
    → CKernel::cleanupPlayContext
```

## 鉴权设计

**Token 生成（客户端）：**
```
token = MD5(ts + userid + "NetDisk_Secret_Key")
```

**URL 格式：**
```
http://<server_ip>:8080/files/<userid>/<dir>/<filename>?md5=<token>&ts=<timestamp>&uid=<userid>
```

例: `http://192.168.1.168:8080/files/1001/视频/电影.mp4?md5=abc123&ts=1718123456&uid=1001`

**鉴权流程（nginx secure_link 模块，纯 nginx 层验证，不进 C++ 服务端）：**
```
nginx 收到请求
  → secure_link 提取 ?md5= 参数作为校验值
  → secure_link_md5 本地计算 MD5(ts + uid + secret) 对比
  → 匹配 → 放行返回文件
  → 不匹配或过期 → 403
```
服务端零改动。

## 组件设计

### 1. VideoPlayer 改造

数据源从本地文件 → HTTP URL，其余解码管线不变。

- `m_fileName` (QString) → `m_url` (QString)
- `setFileName()` → `setUrl()`
- `run()` 中: `avformat_open_input(pFormatCtx, file_path, NULL, NULL)` → `avformat_open_input(pFormatCtx, m_url.toStdString().c_str(), NULL, NULL)`
- **注意**: FFmpeg 编译时需开启 HTTP 协议支持（`--enable-network`），RadioPlayerDemo 提供的 FFmpeg 4.2.2 已包含
- AVIO 回调和 StreamBuffer 全部删除

### 2. PlayerDialog 改造

**修复项（RadioPlayerDemo 原有问题）：**

| 问题 | 修复 |
|------|------|
| `on_pb_stop_clicked()` 空函数 | 调用 `m_player->stop()` + 关闭窗口 |
| `m_timer` 未连接 | `connect(&m_timer, SIGNAL(timeout()), this, SLOT(slot_updateProgress()))` |
| slider 无交互 | 连接 `sliderPressed/sliderMoved/sliderReleased` → 控制 seek |
| 时间标签不更新 | `slot_updateProgress()` 每 100ms 刷新 `lb_curTime` 和 slider |

**集成改动：**

- 删除 `pb_start`（"开始"按钮，在线播放不需要浏览文件）
- 窗口 `closeEvent` → `emit SIG_closePlay()` 通知 CKernel 回收资源
- `~PlayerDialog()` 不 delete VideoPlayer（生命周期由 CKernel 管理）
- 新增 `SIG_closePlay()` 信号

### 3. CKernel 集成

```cpp
// ckernel.h 新增
class PlayerDialog;
class VideoPlayer;

// private slots:
void slot_playVideo(int fileid, QString dir);

// private:
QMap<int, PlayerDialog*> m_mapPlayContext;  // timestamp → 播放窗口
void cleanupPlayContext(int timestamp);
```

```cpp
// ckernel.cpp slot_playVideo 实现
void CKernel::slot_playVideo(int fileid, QString dir) {
    // 1. 生成 timestamp 和 token
    int ts = QDateTime::currentSecsSinceEpoch();
    // token = MD5(ts + userid + secret)  — 与 nginx secure_link_md5 公式一致
    QString raw = QString::number(ts) + QString::number(m_id) + "NetDisk_Secret_Key";
    QString token = MD5::encrypt(raw.toStdString().c_str());
    
    // 2. 拼接 HTTP URL (参数名 md5 与 nginx secure_link 一致)
    QString fileName = getFileName(fileid);
    QString url = QString("http://%1:8080/files/%2/%3/%4?md5=%5&ts=%6&uid=%7")
        .arg(m_ip).arg(m_id).arg(dir).arg(fileName).arg(token).arg(ts).arg(m_id);
    
    // 3. 创建播放器
    PlayerDialog* dialog = new PlayerDialog;
    VideoPlayer* player = dialog->getVideoPlayer();
    player->setUrl(url);
    
    // 4. 管理生命周期
    connect(dialog, &PlayerDialog::SIG_closePlay, this, [this, ts]() {
        cleanupPlayContext(ts);
    });
    m_mapPlayContext[ts] = dialog;
    dialog->show();
}
```

### 4. MainDialog 集成

- 右键菜单新增「在线播放」选项
- 双击视频文件（mp4/avi/mkv/webm/mov/flv/wmv/rmvb/ts/m4v）触发播放而非下载
- 新增 `SIG_playVideo(int fileid, QString dir)` 信号

### 5. 服务端

**nginx 安装与配置：**
```bash
# 检查是否已安装
which nginx || nginx -v
# 未安装则安装 (Ubuntu/Debian)
sudo apt install nginx
```

**nginx 配置（`/etc/nginx/sites-enabled/netdisk` 或 `/etc/nginx/conf.d/netdisk.conf`）：**
```nginx
server {
    listen 8080;

    location /files/ {
        # secure_link 鉴权: md5=参数是客户端计算的 MD5(ts+uid+secret)
        secure_link $arg_md5,$arg_ts,$arg_uid;
        secure_link_md5 "$arg_ts$arg_uid NetDisk_Secret_Key";

        if ($secure_link = "") {
            return 403;
        }

        alias /home/colin/NetDisk/;
    }
}
```

**注意**: `secure_link_md5` 的表达式必须在 nginx.conf 的 http 块内声明，不能写在 location 里：
```nginx
http {
    # ... 其他配置 ...
    secure_link_md5 "$arg_ts$arg_uid NetDisk_Secret_Key";
    # ...
}
```

此方案服务端**完全零改动**，鉴权在 nginx 层用 `ngx_http_secure_link_module` 完成。

## 文件改动清单

| 文件 | 改动类型 | 说明 |
|------|----------|------|
| **RadioPlayerDemo 修复（独立验证）** |
| `RadioPlayerDemo/videoplayer.h` | 改 | 新增 `getCurrentPos()`、`getDuration()` 接口 |
| `RadioPlayerDemo/videoplayer.cpp` | 改 | `stop()` 设 quit=true；实现时长/位置查询 |
| `RadioPlayerDemo/playerdialog.h` | 改 | 新增 `slot_updateProgress`、slider slots |
| `RadioPlayerDemo/playerdialog.cpp` | 改 | 连接 m_timer、slider 信号；stop 按钮逻辑 |
| **NetDisk 客户端集成** |
| `NetDisk_Client/playerdialog.h` | 复制+改 | 去掉 pb_start，新增 SIG_closePlay |
| `NetDisk_Client/playerdialog.cpp` | 复制+改 | 集成版逻辑 |
| `NetDisk_Client/playerdialog.ui` | 复制 | 从 RadioPlayerDemo 复制 |
| `NetDisk_Client/videoplayer.h` | 复制+改 | setFileName → setUrl；去 AVIO/StreamBuffer 字段 |
| `NetDisk_Client/videoplayer.cpp` | 复制+改 | avformat_open_input(httpUrl) |
| `NetDisk_Client/packetqueue.h/.cpp` | 复制 | 从 RadioPlayerDemo 复制 |
| `NetDisk_Client/ckernel.h` | 改 | 新增 slot/成员 |
| `NetDisk_Client/ckernel.cpp` | 改 | 新增 slot_playVideo + cleanupPlayContext |
| `NetDisk_Client/maindialog.h` | 改 | 新增信号 + 槽 |
| `NetDisk_Client/maindialog.cpp` | 改 | 右键菜单 + 双击视频 |
| `NetDisk_Client/NetDisk.pro` | 改 | FFmpeg/SDL2 依赖 |
| **服务端** |
| nginx 配置 | 新增 | /files/ 静态服务 + secure_link_md5 鉴权 |
| 服务端代码 | 不改 | 使用 nginx secure_link 代替 C++ 鉴权端点 |

## 不再需要的组件

- ~~StreamBuffer~~ — FFmpeg 内置 HTTP 缓冲替代
- ~~PlayContext 结构体~~ — PlayerDialog 直接 emit 信号给 CKernel
- ~~AVIO 回调函数 (stream_read_callback/stream_seek_callback)~~ — FFmpeg HTTP 协议替代
- ~~CONTINUE_DOWNLOAD_RQ 用于 Seek~~ — HTTP Range 请求替代

## 关键约束

- 依赖：FFmpeg 4.2.2 + SDL2 2.0.10（RadioPlayerDemo 已提供，编译时需确认 `--enable-network`）
- 文件编码：GB2312（URL 中的中文需 URL encode）
- 服务端需安装 nginx（`sudo apt install nginx`）
- mp4 文件需 moov atom 在文件头（上传后用 `ffmpeg -i input.mp4 -c copy -movflags +faststart output.mp4` 处理）
- 单文件上限：约 2GB（32 位 int 限制）
