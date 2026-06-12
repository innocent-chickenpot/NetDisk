#ifndef VIDEOPLAYER_H
#define VIDEOPLAYER_H

#include <QThread>
#include<QImage>
#include "PacketQueue.h"
#define AVCODEC_MAX_AUDIO_FRAME_SIZE 192000 //1 second of 48khz 32bit audio
#define SDL_AUDIO_BUFFER_SIZE 1024 //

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
#include "libavformat/avformat.h"
#include "libavdevice/avdevice.h"
#include"libswresample/swresample.h"
#include"libavutil/time.h"
#include "SDL.h"
}
///由于我们建立的是 C++的工程
///编译的时候使用的 C++的编译器编译
///而 FFMPEG 是 C 的库
///因此这里需要加上 extern "C"
///否则会提示各种未定义
///
///
///
///



class VideoPlayer ;
typedef struct VideoState {
    AVFormatContext *pFormatCtx;//相当于视频”文件指针”

    ///////////////音频///////////////////////////////////
    AVStream *audio_st; //音频流
    PacketQueue *audioq;//音频缓冲队列
    AVCodecContext *pAudioCodecCtx ;//音频解码器信息指针
    int audioStream;//视频音频流索引
    double audio_clock; ///<pts of last decoded frame 音频时钟
    SDL_AudioDeviceID audioID; //音频 ID
    AVFrame out_frame; //设置参数，供音频解码后的 swr_alloc_set_opts 使用。
    /// 音频回调函数使用的量
     uint8_t audio_buf[(AVCODEC_MAX_AUDIO_FRAME_SIZE * 3) / 2];
     unsigned int audio_buf_size = 0;
     unsigned int audio_buf_index = 0;
     AVFrame *audioFrame;

    /////////////////////////////////////////////////////

    ///////////////视频///////////////////////////////////
    AVStream *video_st; //视频流
    PacketQueue *videoq;//视频队列
    AVCodecContext *pCodecCtx ;//音频解码器信息指针
    int videoStream;//视频音频流索引
    double video_clock; ///<pts of last decoded frame 视频时钟
    SDL_Thread *video_tid; //视频线程 id
    //////////////////////////////////////////////////////
    /// 播放控制的变量
    bool isPause;//暂停标志
    bool quit; //停止
    bool readFinished; //读线程文件读取完毕
    bool readThreadFinished; //读取线程是否结束
    bool videoThreadFinished; // 视频线程是否结束
    /////////////////////////////////////////////////////
    //// 跳转相关的变量
    int seek_req; //跳转标志 -- 读线程
    int64_t seek_pos; //跳转的位置 -- 微秒
    int seek_flag_audio;//跳转标志 -- 用于音频线程中
    int seek_flag_video;//跳转标志 -- 用于视频线程中
    double seek_time; //跳转的时间(秒) 值和 seek_pos 是一样的
    //////////////////////////////////////////////////////
    int64_t start_time; //单位 微秒


    VideoState()
    {
        audio_clock = video_clock = start_time = 0;
    }
    VideoPlayer* m_player;//用于调用函数
} VideoState;


//run函数，获取图片
class VideoPlayer : public QThread
{
    Q_OBJECT
signals:
    void SIG_setImage(QImage img); //拷贝一份，不能引用
public:

    VideoPlayer();

    void run();
    QString m_fileName;
    VideoState m_videoState;
    void setFileName(const QString &newFileName);
    ///播放控制
    void play();
    void pause();
    void stop(bool isWait);

    PlayerState playerState() const;

    int64_t getCurrentPos();   // 当前播放位置（微秒）
    int64_t getDuration();     // 总时长（微秒）

private:
    PlayerState m_playerState;
public slots:
    void SendGetOneImage(QImage &img);
};

#endif // VIDEOPLAYER_H
