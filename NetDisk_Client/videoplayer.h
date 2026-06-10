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

    AVStream *video_st;
    PacketQueue *videoq;
    AVCodecContext *pCodecCtx;
    int videoStream;
    double video_clock;
    SDL_Thread *video_tid;

    bool isPause;
    bool quit;
    bool readFinished;
    bool readThreadFinished;
    bool videoThreadFinished;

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
    void SIG_seekRequest(int64_t pos);

public:
    VideoPlayer();
    void run() override;

    void setStreamBuffer(StreamBuffer* sb);
    void play();
    void pause();
    void stop(bool isWait);
    PlayerState playerState() const;

    VideoState m_videoState;

public slots:
    void SendGetOneImage(QImage &img);

private:
    PlayerState m_playerState;
    StreamBuffer* m_streamBuffer;
};

#endif // VIDEOPLAYER_H
