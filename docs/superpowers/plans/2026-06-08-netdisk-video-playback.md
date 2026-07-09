# 网盘客户端在线视频播放 — 实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 网盘客户端双击视频文件直接在线流式播放，不落盘，纯内存。

**Architecture:** FFmpeg 自定义 AVIO 回调从 StreamBuffer 环形缓冲区读取数据，CKernel 复用现有 DOWNLOAD_FILE 协议将网络数据写入 StreamBuffer。服务端无改动。

**Tech Stack:** Qt5 C++、FFmpeg 4.2.2 (avformat/avcodec/swscale/swresample)、SDL2 2.0.10

---

## 文件结构

| 文件 | 职责 |
|------|------|
| `streambuffer.h/.cpp` **新增** | 8MB 环形缓冲区 + QMutex/QWaitCondition + 流控 |
| `packetqueue.h/.cpp` **复制** | 从 RadioPlayerDemo 复制，FFmpeg AVPacket 队列（不解码层） |
| `playcontext.h` **新增** | PlayContext 结构体：持有 StreamBuffer*/PlayerDialog*/VideoPlayer* |
| `videoplayer.h/.cpp` **改造** | 拷贝自 RadioPlayerDemo，数据源改为 AVIO + StreamBuffer |
| `playerdialog.h/.cpp/.ui` **改造** | 拷贝自 RadioPlayerDemo，删除"打开文件"，增加关闭清理 |
| `ckernel.h` **修改** | 新增 slot_playVideo、PlayContext map、pending set |
| `ckernel.cpp` **修改** | 播放流程 + 协议处理分支 |
| `maindialog.h` **修改** | 新增 SIG_playVideo 信号 |
| `maindialog.cpp` **修改** | 右键菜单"在线播放" + 双击视频判类型 |
| `NetDisk.pro` **修改** | 添加 FFmpeg/SDL2 依赖，新增 source/header |

---

### Task 1: 复制依赖库文件

**Files:**
- Create: (copy `RadioPlayerDemo/ffmpeg-4.2.2/` and `RadioPlayerDemo/SDL2-2.0.10/` are referenced from NetDisk_Client)

依赖库不需要复制，`.pro` 中使用相对路径 `../RadioPlayerDemo/` 引用。

- [ ] **Step 1: 确认库文件存在**

```bash
ls -d RadioPlayerDemo/ffmpeg-4.2.2/include RadioPlayerDemo/SDL2-2.0.10/include RadioPlayerDemo/SDL2-2.0.10/lib/x86/SDL2.lib
```

确认输出三个路径均存在。

- [ ] **Step 2: 确认 DLL 文件**

```bash
ls RadioPlayerDemo/SDL2-2.0.10/lib/x86/SDL2.dll RadioPlayerDemo/ffmpeg-4.2.2/bin/*.dll
```

期望输出：SDL2.dll 和 avcodec-58.dll、avformat-58.dll、avutil-56.dll、swresample-3.dll、swscale-5.dll、avdevice-58.dll、avfilter-7.dll、postproc-55.dll。

---

### Task 2: 新增 StreamBuffer 类

**Files:**
- Create: `NetDisk_Client/streambuffer.h`
- Create: `NetDisk_Client/streambuffer.cpp`

- [ ] **Step 1: 写 streambuffer.h**

```cpp
#ifndef STREAMBUFFER_H
#define STREAMBUFFER_H

#include <QMutex>
#include <QWaitCondition>
#include <cstdint>

class StreamBuffer
{
public:
    StreamBuffer(int totalSize);
    ~StreamBuffer();

    // 写入（生产者，CKernel 网络线程调用，阻塞直到有空闲空间）
    int write(const uint8_t* data, int len);

    // 读取（消费者，FFmpeg AVIO 回调调用，阻塞直到有数据或 EOF）
    int read(uint8_t* buf, int size);

    // Seek（FFmpeg 拖进度条调用，返回新位置，失败返回 -1）
    int64_t seek(int64_t offset, int whence);

    void setEOF();
    bool isEOF() const;
    int totalSize() const;
    int totalRead() const;

    // 流控水位
    int needMoreData() const;  // 返回 true 当 dataSize < 低水位（2MB）

private:
    uint8_t* m_buffer;
    int m_bufSize;
    int m_readPos;
    int m_writePos;
    int m_dataSize;

    QMutex m_mutex;
    QWaitCondition m_condReadable;
    QWaitCondition m_condWritable;

    bool m_eof;
    int m_totalSize;
    int m_totalRead;

    static const int kLowWater  = 2 * 1024 * 1024;   // 2MB 低水位
    static const int kHighWater = 6 * 1024 * 1024;   // 6MB 高水位
    static const int kBufferSize = 8 * 1024 * 1024;  // 8MB 缓冲区
};

#endif // STREAMBUFFER_H
```

- [ ] **Step 2: 写 streambuffer.cpp**

```cpp
#include "streambuffer.h"
#include <cstring>
#include <algorithm>

StreamBuffer::StreamBuffer(int totalSize)
    : m_bufSize(kBufferSize)
    , m_readPos(0)
    , m_writePos(0)
    , m_dataSize(0)
    , m_eof(false)
    , m_totalSize(totalSize)
    , m_totalRead(0)
{
    m_buffer = new uint8_t[m_bufSize];
}

StreamBuffer::~StreamBuffer()
{
    delete[] m_buffer;
}

int StreamBuffer::write(const uint8_t* data, int len)
{
    if (len <= 0) return 0;
    QMutexLocker locker(&m_mutex);
    if (m_eof) return -1;

    int totalWritten = 0;
    while (totalWritten < len)
    {
        // 缓冲区满则阻塞等待消费
        while (m_dataSize >= m_bufSize && !m_eof)
            m_condWritable.wait(&m_mutex);

        int space = m_bufSize - m_dataSize;
        if (space <= 0) continue;

        int toWrite = std::min(len - totalWritten, space);
        int writeEnd = m_bufSize - m_writePos;
        int firstPart = std::min(toWrite, writeEnd);

        memcpy(m_buffer + m_writePos, data + totalWritten, firstPart);
        if (toWrite > firstPart)
            memcpy(m_buffer, data + totalWritten + firstPart, toWrite - firstPart);

        m_writePos = (m_writePos + toWrite) % m_bufSize;
        m_dataSize += toWrite;
        totalWritten += toWrite;

        m_condReadable.wakeAll();
    }
    return totalWritten;
}

int StreamBuffer::read(uint8_t* buf, int size)
{
    QMutexLocker locker(&m_mutex);

    // 等待有数据或 EOF
    while (m_dataSize == 0 && !m_eof)
        m_condReadable.wait(&m_mutex);

    if (m_dataSize == 0 && m_eof)
        return 0; // 流结束

    int toRead = std::min(size, m_dataSize);
    int readEnd = m_bufSize - m_readPos;
    int firstPart = std::min(toRead, readEnd);

    memcpy(buf, m_buffer + m_readPos, firstPart);
    if (toRead > firstPart)
        memcpy(buf + firstPart, m_buffer, toRead - firstPart);

    m_readPos = (m_readPos + toRead) % m_bufSize;
    m_dataSize -= toRead;
    m_totalRead += toRead;

    m_condWritable.wakeAll();
    return toRead;
}

int64_t StreamBuffer::seek(int64_t offset, int whence)
{
    QMutexLocker locker(&m_mutex);

    int64_t targetPos;
    switch (whence)
    {
    case SEEK_SET:
        targetPos = offset;
        break;
    case SEEK_CUR:
        targetPos = m_totalRead + offset;
        break;
    case SEEK_END:
        targetPos = m_totalSize + offset;
        break;
    default:
        return -1;
    }

    if (targetPos < 0 || targetPos > m_totalSize)
        return -1;

    // 检查目标是否在缓冲区未读范围内
    int bufStart = m_totalRead - m_dataSize;
    if (targetPos >= bufStart && targetPos <= m_totalRead)
    {
        // 在缓冲区内，直接移动 readPos
        int delta = (int)(targetPos - m_totalRead);
        m_readPos = (m_readPos + delta) % m_bufSize;
        if (m_readPos < 0) m_readPos += m_bufSize;
        m_dataSize -= delta;
        m_totalRead = (int)targetPos;
        m_eof = false;
        m_condWritable.wakeAll();
        return targetPos;
    }

    // 不在缓冲区，清空并指示需要从网络重新 seek
    m_readPos = 0;
    m_writePos = 0;
    m_dataSize = 0;
    m_totalRead = (int)targetPos;
    m_eof = false;
    m_condWritable.wakeAll();
    return targetPos;
}

void StreamBuffer::setEOF()
{
    QMutexLocker locker(&m_mutex);
    m_eof = true;
    m_condReadable.wakeAll();
}

bool StreamBuffer::isEOF() const
{
    return m_eof;
}

int StreamBuffer::totalSize() const
{
    return m_totalSize;
}

int StreamBuffer::totalRead() const
{
    return m_totalRead;
}

int StreamBuffer::needMoreData() const
{
    QMutexLocker locker((QMutex*)&m_mutex);
    return m_dataSize < kLowWater ? 1 : 0;
}
```

- [ ] **Step 3: 提交**

```bash
git add NetDisk_Client/streambuffer.h NetDisk_Client/streambuffer.cpp
git commit -m "feat: add StreamBuffer class for online video playback"
```

---

### Task 3: 复制 PacketQueue 文件

**Files:**
- Create: `NetDisk_Client/packetqueue.h` (复制自 RadioPlayerDemo)
- Create: `NetDisk_Client/packetqueue.cpp` (复制自 RadioPlayerDemo)

- [ ] **Step 1: 复制头文件**

```bash
cp RadioPlayerDemo/PacketQueue.h NetDisk_Client/packetqueue.h
cp RadioPlayerDemo/PacketQueue.cpp NetDisk_Client/packetqueue.cpp
```

- [ ] **Step 2: 修改 packetqueue.h 的 include guard**

Read `NetDisk_Client/packetqueue.h`，将文件头的 `#ifndef PACKETQUEUE_H` / `#define PACKETQUEUE_H` 替换为：

```cpp
#ifndef PACKETQUEUE_H
#define PACKETQUEUE_H
```

（保持一致即可，无需改动。）

- [ ] **Step 3: 提交**

```bash
git add NetDisk_Client/packetqueue.h NetDisk_Client/packetqueue.cpp
git commit -m "feat: copy PacketQueue from RadioPlayerDemo"
```

---

### Task 4: 新增 PlayContext 头文件

**Files:**
- Create: `NetDisk_Client/playcontext.h`

- [ ] **Step 1: 写 playcontext.h**

```cpp
#ifndef PLAYCONTEXT_H
#define PLAYCONTEXT_H

class StreamBuffer;
class PlayerDialog;
class VideoPlayer;

struct PlayContext
{
    int fileid;
    int timestamp;
    StreamBuffer* streamBuffer;
    PlayerDialog* playerDialog;
    VideoPlayer* videoPlayer;

    PlayContext()
        : fileid(0), timestamp(0)
        , streamBuffer(nullptr)
        , playerDialog(nullptr)
        , videoPlayer(nullptr)
    {}
};

#endif // PLAYCONTEXT_H
```

- [ ] **Step 2: 提交**

```bash
git add NetDisk_Client/playcontext.h
git commit -m "feat: add PlayContext struct header"
```

---

### Task 5: 改造 VideoPlayer（流式版本）

**Files:**
- Create: `NetDisk_Client/videoplayer.h` (基于 RadioPlayerDemo/videoplayer.h 改造)
- Create: `NetDisk_Client/videoplayer.cpp` (基于 RadioPlayerDemo/videoplayer.cpp 改造)

- [ ] **Step 1: 写 videoplayer.h**

```cpp
#ifndef VIDEOPLAYER_H
#define VIDEOPLAYER_H

#include <QThread>
#include <QImage>
#include "packetqueue.h"

#define AVCODEC_MAX_AUDIO_FRAME_SIZE 192000
#define SDL_AUDIO_BUFFER_SIZE 1024

enum PlayerState
{
    Playing = 0,
    Pause,
    Stop
};

extern "C"
{
#include "libavcodec/avcodec.h"
#include "libavformat/avformat.h"
#include "libavutil/pixfmt.h"
#include "libswscale/swscale.h"
#include "libavdevice/avdevice.h"
#include "libswresample/swresample.h"
#include "libavutil/time.h"
#include "SDL.h"
}

class VideoPlayer;
class StreamBuffer;

typedef struct VideoState {
    AVFormatContext *pFormatCtx;
    AVIOContext *avio_ctx;
    uint8_t *avio_buf;

    // 音频
    AVStream *audio_st;
    PacketQueue *audioq;
    AVCodecContext *pAudioCodecCtx;
    int audioStream;
    double audio_clock;
    SDL_AudioDeviceID audioID;
    AVFrame out_frame;
    uint8_t audio_buf[(AVCODEC_MAX_AUDIO_FRAME_SIZE * 3) / 2];
    unsigned int audio_buf_size = 0;
    unsigned int audio_buf_index = 0;
    AVFrame *audioFrame;

    // 视频
    AVStream *video_st;
    PacketQueue *videoq;
    AVCodecContext *pCodecCtx;
    int videoStream;
    double video_clock;
    SDL_Thread *video_tid;

    // 播放控制
    bool isPause;
    bool quit;
    bool readFinished;
    bool readThreadFinished;
    bool videoThreadFinished;

    // Seek
    int seek_req;
    int64_t seek_pos;
    int seek_flag_audio;
    int seek_flag_video;
    double seek_time;
    int64_t start_time;

    VideoState()
    {
        audio_clock = video_clock = start_time = 0;
        pFormatCtx = nullptr;
        avio_ctx = nullptr;
        avio_buf = nullptr;
    }
    VideoPlayer* m_player;
} VideoState;

class VideoPlayer : public QThread
{
    Q_OBJECT
signals:
    void SIG_setImage(QImage img);
    void SIG_seekRequest(int64_t pos);  // seek 请求（通知 CKernel）

public:
    VideoPlayer();
    void run() override;

    void setStreamBuffer(StreamBuffer* sb);
    void play();
    void pause();
    void stop(bool isWait);
    PlayerState playerState() const;

public slots:
    void SendGetOneImage(QImage &img);

private:
    PlayerState m_playerState;
    StreamBuffer* m_streamBuffer;
};

#endif // VIDEOPLAYER_H
```

- [ ] **Step 2: 写 videoplayer.cpp（关键改造点）**

```cpp
#include "videoplayer.h"
#include "streambuffer.h"
#include <QCoreApplication>
#include <QDebug>

// 前向声明回调函数（与原始 RadioPlayerDemo 相同）
static void audio_callback(void *userdata, Uint8 *stream, int len);
static int audio_decode_frame(VideoState *is, uint8_t *audio_buf, int buf_size);
static int find_stream_index(AVFormatContext *pformat_ctx, int *video_stream, int *audio_stream);
static Uint32 timer_callback(Uint32 interval, void *param);
static double synchronize_video(VideoState *is, AVFrame *src_frame, double pts);
static int video_thread(void *arg);

// ====== AVIO 回调函数 ======
static int stream_read_callback(void *opaque, uint8_t *buf, int size)
{
    StreamBuffer *sb = (StreamBuffer *)opaque;
    return sb->read(buf, size);
}

static int64_t stream_seek_callback(void *opaque, int64_t offset, int whence)
{
    StreamBuffer *sb = (StreamBuffer *)opaque;
    return sb->seek(offset, whence);
}
// ===========================

VideoPlayer::VideoPlayer()
    : m_playerState(PlayerState::Stop)
    , m_streamBuffer(nullptr)
{
}

void VideoPlayer::SendGetOneImage(QImage& img)
{
    emit SIG_setImage(img);
}

void VideoPlayer::setStreamBuffer(StreamBuffer* sb)
{
    if (m_playerState != PlayerState::Stop) return;
    m_streamBuffer = sb;
    m_playerState = PlayerState::Playing;
    this->start();
}

// 其余所有函数：audio_callback, audio_decode_frame, find_stream_index,
// synchronize_video, video_thread, timer_callback 完全与 RadioPlayerDemo/videoplayer.cpp 相同

// run() 差别：将 avformat_open_input(pFormatCtx, file_path, NULL, NULL) 替换为 AVIO 方式
void VideoPlayer::run()
{
    int audioStream = -1;
    AVCodecContext *pAudioCodecCtx = NULL;
    AVCodec *pAudioCodec = NULL;
    SDL_AudioSpec wanted_spec;
    SDL_AudioSpec spec;
    AVCodecContext *pCodecCtx;
    AVCodec *pCodec;
    AVPacket *packet;

    av_register_all();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER))
    {
        printf("Couldn't init SDL:%s\n", SDL_GetError());
        return;
    }
    memset(&m_videoState, 0, sizeof(VideoState));

    // ==== AVIO 替代 avformat_open_input ====
    AVFormatContext *pFormatCtx = avformat_alloc_context();
    static const int kAvioBufSize = 32768;
    m_videoState.avio_buf = (uint8_t*)av_malloc(kAvioBufSize);
    m_videoState.avio_ctx = avio_alloc_context(
        m_videoState.avio_buf, kAvioBufSize,
        0,                      // write_flag = 0 (只读)
        m_streamBuffer,         // opaque
        stream_read_callback,   // read
        NULL,                   // write (不需要)
        stream_seek_callback    // seek
    );
    pFormatCtx->pb = m_videoState.avio_ctx;

    // FFmpeg 探测格式（会多次调用 read 回调读取头部数据）
    if (avformat_open_input(&pFormatCtx, NULL, NULL, NULL) != 0)
    {
        qDebug() << "can't open stream";
        return;
    }
    // ==== 以上为改动部分 ====

    if (avformat_find_stream_info(pFormatCtx, NULL) < 0)
    {
        qDebug() << "Couldn't find stream information.";
        return;
    }

    int videoStream = -1;
    if (find_stream_index(pFormatCtx, &videoStream, &audioStream) == -1)
    {
        printf("Couldn't find stream index\n");
        return;
    }
    m_videoState.pFormatCtx = pFormatCtx;
    m_videoState.videoStream = videoStream;
    m_videoState.audioStream = audioStream;
    m_videoState.m_player = this;

    // 以下与 RadioPlayerDemo/videoplayer.cpp 的 run() 中 video/audio 初始化完全相同
    // ... (完整复制 RadioPlayerDemo 的 run() 中 188-371 行)

    // 注意：末尾回收需额外释放 avio_ctx
    // av_freep(&m_videoState.avio_buf);
    // avio_context_free(&m_videoState.avio_ctx);
}
```

**注意：** 完整实现时，`run()` 方法中除了 `avformat_open_input` 替换外，其余代码与 RadioPlayerDemo/videoplayer.cpp 的 `run()` 第 130-374 行完全相同。结尾处新增 AVIO 资源释放。

- [ ] **Step 3: 提交**

```bash
git add NetDisk_Client/videoplayer.h NetDisk_Client/videoplayer.cpp
git commit -m "feat: add streaming VideoPlayer with AVIO callbacks"
```

---

### Task 6: 改造 PlayerDialog

**Files:**
- Modify: `NetDisk_Client/playerdialog.h`
- Modify: `NetDisk_Client/playerdialog.cpp`
- Create: `NetDisk_Client/playerdialog.ui` (基于 RadioPlayerDemo 版改造)

- [ ] **Step 1: 复制 UI 文件**

```bash
cp RadioPlayerDemo/playerdialog.ui NetDisk_Client/playerdialog.ui
```

- [ ] **Step 2: 写 playerdialog.h**

基于 RadioPlayerDemo 版，删除"打开文件"按钮相关：

```cpp
#ifndef PLAYERDIALOG_H
#define PLAYERDIALOG_H

#include <QDialog>
#include "videoplayer.h"
#include <QTimer>

QT_BEGIN_NAMESPACE
namespace Ui { class PlayerDialog; }
QT_END_NAMESPACE

class PlayerDialog : public QDialog
{
    Q_OBJECT

public:
    PlayerDialog(QWidget *parent = nullptr);
    ~PlayerDialog();

    void slot_PlayerStateChanged(int state);
    VideoPlayer* getVideoPlayer() const { return m_player; }

signals:
    void SIG_closePlay();  // 关闭播放器信号，通知 CKernel 清理

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void slot_setImage(QImage img);
    void on_pb_resume_clicked();
    void on_pb_pause_clicked();
    void on_pb_stop_clicked();

private:
    Ui::PlayerDialog *ui;
    int isStop;
    VideoPlayer* m_player;
    QTimer m_timer;
};

#endif // PLAYERDIALOG_H
```

- [ ] **Step 3: 写 playerdialog.cpp**

基于 RadioPlayerDemo 版，删除 `on_pb_start_clicked()` 的浏览文件逻辑：

```cpp
#include "playerdialog.h"
#include "ui_playerdialog.h"
#include <QPixmap>
#include <QCloseEvent>

PlayerDialog::PlayerDialog(QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::PlayerDialog)
{
    ui->setupUi(this);

    m_player = new VideoPlayer;
    connect(m_player, SIGNAL(SIG_setImage(QImage)),
            this, SLOT(slot_setImage(QImage)));

    slot_PlayerStateChanged(PlayerState::Stop);

    // 隐藏"开始"按钮（在线播放不需要浏览文件）
    ui->pb_start->hide();
}

PlayerDialog::~PlayerDialog()
{
    // 不 delete m_player — 由 CKernel 管理生命周期
    delete ui;
}

void PlayerDialog::closeEvent(QCloseEvent *event)
{
    m_player->stop(true);
    emit SIG_closePlay();
    event->accept();
}

void PlayerDialog::slot_setImage(QImage img)
{
    QPixmap pixmap = QPixmap::fromImage(img.scaled(
        ui->lb_show->size(), Qt::KeepAspectRatio));
    ui->lb_show->setPixmap(pixmap);
}

void PlayerDialog::on_pb_resume_clicked()
{
    if (m_player->playerState() != PlayerState::Pause) return;
    m_player->play();
    ui->pb_resume->hide();
    ui->pb_pause->show();
}

void PlayerDialog::on_pb_pause_clicked()
{
    if (m_player->playerState() != PlayerState::Playing) return;
    m_player->pause();
    ui->pb_resume->show();
    ui->pb_pause->hide();
}

void PlayerDialog::on_pb_stop_clicked()
{
    m_player->stop(true);
    slot_PlayerStateChanged(PlayerState::Stop);
    close();
}

void PlayerDialog::slot_PlayerStateChanged(int state)
{
    switch (state)
    {
    case PlayerState::Stop:
        m_timer.stop();
        ui->slider_videoProcess->setValue(0);
        ui->lb_totalTime->setText("00:00:00");
        ui->lb_curTime->setText("00:00:00");
        ui->pb_pause->hide();
        ui->pb_resume->show();
        this->update();
        isStop = true;
        break;
    case PlayerState::Playing:
        ui->pb_resume->hide();
        ui->pb_pause->show();
        m_timer.start();
        this->update();
        isStop = false;
        break;
    }
}
```

- [ ] **Step 4: 提交**

```bash
git add NetDisk_Client/playerdialog.h NetDisk_Client/playerdialog.cpp NetDisk_Client/playerdialog.ui
git commit -m "feat: add streaming PlayerDialog with close cleanup"
```

---

### Task 7: 更新 NetDisk.pro

**Files:**
- Modify: `NetDisk_Client/NetDisk.pro`

- [ ] **Step 1: 修改 NetDisk.pro**

在文件末尾 `RESOURCES` 行之前追加以下内容：

```qmake
INCLUDEPATH += $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/include \
               $$PWD/../RadioPlayerDemo/SDL2-2.0.10/include

LIBS += $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avcodec.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avdevice.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avfilter.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avformat.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/avutil.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/postproc.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/swresample.lib \
        $$PWD/../RadioPlayerDemo/ffmpeg-4.2.2/lib/swscale.lib \
        $$PWD/../RadioPlayerDemo/SDL2-2.0.10/lib/x86/SDL2.lib

SOURCES += \
    packetqueue.cpp \
    streambuffer.cpp \
    playerdialog.cpp \
    videoplayer.cpp

HEADERS += \
    packetqueue.h \
    playcontext.h \
    streambuffer.h \
    playerdialog.h \
    videoplayer.h

FORMS += \
    playerdialog.ui
```

- [ ] **Step 2: 提交**

```bash
git add NetDisk_Client/NetDisk.pro
git commit -m "feat: add FFmpeg/SDL2 deps and new source files to NetDisk.pro"
```

---

### Task 8: 更新 CKernel 头文件

**Files:**
- Modify: `NetDisk_Client/ckernel.h`

- [ ] **Step 1: 在 ckernel.h 添加新槽函数和成员**

在 `slot_playVideo` 需要出现在 `private slots` 区域，在 `slot_changeName` 之后新增：

```cpp
    //播放网盘视频（在线流式）
    void slot_playVideo(int fileid, QString dir);
```

修改 `private` 成员区，在 `m_netPackMAP[_DEF_PACK_COUNT];` 之后新增：

```cpp
    #include "playcontext.h"
    #include "streambuffer.h"
    #include <QSet>
    QMap<int, PlayContext*> m_mapPlayContext;
    QSet<int> m_pendingPlayTimestamps; //等待 FILE_HEADER_RQ 的时间戳

    void cleanupPlayContext(int timestamp);
```

- [ ] **Step 2: 提交**

```bash
git add NetDisk_Client/ckernel.h
git commit -m "feat: add playVideo slot and PlayContext members to CKernel"
```

---

### Task 9: 更新 CKernel 实现 — 播放流程、数据分发、清理

**Files:**
- Modify: `NetDisk_Client/ckernel.cpp`

- [ ] **Step 1: 添加头文件引用**

在 ckernel.cpp 头部 existing includes 之后添加：

```cpp
#include "playdialog.h"
#include "videoplayer.h"
#include "streambuffer.h"
#include "playcontext.h"
```

- [ ] **Step 2: 在 CKernel 构造函数中添加信号槽连接**

在 constructor 中现有的 `connect` 块末尾（`slot_setDownloadPause` 之后）添加：

```cpp
    connect(m_mainDialog, SIGNAL(SIG_playVideo(int,QString)),
            this, SLOT(slot_playVideo(int,QString)));
```

- [ ] **Step 3: 新增 slot_playVideo 实现**

在 ckernel.cpp 末尾（`slot_getDownloadTask` 之后）添加：

```cpp
void CKernel::slot_playVideo(int fileid, QString dir)
{
    int timestamp = QDateTime::currentDateTime().toString("hhmmsszzz").toInt();
    while (m_mapTimestampToFileInfo.count(timestamp) > 0
           || m_pendingPlayTimestamps.count(timestamp) > 0)
    {
        timestamp++;
    }
    m_pendingPlayTimestamps.insert(timestamp);

    STRU_DOWNLOAD_FILE_RQ rq;
    std::string strDir = dir.toStdString();
    strcpy(rq.dir, strDir.c_str());
    rq.fileid = fileid;
    rq.timestamp = timestamp;
    rq.userid = m_id;

    SendData((char*)&rq, sizeof(rq));
}
```

- [ ] **Step 4: 修改 slot_dealFileHeaderRq — 新增播放路径**

在现有的 `slot_dealFileHeaderRq` 函数体开头，`STRU_FILE_HEADER_RQ* rq = ...` 之后、`FileInfo info;` 之前，插入播放判断：

```cpp
    // 播放路径：检查是否是播放请求
    if (m_pendingPlayTimestamps.count(rq->timestamp) > 0)
    {
        m_pendingPlayTimestamps.erase(rq->timestamp);

        PlayContext* ctx = new PlayContext;
        ctx->fileid = rq->fileid;
        ctx->timestamp = rq->timestamp;

        ctx->streamBuffer = new StreamBuffer(rq->size);

        ctx->playerDialog = new PlayerDialog;
        ctx->videoPlayer = ctx->playerDialog->getVideoPlayer();
        ctx->videoPlayer->setStreamBuffer(ctx->streamBuffer);

        // 播放器关闭时清理
        connect(ctx->playerDialog, &PlayerDialog::SIG_closePlay, this, [this, timestamp]() {
            cleanupPlayContext(timestamp);
        });

        // 播放器 seek 时发送续传请求
        connect(ctx->videoPlayer, &VideoPlayer::SIG_seekRequest, this, [this, timestamp](int64_t pos) {
            if (m_mapPlayContext.count(timestamp) == 0) return;
            PlayContext* pctx = m_mapPlayContext[timestamp];
            STRU_CONTINUE_DOWNLOAD_RQ rq;
            rq.fileid = pctx->fileid;
            rq.timestamp = timestamp;
            rq.pos = (int)pos;
            rq.userid = m_id;
            memset(rq.dir, 0, sizeof(rq.dir));
            SendData((char*)&rq, sizeof(rq));
        });

        m_mapPlayContext[timestamp] = ctx;

        // 显示播放窗口
        ctx->playerDialog->show();

        // 发送 FILE_HEADER_RS 触发服务端开始发送数据
        STRU_FILE_HEADER_RS rs;
        rs.fileid = rq->fileid;
        rs.result = 1;
        rs.timestamp = rq->timestamp;
        rs.userid = m_id;
        SendData((char*)&rs, sizeof(rs));

        return; // 不走下载路径
    }
```

（保持原有的 `FileInfo info;` 及后续下载逻辑不变。）

- [ ] **Step 5: 修改 slot_dealFileContentRq — 新增播放路径**

在 `slot_dealFileContentRq` 函数体开头，`STRU_FILE_CONTENT_RQ * rq = ...` 之后、`if( m_mapTimestampToFileInfo.count(...)` 之前，插入：

```cpp
    // 播放路径
    if (m_mapPlayContext.count(rq->timestamp) > 0)
    {
        PlayContext* ctx = m_mapPlayContext[rq->timestamp];
        ctx->streamBuffer->write((const uint8_t*)rq->content, rq->len);

        STRU_FILE_CONTENT_RS rs;
        rs.fileid = rq->fileid;
        rs.len = rq->len;
        rs.timestamp = rq->timestamp;
        rs.userid = m_id;

        // 服务端发完最后一包，设置 EOF
        if (rq->len < _DEF_BUFFER)
        {
            rs.result = 1;
            ctx->streamBuffer->setEOF();
        }
        else
        {
            rs.result = 1;
        }

        SendData((char*)&rs, sizeof(rs));
        return; // 不走下载路径
    }
```

- [ ] **Step 6: 新增 cleanupPlayContext**

在 ckernel.cpp 末尾添加：

```cpp
void CKernel::cleanupPlayContext(int timestamp)
{
    if (m_mapPlayContext.count(timestamp) == 0) return;

    PlayContext* ctx = m_mapPlayContext[timestamp];
    ctx->videoPlayer->stop(true);
    ctx->videoPlayer->wait(3000); // 等待线程结束

    // 通知服务端停止发送
    // （服务端会在超时后自动清理，无需额外协议）

    delete ctx->videoPlayer;
    delete ctx->streamBuffer;
    delete ctx->playerDialog;
    delete ctx;
    m_mapPlayContext.erase(timestamp);
}
```

- [ ] **Step 7: 提交**

```bash
git add NetDisk_Client/ckernel.cpp
git commit -m "feat: add streaming playback data distribution to CKernel"
```

---

### Task 10: 更新 MainDialog — 右键菜单 + 双击视频

**Files:**
- Modify: `NetDisk_Client/maindialog.h`
- Modify: `NetDisk_Client/maindialog.cpp`

- [ ] **Step 1: 在 maindialog.h 新增信号**

在现有 `SIG_setDownloadPause` 信号之后添加：

```cpp
    //播放视频(在线流式)
    void SIG_playVideo( int fileid , QString dir);
```

- [ ] **Step 2: 在 maindialog.cpp 构造函数中新增右键菜单项**

在 `m_menuFileInfo.addAction(action_getShare);` 之后，`connect(action_downloadFile, ...)` 之前添加：

```cpp
    QAction *action_playVideo = new QAction("在线播放");
    m_menuFileInfo.addAction(action_playVideo);
    connect(action_playVideo, SIGNAL(triggered(bool)),
            this, SLOT(slot_playVideo(bool)));
```

- [ ] **Step 3: 在 maindialog.h 添加槽函数声明**

在 `public slots:` 区域 `slot_getShare(bool flag);` 之后添加：

```cpp
    void slot_playVideo(bool flag);
```

- [ ] **Step 4: 在 maindialog.cpp 实现 slot_playVideo**

在现有 `slot_getShare` 实现之后添加：

```cpp
void MainDialog::slot_playVideo(bool flag)
{
    QVector<int> array;
    int count = ui->table_file->rowCount();
    for (int i = 0; i < count; ++i)
    {
        MyTableWidgetItem *item0 = (MyTableWidgetItem *)ui->table_file->item(i, 0);
        if (item0->checkState() == Qt::Checked)
        {
            array.push_back(item0->m_info.fileid);
        }
    }
    if (array.isEmpty()) return;
    // 只播放第一个选中的视频
    Q_EMIT SIG_playVideo(array.first(), ui->lb_path->text());
}
```

- [ ] **Step 5: 修改 on_table_file_cellDoubleClicked — 视频文件双击播放**

找到 `on_table_file_cellDoubleClicked` 函数，在 `if( item0->m_info.type != "file" )` 判断之前插入视频播放逻辑：

```cpp
    // 如果是视频文件，在线播放
    if (item0->m_info.type == "file")
    {
        QString name = item0->m_info.name.toLower();
        QStringList videoExts = {".mp4", ".avi", ".mkv", ".webm", ".mov", ".flv", ".wmv", ".rmvb", ".ts", ".m4v"};
        bool isVideo = false;
        for (const QString &ext : videoExts)
        {
            if (name.endsWith(ext)) { isVideo = true; break; }
        }
        if (isVideo)
        {
            QString dir = ui->lb_path->text();
            Q_EMIT SIG_playVideo(item0->m_info.fileid, dir);
            return;
        }
    }
```

（保持原有文件夹跳转逻辑不变。）

- [ ] **Step 6: 提交**

```bash
git add NetDisk_Client/maindialog.h NetDisk_Client/maindialog.cpp
git commit -m "feat: add online play right-click menu and double-click trigger"
```

---

### Task 11: 构建验证

- [ ] **Step 1: 在 Qt Creator 中打开项目**

```bash
# 确保 NetDisk.pro 文件能被 qmake 正确解析
# Windows 下在 Qt Creator 中打开 NetDisk_Client/NetDisk.pro
```

- [ ] **Step 2: 编译**

在 Qt Creator 中执行 Build（或命令行运行 qmake + make）：

```bash
cd NetDisk_Client
qmake NetDisk.pro
make
```

预期：编译通过，无错误。

- [ ] **Step 3: 确保运行时 DLL 存在**

SDl2.dll 和 FFmpeg DLL 需要在 exe 目录或 PATH 中。编译后从 RadioPlayerDemo 复制 DLL：

```bash
cp RadioPlayerDemo/SDL2-2.0.10/lib/x86/SDL2.dll <build_dir>/
cp RadioPlayerDemo/ffmpeg-4.2.2/bin/*.dll <build_dir>/
```

- [ ] **Step 4: 运行测试**

启动客户端 → 登录 → 双击网盘目录下的视频文件（如 mp4）→ 确认播放器弹窗并开始播放。

- [ ] **Step 5: 提交最终状态**

```bash
git status
git add -A
git status
```

确认无遗漏文件后完成。

---

## 构建注意事项

1. **编译器匹配**：RadioPlayerDemo 提供的是 MinGW 32-bit 的 FFmpeg/SDL2 库（`.lib` + `.dll`），需用对应的 MinGW 32-bit Qt 套件构建
2. **运行时 DLL**：SDL2.dll、avcodec-58.dll、avformat-58.dll、avutil-56.dll、swresample-3.dll、swscale-5.dll 必须与 exe 同目录
3. **FFmpeg 版本锁定**：使用 RadioPlayerDemo 提供的 4.2.2 版本，不可混用其他版本
