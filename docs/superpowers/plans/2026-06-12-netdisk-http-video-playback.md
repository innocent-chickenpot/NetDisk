# NetDisk HTTP 在线音视频播放 — 实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 网盘客户端 HTTP 在线流式播放音视频，替换现有 AVIO+StreamBuffer 方案为 FFmpeg 内置 HTTP 协议。

**Architecture:** 客户端通过 HTTP URL 直接从 nginx 读取文件，FFmpeg `avformat_open_input(httpUrl)` 替代 AVIO 自定义回调。nginx 用 secure_link 模块鉴权，服务端 C++ 代码零改动。

**Tech Stack:** Qt5 C++, FFmpeg 4.2.2, SDL2 2.0.10, nginx (secure_link module)

---

## 文件结构

| 文件 | 职责 |
|------|------|
| `NetDisk_Client/videoplayer.h` **改写** | VideoPlayer，数据源从 AVIO → HTTP URL |
| `NetDisk_Client/videoplayer.cpp` **改写** | `avformat_open_input(httpUrl)` 替代 AVIO |
| `NetDisk_Client/playerdialog.h` **改写** | 新增进度条跟踪 + seek + 清理 |
| `NetDisk_Client/playerdialog.cpp` **改写** | 连接 m_timer、slider 信号；stop 按钮逻辑 |
| `NetDisk_Client/ckernel.h` **改写** | 简化播放成员，去 AVIO/StreamBuffer/PlayContext |
| `NetDisk_Client/ckernel.cpp` **改写** | `slot_playVideo` 生成 HTTP URL + 管理 PlayerDialog |
| `NetDisk_Client/maindialog.h` | 不变（已有 SIG_playVideo 和 slot_playVideo） |
| `NetDisk_Client/maindialog.cpp` | 不变（已有右键菜单和双击视频逻辑） |
| `NetDisk_Client/NetDisk.pro` **改写** | 去 streambuffer/playcontext 源文件 |
| `NetDisk_Client/streambuffer.h/.cpp` **删除** | 不需要 |
| `NetDisk_Client/playcontext.h` **删除** | 不需要 |
| `NetDisk_Client/packetqueue.h/.cpp` | 不变（从 RadioPlayerDemo 复制的，正确） |
| `NetDisk_Client/playerdialog.ui` | 不变（已有 slider、按钮、时间标签） |
| **RadioPlayerDemo 修复（独立验证后同步到 NetDisk_Client）** |

---

### Task 1: 修复 RadioPlayerDemo — VideoPlayer::stop() 真正停止

**Files:**
- Modify: `RadioPlayerDemo/videoplayer.cpp`

当前的 `stop()` 只改了 `m_playerState = Stop`，没有设置 `m_videoState.quit = true`，线程不会退出。

- [ ] **Step 1: 修改 stop() 函数**

Read `RadioPlayerDemo/videoplayer.cpp`，找到 `stop()` 函数（约第 408 行），替换为：

```cpp
void VideoPlayer::stop(bool isWait)
{
    m_videoState.isPause = false;  // 先解除暂停，否则解码循环里 isPause 阻塞导致 quit 无法退出
    m_videoState.quit = true;
    m_playerState = PlayerState::Stop;
    if (isWait) {
        this->wait(3000);
    }
}
```

- [ ] **Step 2: 提交**

```bash
cd d:/Study/NetDisk
git add RadioPlayerDemo/videoplayer.cpp
git commit -m "fix: VideoPlayer::stop() now sets quit flag to actually stop threads"
```

---

### Task 2: 修复 RadioPlayerDemo — 新增进度条跟踪

**Files:**
- Modify: `RadioPlayerDemo/videoplayer.h`
- Modify: `RadioPlayerDemo/videoplayer.cpp`
- Modify: `RadioPlayerDemo/playerdialog.h`
- Modify: `RadioPlayerDemo/playerdialog.cpp`

- [ ] **Step 1: videoplayer.h 新增接口**

在 `RadioPlayerDemo/videoplayer.h` 的 VideoPlayer 类 public 区域，`playerState()` 之后添加：

```cpp
    int64_t getCurrentPos();   // 当前播放位置（微秒）
    int64_t getDuration();     // 总时长（微秒）
```

- [ ] **Step 2: videoplayer.cpp 实现接口**

在 `RadioPlayerDemo/videoplayer.cpp` 末尾（`playerState()` 之后）添加：

```cpp
int64_t VideoPlayer::getCurrentPos()
{
    if (m_videoState.pFormatCtx == nullptr) return 0;
    if (m_videoState.videoStream == -1 && m_videoState.audioStream == -1) return 0;
    // 使用 audio_clock 作为当前播放位置（音频为主时钟）
    return (int64_t)m_videoState.audio_clock;
}

int64_t VideoPlayer::getDuration()
{
    if (m_videoState.pFormatCtx == nullptr) return 0;
    int64_t duration = m_videoState.pFormatCtx->duration;
    if (duration == AV_NOPTS_VALUE) return 0;
    // AVFormatContext::duration 单位是 AV_TIME_BASE (微秒倒数)
    // 返回微秒
    return duration;
}
```

- [ ] **Step 3: playerdialog.h 新增槽函数和成员**

在 `RadioPlayerDemo/playerdialog.h` 的 `private slots:` 区域末尾添加：

```cpp
    void slot_updateProgress();
    void slot_sliderPressed();
    void slot_sliderMoved(int value);
    void slot_sliderReleased();
```

在 `private:` 区域添加：

```cpp
    bool m_isSeeking;  // 是否正在拖动进度条，防止更新覆盖
```

- [ ] **Step 4: playerdialog.cpp 连接 timer 和 slider 信号**

在 `RadioPlayerDemo/playerdialog.cpp` 构造函数中 `slot_PlayerStateChanged(PlayerState::Stop)` 之前添加：

```cpp
    m_isSeeking = false;
    m_timer.setInterval(200);  // 200ms 刷新一次进度条
    connect(&m_timer, SIGNAL(timeout()), this, SLOT(slot_updateProgress()));

    // slider 信号：拖动时暂停更新，释放时 seek
    connect(ui->slider_videoProcess, SIGNAL(sliderPressed()), this, SLOT(slot_sliderPressed()));
    connect(ui->slider_videoProcess, SIGNAL(sliderMoved(int)), this, SLOT(slot_sliderMoved(int)));
    connect(ui->slider_videoProcess, SIGNAL(sliderReleased()), this, SLOT(slot_sliderReleased()));
```

- [ ] **Step 5: playerdialog.cpp 实现进度槽函数**

在 `RadioPlayerDemo/playerdialog.cpp` 末尾添加：

```cpp
// 格式化时间: 微秒 → "HH:MM:SS"
static QString formatTime(int64_t us)
{
    if (us < 0) us = 0;
    int totalSec = (int)(us / 1000000);
    int h = totalSec / 3600;
    int m = (totalSec % 3600) / 60;
    int s = totalSec % 60;
    return QString("%1:%2:%3")
        .arg(h, 2, 10, QChar('0'))
        .arg(m, 2, 10, QChar('0'))
        .arg(s, 2, 10, QChar('0'));
}

void PlayerDialog::slot_updateProgress()
{
    if (m_isSeeking) return;  // 拖动中，不更新
    if (m_player->playerState() != PlayerState::Playing) return;

    int64_t duration = m_player->getDuration();
    int64_t current = m_player->getCurrentPos();

    if (duration > 0) {
        ui->slider_videoProcess->setRange(0, (int)(duration / 1000));  // slider 用毫秒
        ui->slider_videoProcess->setValue((int)(current / 1000));
        ui->lb_totalTime->setText(formatTime(duration));
        ui->lb_curTime->setText(formatTime(current));
    }
}

void PlayerDialog::slot_sliderPressed()
{
    m_isSeeking = true;
}

void PlayerDialog::slot_sliderMoved(int value)
{
    // 拖动时实时更新时间标签
    ui->lb_curTime->setText(formatTime((int64_t)value * 1000));
}

void PlayerDialog::slot_sliderReleased()
{
    int64_t targetMs = ui->slider_videoProcess->value();
    int64_t targetUs = targetMs * 1000;

    // 调用 av_seek_frame 跳转
    if (m_player->m_videoState.pFormatCtx) {
        int streamIndex = m_player->m_videoState.videoStream;
        if (streamIndex < 0) streamIndex = m_player->m_videoState.audioStream;
        if (streamIndex >= 0) {
            int64_t seekTarget = av_rescale_q(targetUs, AV_TIME_BASE_Q,
                m_player->m_videoState.pFormatCtx->streams[streamIndex]->time_base);
            av_seek_frame(m_player->m_videoState.pFormatCtx, streamIndex,
                         seekTarget, AVSEEK_FLAG_BACKWARD);
            // 清空队列让旧数据被丢弃
            packet_queue_flush(m_player->m_videoState.videoq);
            if (m_player->m_videoState.audioq)
                packet_queue_flush(m_player->m_videoState.audioq);
        }
    }

    m_isSeeking = false;
}
```

- [ ] **Step 6: 实现 on_pb_stop_clicked()**

替换 `RadioPlayerDemo/playerdialog.cpp` 中空的 `on_pb_stop_clicked()` 为：

```cpp
void PlayerDialog::on_pb_stop_clicked()
{
    m_player->stop(true);
    slot_PlayerStateChanged(PlayerState::Stop);
}
```

- [ ] **Step 7: 编译测试 RadioPlayerDemo**

```bash
cd d:/Study/NetDisk/RadioPlayerDemo
qmake RadioPlayerDemo.pro
make
# 运行测试：开始→暂停→恢复→拖动进度条→停止→关闭窗口
```

- [ ] **Step 8: 提交**

```bash
cd d:/Study/NetDisk
git add RadioPlayerDemo/videoplayer.h RadioPlayerDemo/videoplayer.cpp RadioPlayerDemo/playerdialog.h RadioPlayerDemo/playerdialog.cpp
git commit -m "feat: add progress bar tracking, slider seek, and stop button to RadioPlayerDemo"
```

---

### Task 3: 重写 NetDisk_Client videoplayer.h — HTTP 方案

**Files:**
- Modify: `NetDisk_Client/videoplayer.h`

当前 `videoplayer.h` 包含 AVIO 上下文 (`AVIOContext`, `StreamBuffer*`) 和 `SIG_seekRequest` 信号，需要全部替换。

- [ ] **Step 1: 完全重写 videoplayer.h**

用以下内容完全替换 `NetDisk_Client/videoplayer.h`：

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

typedef struct VideoState {
    AVFormatContext *pFormatCtx;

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

    int64_t start_time;

    VideoState()
    {
        audio_clock = video_clock = start_time = 0;
        pFormatCtx = nullptr;
        audio_st = nullptr;
        audioq = nullptr;
        pAudioCodecCtx = nullptr;
        audioStream = -1;
        audioID = 0;
        audioFrame = nullptr;
        video_st = nullptr;
        videoq = nullptr;
        pCodecCtx = nullptr;
        videoStream = -1;
        video_tid = nullptr;
        isPause = false;
        quit = false;
        readFinished = false;
        readThreadFinished = false;
        videoThreadFinished = false;
    }
    VideoPlayer* m_player;
} VideoState;

class VideoPlayer : public QThread
{
    Q_OBJECT
signals:
    void SIG_setImage(QImage img);

public:
    VideoPlayer();

    void setUrl(const QString &url);
    void play();
    void pause();
    void stop(bool isWait);
    PlayerState playerState() const;

    int64_t getCurrentPos();
    int64_t getDuration();

    void run() override;
    VideoState m_videoState;

public slots:
    void SendGetOneImage(QImage &img);

private:
    PlayerState m_playerState;
    QString m_url;
};

#endif // VIDEOPLAYER_H
```

- [ ] **Step 2: 提交**

```bash
cd d:/Study/NetDisk
git add NetDisk_Client/videoplayer.h
git commit -m "feat: rewrite videoplayer.h for HTTP — remove AVIO/StreamBuffer, add getCurrentPos/getDuration"
```

---

### Task 4: 重写 NetDisk_Client videoplayer.cpp — HTTP 方案

**Files:**
- Modify: `NetDisk_Client/videoplayer.cpp`

核心变更：删除 AVIO 回调和 StreamBuffer，`avformat_open_input` 改为 HTTP URL。

- [ ] **Step 1: 完全重写 videoplayer.cpp**

用以下内容完全替换 `NetDisk_Client/videoplayer.cpp`：

```cpp
#include "videoplayer.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDateTime>

// 前向声明
static void audio_callback(void *userdata, Uint8 *stream, int len);
static int audio_decode_frame(VideoState *is, uint8_t *audio_buf, int buf_size);
static int find_stream_index(AVFormatContext *pformat_ctx, int *video_stream, int *audio_stream);
static Uint32 timer_callback(Uint32 interval, void *param);
static double synchronize_video(VideoState *is, AVFrame *src_frame, double pts);
static int video_thread(void *arg);

double synchronize_video(VideoState *is, AVFrame *src_frame, double pts) {
    double frame_delay;
    if (pts != 0) {
        is->video_clock = pts;
    } else {
        pts = is->video_clock;
    }
    frame_delay = av_q2d(is->video_st->codec->time_base);
    frame_delay += src_frame->repeat_pict * (frame_delay * 0.5);
    is->video_clock += frame_delay;
    return pts;
}

int video_thread(void *arg)
{
    VideoState *is = (VideoState *) arg;
    AVPacket pkt1, *packet = &pkt1;
    int ret, got_picture, numBytes;
    double video_pts = 0;
    double audio_pts = 0;
    AVFrame *pFrame, *pFrameRGB;
    uint8_t *out_buffer_rgb;
    struct SwsContext *img_convert_ctx;
    AVCodecContext *pCodecCtx = is->pCodecCtx;
    pFrame = av_frame_alloc();
    pFrameRGB = av_frame_alloc();
    img_convert_ctx = sws_getContext(pCodecCtx->width, pCodecCtx->height,
                                     pCodecCtx->pix_fmt, pCodecCtx->width, pCodecCtx->height,
                                     AV_PIX_FMT_RGB32, SWS_BICUBIC, NULL, NULL, NULL);
    numBytes = avpicture_get_size(AV_PIX_FMT_RGB32,
                                  pCodecCtx->width, pCodecCtx->height);
    out_buffer_rgb = (uint8_t *) av_malloc(numBytes * sizeof(uint8_t));
    avpicture_fill((AVPicture *) pFrameRGB, out_buffer_rgb, AV_PIX_FMT_RGB32,
                   pCodecCtx->width, pCodecCtx->height);
    while(1)
    {
        if(is->quit) break;
        if(is->isPause) {
           SDL_Delay(5);
           continue;
        }
        if (packet_queue_get(is->videoq, packet, 1) <= 0) break;
        if (is->audioStream != -1) {
            while(1)
            {
                audio_pts = is->audio_clock;
                if (video_pts <= audio_pts) break;
                SDL_Delay(5);
            }
        }
        ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
        if (ret < 0) {
            av_log(NULL, AV_LOG_ERROR, "Error decoding video frame\n");
            break;
        }
        video_pts = pFrame->pts = pFrame->best_effort_timestamp;
        video_pts *= 1000000 * av_q2d(is->video_st->time_base);
        video_pts = synchronize_video(is, pFrame, video_pts);
        if (got_picture) {
            sws_scale(img_convert_ctx,
                      (uint8_t const * const *) pFrame->data,
                      pFrame->linesize, 0, pCodecCtx->height, pFrameRGB->data,
                      pFrameRGB->linesize);
            QImage tmpImg((uchar *)out_buffer_rgb, pCodecCtx->width,
                          pCodecCtx->height, QImage::Format_RGB32);
            QImage image = tmpImg.copy();
            is->m_player->SendGetOneImage(image);
        }
        av_free_packet(packet);
    }

    if (!is->quit)
    {
        is->quit = true;
    }

    av_free(pFrame);
    av_free(pFrameRGB);
    av_free(out_buffer_rgb);

    is->videoThreadFinished = true;
    return 0;
}

#define MAX_AUDIO_SIZE (1024*16*25*10)
#define MAX_VIDEO_SIZE (1024*255*25*2)

VideoPlayer::VideoPlayer()
    : m_playerState(PlayerState::Stop)
{
}

void VideoPlayer::SendGetOneImage(QImage& img)
{
    emit SIG_setImage(img);
}

void VideoPlayer::setUrl(const QString &url)
{
    if (m_playerState != PlayerState::Stop) return;
    m_url = url;
    m_playerState = PlayerState::Playing;
    this->start();
}

void VideoPlayer::play()
{
    m_videoState.isPause = false;
    if (m_playerState != Pause) return;
    m_playerState = Playing;
}

void VideoPlayer::pause()
{
    m_videoState.isPause = true;
    if (m_playerState != Playing) return;
    m_playerState = Pause;
}

void VideoPlayer::stop(bool isWait)
{
    m_videoState.isPause = false;
    m_videoState.quit = true;
    m_playerState = PlayerState::Stop;
    if (isWait) {
        this->wait(3000);
    }
}

PlayerState VideoPlayer::playerState() const
{
    return m_playerState;
}

int64_t VideoPlayer::getCurrentPos()
{
    if (m_videoState.pFormatCtx == nullptr) return 0;
    if (m_videoState.videoStream == -1 && m_videoState.audioStream == -1) return 0;
    return (int64_t)m_videoState.audio_clock;
}

int64_t VideoPlayer::getDuration()
{
    if (m_videoState.pFormatCtx == nullptr) return 0;
    int64_t duration = m_videoState.pFormatCtx->duration;
    if (duration == AV_NOPTS_VALUE) return 0;
    return duration;
}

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
    avformat_network_init();  // 启用网络支持（HTTP）
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER))
    {
        printf("Couldn't init SDL:%s\n", SDL_GetError());
        return;
    }
    memset(&m_videoState, 0, sizeof(VideoState));

    // ==== HTTP: 直接 avformat_open_input(url) ====
    AVFormatContext *pFormatCtx = avformat_alloc_context();
    // 设置超时避免网络卡死
    AVDictionary *opts = NULL;
    av_dict_set(&opts, "timeout", "10000000", 0);  // 10秒超时（微秒）
    av_dict_set(&opts, "reconnect", "1", 0);        // 断线自动重连
    av_dict_set(&opts, "reconnect_streamed", "1", 0);
    av_dict_set(&opts, "reconnect_delay_max", "5", 0);

    qDebug() << "VideoPlayer: opening" << m_url;
    if (avformat_open_input(&pFormatCtx, m_url.toStdString().c_str(), NULL, &opts) != 0)
    {
        qDebug() << "can't open url:" << m_url;
        av_dict_free(&opts);
        return;
    }
    av_dict_free(&opts);
    // =========================================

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

    if (videoStream != -1)
    {
        pCodecCtx = pFormatCtx->streams[videoStream]->codec;
        pCodec = avcodec_find_decoder(pCodecCtx->codec_id);
        if (pCodec == NULL) {
            printf("Codec not found.");
            return;
        }
        if (avcodec_open2(pCodecCtx, pCodec, NULL) < 0) {
            printf("Could not open codec.");
            return;
        }
        m_videoState.video_st = pFormatCtx->streams[videoStream];
        m_videoState.pCodecCtx = pCodecCtx;
        m_videoState.videoq = new PacketQueue;
        packet_queue_init(m_videoState.videoq);

        if (m_videoState.audioStream != -1) {
            m_videoState.video_tid = SDL_CreateThread(video_thread, "video_thread", &m_videoState);
        } else {
            double fps = av_q2d(m_videoState.video_st->r_frame_rate);
            double pts_diff = 1 / fps;
            SDL_TimerID timer_id = SDL_AddTimer(pts_diff * 1000, timer_callback, &m_videoState);
            if (timer_id == 0) {
                fprintf(stderr, "SDL_AddTimer Error: %s\n", SDL_GetError());
                return;
            }
        }
    }

    if (audioStream != -1)
    {
        pAudioCodecCtx = pFormatCtx->streams[audioStream]->codec;
        pAudioCodec = avcodec_find_decoder(pAudioCodecCtx->codec_id);
        if (!pAudioCodec) {
            printf("Couldn't find decoder\n");
            return;
        }
        avcodec_open2(pAudioCodecCtx, pAudioCodec, NULL);
        m_videoState.audio_st = pFormatCtx->streams[audioStream];
        m_videoState.pAudioCodecCtx = pAudioCodecCtx;

        SDL_LockAudio();
        wanted_spec.freq = pAudioCodecCtx->sample_rate;
        switch (pFormatCtx->streams[audioStream]->codec->sample_fmt)
        {
        case AV_SAMPLE_FMT_U8:
            wanted_spec.format = AUDIO_S8;
            break;
        case AV_SAMPLE_FMT_S16:
            wanted_spec.format = AUDIO_S16SYS;
            break;
        default:
            wanted_spec.format = AUDIO_S16SYS;
            break;
        };
        wanted_spec.channels = pAudioCodecCtx->channels;
        wanted_spec.silence = 0;
        wanted_spec.samples = SDL_AUDIO_BUFFER_SIZE;
        wanted_spec.callback = audio_callback;
        wanted_spec.userdata = &m_videoState;

        m_videoState.audioID = SDL_OpenAudioDevice(NULL, 0, &wanted_spec, &spec, 0);
        if (m_videoState.audioID < 0) {
            printf("Couldn't open Audio: %s\n", SDL_GetError());
            return;
        }

        switch (pFormatCtx->streams[audioStream]->codec->sample_fmt)
        {
        case AV_SAMPLE_FMT_U8:
            m_videoState.out_frame.format = AV_SAMPLE_FMT_U8;
            break;
        case AV_SAMPLE_FMT_S16:
            m_videoState.out_frame.format = AV_SAMPLE_FMT_S16;
            break;
        default:
            m_videoState.out_frame.format = AV_SAMPLE_FMT_S16;
            break;
        };
        m_videoState.out_frame.sample_rate = pAudioCodecCtx->sample_rate;
        m_videoState.out_frame.channel_layout =
                av_get_default_channel_layout(pAudioCodecCtx->channels);
        m_videoState.out_frame.channels = pAudioCodecCtx->channels;
        m_videoState.audioq = new PacketQueue;
        packet_queue_init(m_videoState.audioq);
        m_videoState.audioFrame = av_frame_alloc();
        SDL_UnlockAudio();
        SDL_PauseAudioDevice(m_videoState.audioID, 0);
    }

    packet = (AVPacket *) malloc(sizeof(AVPacket));
    int DelayCount = 0;
    while(1)
    {
        if (m_videoState.quit) break;
        if (m_videoState.audioStream != -1 && m_videoState.audioq->size > MAX_AUDIO_SIZE) {
            SDL_Delay(10);
            continue;
        }
        if (m_videoState.videoStream != -1 && m_videoState.videoq->size > MAX_VIDEO_SIZE) {
            SDL_Delay(10);
            continue;
        }
        if (av_read_frame(pFormatCtx, packet) < 0)
        {
            DelayCount++;
            if (DelayCount >= 300)
            {
                m_videoState.readFinished = true;
                DelayCount = 0;
            }
            if (m_videoState.quit) break;
            SDL_Delay(10);
            continue;
        }
        if (packet->stream_index == m_videoState.videoStream)
        {
            packet_queue_put(m_videoState.videoq, packet);
        }
        else if (packet->stream_index == m_videoState.audioStream)
        {
            packet_queue_put(m_videoState.audioq, packet);
        }
        else
        {
            av_free_packet(packet);
        }
    }

    while (!m_videoState.quit)
    {
        SDL_Delay(100);
    }

    if (m_videoState.videoStream != -1)
        packet_queue_flush(m_videoState.videoq);
    if (m_videoState.audioStream != -1)
        packet_queue_flush(m_videoState.audioq);
    while (m_videoState.videoStream != -1 && !m_videoState.videoThreadFinished)
    {
        SDL_Delay(10);
    }

    if (audioStream != -1)
        avcodec_close(pAudioCodecCtx);
    if (videoStream != -1)
        avcodec_close(pCodecCtx);

    avformat_close_input(&pFormatCtx);

    m_videoState.readThreadFinished = true;
    m_playerState = PlayerState::Stop;
}

int audio_decode_frame(VideoState *is, uint8_t *audio_buf, int buf_size)
{
    AVPacket pkt;
    uint8_t *audio_pkt_data = NULL;
    int audio_pkt_size = 0;
    int len1, data_size;
    AVCodecContext *aCodecCtx = is->pAudioCodecCtx;
    AVFrame *audioFrame = is->audioFrame;
    PacketQueue *audioq = is->audioq;
    AVFrame wanted_frame = is->out_frame;
    if (!aCodecCtx || !audioFrame || !audioq) return -1;
    struct SwrContext *swr_ctx = NULL;
    int convert_len;
    for (;;)
    {
        if (is->quit) return -1;
        if (is->isPause) return -1;
        if (!audioq) return -1;
        if (packet_queue_get(audioq, &pkt, 0) <= 0) return -1;
        audio_pkt_data = pkt.data;
        audio_pkt_size = pkt.size;
        while (audio_pkt_size > 0)
        {
            if (is->quit) return -1;
            int got_picture;
            memset(audioFrame, 0, sizeof(AVFrame));
            int ret = avcodec_decode_audio4(aCodecCtx, audioFrame, &got_picture, &pkt);
            if (ret < 0) {
                printf("Error in decoding audio frame.\n");
                exit(0);
            }
            switch (is->out_frame.format)
            {
            case AV_SAMPLE_FMT_U8:
                data_size = audioFrame->nb_samples * is->out_frame.channels * 1;
                break;
            case AV_SAMPLE_FMT_S16:
                data_size = audioFrame->nb_samples * is->out_frame.channels * 2;
                break;
            default:
                data_size = audioFrame->nb_samples * is->out_frame.channels * 2;
                break;
            }
            if (pkt.pts != AV_NOPTS_VALUE)
            {
                is->audio_clock = pkt.pts * av_q2d(is->audio_st->time_base) * 1000000;
            }
            else
            {
                is->audio_clock = (*(uint64_t *)audioFrame->opaque) *
                                  av_q2d(is->audio_st->time_base) * 1000000;
            }
            if (got_picture)
            {
                swr_ctx = swr_alloc_set_opts(NULL, wanted_frame.channel_layout,
                                             (AVSampleFormat)wanted_frame.format,
                                             wanted_frame.sample_rate,
                                             audioFrame->channel_layout,
                                             (AVSampleFormat)audioFrame->format,
                                             audioFrame->sample_rate, 0, NULL);
                if (swr_ctx == NULL || swr_init(swr_ctx) < 0)
                {
                    printf("swr_init error\n");
                    break;
                }
                convert_len = swr_convert(swr_ctx, &audio_buf,
                                          AVCODEC_MAX_AUDIO_FRAME_SIZE,
                                          (const uint8_t **)audioFrame->data,
                                          audioFrame->nb_samples);
                swr_free(&swr_ctx);
            }
            audio_pkt_size -= ret;
            if (audioFrame->nb_samples <= 0) continue;
            av_free_packet(&pkt);
            return data_size;
        }
        av_free_packet(&pkt);
    }
}

int find_stream_index(AVFormatContext *pformat_ctx, int *video_stream, int *audio_stream)
{
    assert(video_stream != NULL || audio_stream != NULL);
    int i = 0;
    int audio_index = -1;
    int video_index = -1;
    for (i = 0; i < pformat_ctx->nb_streams; i++)
    {
        if (pformat_ctx->streams[i]->codec->codec_type == AVMEDIA_TYPE_VIDEO)
            video_index = i;
        if (pformat_ctx->streams[i]->codec->codec_type == AVMEDIA_TYPE_AUDIO)
            audio_index = i;
    }
    if (video_stream == NULL) { *audio_stream = audio_index; return *audio_stream; }
    if (audio_stream == NULL) { *video_stream = video_index; return *video_stream; }
    *video_stream = video_index;
    *audio_stream = audio_index;
    return 0;
}

void audio_callback(void *userdata, Uint8 *stream, int len)
{
    VideoState *is = (VideoState *) userdata;
    int len1, audio_data_size;

    memset(stream, 0, len);
    if (is->isPause) return;

    while (len > 0)
    {
        if (is->audio_buf_index >= is->audio_buf_size) {
            audio_data_size = audio_decode_frame(is, is->audio_buf, sizeof(is->audio_buf));
            if (audio_data_size < 0) {
                is->audio_buf_size = 1024;
                memset(is->audio_buf, 0, is->audio_buf_size);
            } else {
                is->audio_buf_size = audio_data_size;
            }
            is->audio_buf_index = 0;
        }
        len1 = is->audio_buf_size - is->audio_buf_index;
        if (len1 > len) len1 = len;
        memset(stream, 0, len1);
        SDL_MixAudioFormat(stream, (uint8_t *) is->audio_buf + is->audio_buf_index,
                           AUDIO_S16SYS, len1, 100);
        len -= len1;
        stream += len1;
        is->audio_buf_index += len1;
    }
}

Uint32 timer_callback(Uint32 interval, void *param)
{
    VideoState *is = (VideoState *)param;
    AVPacket pkt1, *packet = &pkt1;
    int ret, got_picture, numBytes;
    double video_pts = 0;
    double audio_pts = 0;
    AVFrame *pFrame, *pFrameRGB;
    uint8_t *out_buffer_rgb;
    struct SwsContext *img_convert_ctx;
    AVCodecContext *pCodecCtx = is->pCodecCtx;
    pFrame = av_frame_alloc();
    pFrameRGB = av_frame_alloc();
    img_convert_ctx = sws_getContext(pCodecCtx->width, pCodecCtx->height,
                                     pCodecCtx->pix_fmt, pCodecCtx->width, pCodecCtx->height,
                                     AV_PIX_FMT_RGB32, SWS_BICUBIC, NULL, NULL, NULL);
    numBytes = avpicture_get_size(AV_PIX_FMT_RGB32,
                                  pCodecCtx->width, pCodecCtx->height);
    out_buffer_rgb = (uint8_t *) av_malloc(numBytes * sizeof(uint8_t));
    avpicture_fill((AVPicture *) pFrameRGB, out_buffer_rgb, AV_PIX_FMT_RGB32,
                   pCodecCtx->width, pCodecCtx->height);
    do
    {
        if (packet_queue_get(is->videoq, packet, 0) <= 0)
        {
            if (is->readFinished && is->audioq->nb_packets == 0)
                break;
            else
            {
                SDL_Delay(1);
                continue;
            }
        }
        if (is->audioStream != -1) {
            while (1)
            {
                if (is->quit) break;
                if (is->audioq->size == 0) break;
                audio_pts = is->audio_clock;
                video_pts = is->video_clock;
                if (video_pts <= audio_pts) break;
                SDL_Delay(5);
            }
        }
        ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
        if (ret < 0) {
            av_log(NULL, AV_LOG_ERROR, "Error decoding video frame\n");
            break;
        }
        video_pts = pFrame->pts = pFrame->best_effort_timestamp;
        video_pts *= 1000000 * av_q2d(is->video_st->time_base);
        video_pts = synchronize_video(is, pFrame, video_pts);
        if (got_picture) {
            sws_scale(img_convert_ctx,
                      (uint8_t const * const *) pFrame->data,
                      pFrame->linesize, 0, pCodecCtx->height, pFrameRGB->data,
                      pFrameRGB->linesize);
            QImage tmpImg((uchar *)out_buffer_rgb, pCodecCtx->width,
                          pCodecCtx->height, QImage::Format_RGB32);
            QImage image = tmpImg.copy();
            is->m_player->SendGetOneImage(image);
        }
        av_free_packet(packet);
    } while (0);
    av_free(pFrame);
    av_free(pFrameRGB);
    av_free(out_buffer_rgb);
    return interval;
}
```

关键改动点：
- `#include "streambuffer.h"` → 删除
- `avio_alloc_context()` + `stream_read_callback` → 删除
- `avformat_open_input(NULL, ...)` → `avformat_open_input(url, ...)`
- 新增 `avformat_network_init()` 启用 HTTP 支持
- 新增 `AVDictionary` 超时/重连选项
- 新增 `getCurrentPos()` / `getDuration()` 实现
- `stop()` 设置 `m_videoState.quit = true`
- 删除 `av_freep(&m_videoState.avio_buf)` 和 `avio_context_free`

- [ ] **Step 2: 提交**

```bash
cd d:/Study/NetDisk
git add NetDisk_Client/videoplayer.cpp
git commit -m "feat: rewrite videoplayer.cpp for HTTP — replace AVIO with avformat_open_input(url)"
```

---

### Task 5: 重写 NetDisk_Client playerdialog.h — 集成版

**Files:**
- Modify: `NetDisk_Client/playerdialog.h`

基于 Task 2 中 RadioPlayerDemo 的修复，写入集成版本（去掉 pb_start，新增 SIG_closePlay + 进度条逻辑）。

- [ ] **Step 1: 完全重写 playerdialog.h**

用以下内容完全替换：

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
    void SIG_closePlay();

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void slot_setImage(QImage img);
    void on_pb_resume_clicked();
    void on_pb_pause_clicked();
    void on_pb_stop_clicked();

    void slot_updateProgress();
    void slot_sliderPressed();
    void slot_sliderMoved(int value);
    void slot_sliderReleased();

private:
    Ui::PlayerDialog *ui;
    int isStop;
    VideoPlayer* m_player;
    QTimer m_timer;
    bool m_isSeeking;
};

#endif // PLAYERDIALOG_H
```

- [ ] **Step 2: 提交**

```bash
cd d:/Study/NetDisk
git add NetDisk_Client/playerdialog.h
git commit -m "feat: rewrite playerdialog.h — add progress tracking and seek slots"
```

---

### Task 6: 重写 NetDisk_Client playerdialog.cpp — 集成版

**Files:**
- Modify: `NetDisk_Client/playerdialog.cpp`

- [ ] **Step 1: 完全重写 playerdialog.cpp**

用以下内容完全替换：

```cpp
#include "playerdialog.h"
#include "ui_playerdialog.h"
#include <QPixmap>
#include <QCloseEvent>
#include <QDebug>

PlayerDialog::PlayerDialog(QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::PlayerDialog)
    , m_isSeeking(false)
{
    ui->setupUi(this);

    m_player = new VideoPlayer;
    connect(m_player, SIGNAL(SIG_setImage(QImage)),
            this, SLOT(slot_setImage(QImage)));

    m_timer.setInterval(200);
    connect(&m_timer, SIGNAL(timeout()), this, SLOT(slot_updateProgress()));

    connect(ui->slider_videoProcess, SIGNAL(sliderPressed()), this, SLOT(slot_sliderPressed()));
    connect(ui->slider_videoProcess, SIGNAL(sliderMoved(int)), this, SLOT(slot_sliderMoved(int)));
    connect(ui->slider_videoProcess, SIGNAL(sliderReleased()), this, SLOT(slot_sliderReleased()));

    slot_PlayerStateChanged(PlayerState::Stop);

    ui->pb_start->hide();
}

PlayerDialog::~PlayerDialog()
{
    // VideoPlayer lifecycle is managed by the caller (via SIG_closePlay signal)
    // Don't delete m_player here — caller will stop + delete it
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
    this->close();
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

static QString formatTime(int64_t us)
{
    if (us < 0) us = 0;
    int totalSec = (int)(us / 1000000);
    int h = totalSec / 3600;
    int m = (totalSec % 3600) / 60;
    int s = totalSec % 60;
    return QString("%1:%2:%3")
        .arg(h, 2, 10, QChar('0'))
        .arg(m, 2, 10, QChar('0'))
        .arg(s, 2, 10, QChar('0'));
}

void PlayerDialog::slot_updateProgress()
{
    if (m_isSeeking) return;
    if (m_player->playerState() != PlayerState::Playing) return;

    int64_t duration = m_player->getDuration();
    int64_t current = m_player->getCurrentPos();

    if (duration > 0) {
        ui->slider_videoProcess->setRange(0, (int)(duration / 1000));
        ui->slider_videoProcess->setValue((int)(current / 1000));
        ui->lb_totalTime->setText(formatTime(duration));
        ui->lb_curTime->setText(formatTime(current));
    }
}

void PlayerDialog::slot_sliderPressed()
{
    m_isSeeking = true;
}

void PlayerDialog::slot_sliderMoved(int value)
{
    ui->lb_curTime->setText(formatTime((int64_t)value * 1000));
}

void PlayerDialog::slot_sliderReleased()
{
    int64_t targetMs = ui->slider_videoProcess->value();
    int64_t targetUs = targetMs * 1000;

    if (m_player->m_videoState.pFormatCtx) {
        int streamIndex = m_player->m_videoState.videoStream;
        if (streamIndex < 0) streamIndex = m_player->m_videoState.audioStream;
        if (streamIndex >= 0) {
            int64_t seekTarget = av_rescale_q(targetUs, AV_TIME_BASE_Q,
                m_player->m_videoState.pFormatCtx->streams[streamIndex]->time_base);
            av_seek_frame(m_player->m_videoState.pFormatCtx, streamIndex,
                         seekTarget, AVSEEK_FLAG_BACKWARD);
            packet_queue_flush(m_player->m_videoState.videoq);
            if (m_player->m_videoState.audioq)
                packet_queue_flush(m_player->m_videoState.audioq);
        }
    }

    m_isSeeking = false;
}
```

- [ ] **Step 2: 提交**

```bash
cd d:/Study/NetDisk
git add NetDisk_Client/playerdialog.cpp
git commit -m "feat: rewrite playerdialog.cpp — progress bar, seek, stop with close cleanup"
```

---

### Task 7: 重写 CKernel — HTTP 方案

**Files:**
- Modify: `NetDisk_Client/ckernel.h`
- Modify: `NetDisk_Client/ckernel.cpp`

- [ ] **Step 1: 修改 ckernel.h**

删除 AVIO 相关 include 和成员，替换为简单 HTTP 版本：

从头部删除：
```cpp
// 删除这两行
#include "playcontext.h"
#include "streambuffer.h"
```

添加前向声明：
```cpp
class PlayerDialog;
class VideoPlayer;
```

将私有成员：
```cpp
    QMap<int, PlayContext*> m_mapPlayContext;
    QSet<int> m_pendingPlayTimestamps;

    void cleanupPlayContext(int timestamp);
```

替换为：
```cpp
    QMap<int, PlayerDialog*> m_mapPlayDialogs;  // timestamp -> 播放窗口
    void cleanupPlayDialog(int timestamp);
```

- [ ] **Step 2: 修改 ckernel.cpp**

删除头部 include：
```cpp
// 删除
#include "streambuffer.h"
#include "playcontext.h"
```

保留：
```cpp
#include "playerdialog.h"
#include "videoplayer.h"
```

- [ ] **Step 3: 重写 slot_playVideo**

用以下内容替换 `NetDisk_Client/ckernel.cpp` 中约第 1404 行的 `slot_playVideo` 函数：

```cpp
void CKernel::slot_playVideo(int fileid, QString dir)
{
    // 1. 生成时间戳和 token
    int ts = QDateTime::currentSecsSinceEpoch().toInt();
    // token = MD5(ts + userid + secret) —— 与 nginx secure_link_md5 公式一致
    QString raw = QString::number(ts) + QString::number(m_id) + "NetDisk_Secret_Key";
    MD5 md5(raw.toStdString());
    QString token = md5.toString().c_str();

    // 2. 获取文件名（需要根据 fileid 和 dir 从文件信息中获取）
    QString fileName;
    // 从当前文件列表中查找文件名
    // CKernel 在 slot_dealGetFileInfoRs 中维护了文件列表
    // 这里需要 MainDialog 提供 fileid→name 的映射
    // 简化方案：通过 MainDialog 的信号传递 fileName
    // 实际实现：扩展 SIG_playVideo 信号增加 fileName 参数
    (void)fileid; // 暂时标记未使用——文件名需要从 MainDialog 传入
    (void)dir;    // 同上

    // TODO: 扩展 SIG_playVideo 信号增加 fileName 参数
    // 当前保留占位，Task 9 完成后连起来
}
```

- [ ] **Step 4: 重写 cleanupPlayContext → cleanupPlayDialog**

用以下内容替换约第 1424 行的 `cleanupPlayContext`：

```cpp
void CKernel::cleanupPlayDialog(int timestamp)
{
    if (m_mapPlayDialogs.count(timestamp) == 0) return;

    PlayerDialog* dialog = m_mapPlayDialogs[timestamp];
    VideoPlayer* player = dialog->getVideoPlayer();
    player->stop(true);
    player->wait(3000);

    delete player;
    delete dialog;
    m_mapPlayDialogs.erase(timestamp);
}
```

- [ ] **Step 5: 修改 slot_dealFileHeaderRq — 删除播放路径**

找到约第 710-754 行的播放路径分支（`if (m_pendingPlayTimestamps.contains(...))`），**整段删除**。HTTP 方案不走 TCP 协议的 DOWNLOAD_FILE 流程。

- [ ] **Step 6: 修改 slot_dealFileContentRq — 删除播放路径**

找到约第 818-842 行的播放路径分支（`if (m_mapPlayContext.count(...))`），**整段删除**。

- [ ] **Step 7: 提交**

```bash
cd d:/Study/NetDisk
git add NetDisk_Client/ckernel.h NetDisk_Client/ckernel.cpp
git commit -m "feat: simplify CKernel for HTTP playback — remove AVIO/StreamBuffer/PlayContext"
```

---

### Task 8: 删除不需要的文件

**Files:**
- Delete: `NetDisk_Client/streambuffer.h`
- Delete: `NetDisk_Client/streambuffer.cpp`
- Delete: `NetDisk_Client/playcontext.h`

- [ ] **Step 1: 删除文件**

```bash
cd d:/Study/NetDisk
git rm NetDisk_Client/streambuffer.h NetDisk_Client/streambuffer.cpp NetDisk_Client/playcontext.h
```

- [ ] **Step 2: 提交**

```bash
git commit -m "feat: remove StreamBuffer and PlayContext — no longer needed with HTTP approach"
```

---

### Task 9: 扩展 SIG_playVideo 信号 — 传递文件名

**Files:**
- Modify: `NetDisk_Client/maindialog.h`
- Modify: `NetDisk_Client/maindialog.cpp`
- Modify: `NetDisk_Client/ckernel.h`
- Modify: `NetDisk_Client/ckernel.cpp`

当前 `SIG_playVideo(int fileid, QString dir)` 只传 fileid 和 dir，缺少 fileName。扩展信号增加 fileName 参数。

- [ ] **Step 1: maindialog.h 修改信号声明**

将约第 46 行：
```cpp
    void SIG_playVideo( int fileid , QString dir);
```
替换为：
```cpp
    void SIG_playVideo( int fileid , QString dir , QString fileName);
```

- [ ] **Step 2: maindialog.cpp — 双击视频 emit 增加 fileName**

将约第 835 行：
```cpp
            Q_EMIT SIG_playVideo(item0->m_info.fileid, dir);
```
替换为：
```cpp
            Q_EMIT SIG_playVideo(item0->m_info.fileid, dir, item0->m_info.name);
```

- [ ] **Step 3: maindialog.cpp — 右键菜单 emit 增加 fileName**

将约第 320 行：
```cpp
    Q_EMIT SIG_playVideo(array.first(), ui->lb_path->text());
```

修改为（需要获取 fileName）：
```cpp
    int fileid = array.first();
    QString dir = ui->lb_path->text();
    // 从表格中查找对应的 fileName
    QString fileName;
    int rows = ui->table_file->rowCount();
    for (int i = 0; i < rows; ++i) {
        MyTableWidgetItem *item = (MyTableWidgetItem *)ui->table_file->item(i, 0);
        if (item->m_info.fileid == fileid) {
            fileName = item->m_info.name;
            break;
        }
    }
    Q_EMIT SIG_playVideo(fileid, dir, fileName);
```

- [ ] **Step 4: ckernel.h 修改槽函数声明**

将约第 87 行：
```cpp
    void slot_playVideo(int fileid, QString dir);
```
替换为：
```cpp
    void slot_playVideo(int fileid, QString dir, QString fileName);
```

- [ ] **Step 5: ckernel.cpp 修改 connect**

将约第 88-89 行：
```cpp
    connect(m_mainDialog, SIGNAL(SIG_playVideo(int,QString)),
            this, SLOT(slot_playVideo(int,QString)));
```
替换为：
```cpp
    connect(m_mainDialog, SIGNAL(SIG_playVideo(int,QString,QString)),
            this, SLOT(slot_playVideo(int,QString,QString)));
```

- [ ] **Step 6: 重写 slot_playVideo 实现**

用以下内容替换之前写的占位实现：

```cpp
void CKernel::slot_playVideo(int fileid, QString dir, QString fileName)
{
    // 1. 生成 timestamp 和 token
    int ts = QDateTime::currentSecsSinceEpoch().toInt();
    QString raw = QString::number(ts) + QString::number(m_id) + "NetDisk_Secret_Key";
    MD5 md5(raw.toStdString());
    QString token = md5.toString().c_str();

    // 2. URL 编码文件名（中文等特殊字符）
    QByteArray encodedName = QUrl::toPercentEncoding(fileName);
    QByteArray encodedDir = QUrl::toPercentEncoding(dir);

    // 3. 拼接 HTTP URL
    // nginx alias /home/colin/NetDisk/
    // 请求: /files/<userid>/<dir>/<filename>?md5=...&ts=...&uid=...
    QString url = QString("http://%1:8080/files/%2%3%4?md5=%5&ts=%6&uid=%7")
        .arg(m_ip)
        .arg(m_id)
        .arg(QString::fromUtf8(encodedDir))
        .arg(QString::fromUtf8(encodedName))
        .arg(token)
        .arg(ts)
        .arg(m_id);

    qDebug() << "slot_playVideo URL:" << url;

    // 4. 创建播放器
    PlayerDialog* dialog = new PlayerDialog;
    VideoPlayer* player = dialog->getVideoPlayer();

    // 5. 管理生命周期
    connect(dialog, &PlayerDialog::SIG_closePlay, this, [this, ts]() {
        cleanupPlayDialog(ts);
    });
    m_mapPlayDialogs[ts] = dialog;

    // 6. 显示窗口
    dialog->show();

    // 7. 设置 URL 开始播放
    player->setUrl(url);
}
```

需要新增 include：
```cpp
#include <QUrl>
```

- [ ] **Step 7: 提交**

```bash
cd d:/Study/NetDisk
git add NetDisk_Client/maindialog.h NetDisk_Client/maindialog.cpp NetDisk_Client/ckernel.h NetDisk_Client/ckernel.cpp
git commit -m "feat: extend SIG_playVideo with fileName, implement HTTP URL generation"
```

---

### Task 10: 更新 NetDisk.pro — 删除无用源文件

**Files:**
- Modify: `NetDisk_Client/NetDisk.pro`

- [ ] **Step 1: 从 SOURCES 和 HEADERS 删除 streambuffer 和 playcontext**

替换 `NetDisk_Client/NetDisk.pro` 中：
```qmake
SOURCES += \
    ...
    packetqueue.cpp \
    playerdialog.cpp \
    streambuffer.cpp \
    videoplayer.cpp

HEADERS += \
    ...
    packetqueue.h \
    playcontext.h \
    playerdialog.h \
    streambuffer.h \
    videoplayer.h
```

为：
```qmake
SOURCES += \
    ...
    packetqueue.cpp \
    playerdialog.cpp \
    videoplayer.cpp

HEADERS += \
    ...
    packetqueue.h \
    playerdialog.h \
    videoplayer.h
```

即删除 `streambuffer.cpp`、`playcontext.h`、`streambuffer.h` 三行。

- [ ] **Step 2: 提交**

```bash
cd d:/Study/NetDisk
git add NetDisk_Client/NetDisk.pro
git commit -m "chore: remove streambuffer and playcontext from .pro"
```

---

### Task 11: 构建验证

- [ ] **Step 1: 确认文件列表**

运行：
```bash
ls NetDisk_Client/videoplayer.h NetDisk_Client/videoplayer.cpp \
   NetDisk_Client/playerdialog.h NetDisk_Client/playerdialog.cpp \
   NetDisk_Client/playerdialog.ui NetDisk_Client/packetqueue.h \
   NetDisk_Client/packetqueue.cpp NetDisk_Client/ckernel.h \
   NetDisk_Client/ckernel.cpp NetDisk_Client/maindialog.h \
   NetDisk_Client/maindialog.cpp NetDisk_Client/NetDisk.pro
```
确认所有文件存在，且已删除 streambuffer.h/cpp 和 playcontext.h。

- [ ] **Step 2: 编译**

在 Qt Creator 中打开 `NetDisk_Client/NetDisk.pro`，Build。

或命令行：
```bash
cd NetDisk_Client
qmake NetDisk.pro
make
```

预期：编译通过，无错误。

- [ ] **Step 3: 确保运行时 DLL 存在**

```bash
# 确认构建输出目录有这些 DLL
ls RadioPlayerDemo/SDL2-2.0.10/lib/x86/SDL2.dll
ls RadioPlayerDemo/ffmpeg-4.2.2/bin/*.dll
```

- [ ] **Step 4: 提交最终状态**

```bash
cd d:/Study/NetDisk
git status
# 确认无遗漏文件
```

---

### Task 12: 服务端 nginx 安装与配置

- [ ] **Step 1: 检查 nginx 是否已安装**

在服务器上运行：
```bash
which nginx && nginx -v
```

如果已安装，输出 `nginx version: nginx/1.x.x`。继续 Step 2。

如果未安装（command not found）：
```bash
sudo apt update
sudo apt install nginx
```

- [ ] **Step 2: 确认 secure_link 模块已编译**

```bash
nginx -V 2>&1 | grep -o "secure_link"
```

如果输出 `secure_link`，模块可用。继续 Step 3。

如果没有输出，需要重新编译 nginx 或安装 nginx-extras：
```bash
sudo apt install nginx-extras
```

- [ ] **Step 3: 配置 nginx**

编辑 `/etc/nginx/nginx.conf`，在 `http {}` 块内添加：

```nginx
http {
    # ... existing config ...

    # secure_link_md5 必须在 http 块内声明
    secure_link_md5 "$arg_ts$arg_uid NetDisk_Secret_Key";

    # ... existing config ...
}
```

创建 `/etc/nginx/conf.d/netdisk.conf`：

```nginx
server {
    listen 8080;

    location /files/ {
        secure_link $arg_md5,$arg_ts,$arg_uid;
        # secure_link_md5 expression is in http block

        if ($secure_link = "") {
            return 403;
        }

        alias /home/colin/NetDisk/;
        add_header Content-Disposition "inline";

        # 允许跨域（如果客户端和 nginx 不同 IP）
        add_header Access-Control-Allow-Origin *;
    }
}
```

- [ ] **Step 4: 测试配置并启动**

```bash
sudo nginx -t           # 测试配置语法
sudo systemctl reload nginx   # 重载配置
```

如果配置有错误，`nginx -t` 会指出具体行号。

- [ ] **Step 5: 验证可以访问**

```bash
# 不用 token 应返回 403
curl -v http://127.0.0.1:8080/files/test.txt 2>&1 | grep "403"

# 构造正确 token 应返回文件
TOKEN=$(echo -n "123456781 NetDisk_Secret_Key" | md5sum | cut -d' ' -f1)
curl -v "http://127.0.0.1:8080/files/1/test.txt?md5=$TOKEN&ts=12345678&uid=1"
```

- [ ] **Step 6（可选）: 添加过期时间检查**

如果希望 token 有时效性（例如 1 小时内有效），在 nginx secure_link 中加上 expires：

```nginx
server {
    listen 8080;

    location /files/ {
        # $arg_md5,$arg_expires,$arg_uid
        # secure_link 返回空字符串时拒绝，返回 "0" 表示过期
        secure_link $arg_md5,$arg_ts,$arg_uid;
        secure_link_md5 "$arg_ts$arg_uid NetDisk_Secret_Key";

        if ($secure_link = "") {
            return 403;
        }
        if ($secure_link = "0") {
            return 410;  # Gone — token 过期
        }

        alias /home/colin/NetDisk/;
    }
}
```

---

## 构建注意事项

1. **编译器匹配**：RadioPlayerDemo 提供 MinGW 32-bit 的 FFmpeg/SDL2 库，需用对应 Qt 套件
2. **运行时 DLL**：SDL2.dll + FFmpeg DLL（avcodec-58、avformat-58、avutil-56、swresample-3、swscale-5 等）必须与 exe 同目录
3. **FFmpeg 版本锁定**：使用 RadioPlayerDemo 提供的 4.2.2 版本，不可混用
4. **nginx secure_link**：`secure_link_md5` 指令必须在 `http {}` 块内，不能在 `location {}` 内
5. **moov atom**：mp4 文件需要 moov 在文件头，否则 HTTP 播放无法 seek（上传后需用 `ffmpeg -c copy -movflags +faststart` 处理）
