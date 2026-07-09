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
    volatile bool interrupted;
    int seek_req;
    int64_t seek_pos;
    int seek_reset;
    bool readFinished;
    bool readThreadFinished;
    bool videoThreadFinished;

    // 编解码器互斥锁 — seek 时主线程 flush codec 与解码线程竞争
    SDL_mutex *codec_mutex;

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
        interrupted = false;
        seek_req = 0;
        seek_pos = 0;
        seek_reset = 0;
        readFinished = false;
        readThreadFinished = false;
        videoThreadFinished = false;
        codec_mutex = nullptr;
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
    void seekTo(int64_t pos);

    void run() override;
    VideoState m_videoState;

public slots:
    void SendGetOneImage(QImage &img);

private:
    PlayerState m_playerState;
    QString m_url;
};

#endif // VIDEOPLAYER_H
