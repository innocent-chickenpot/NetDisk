#include "videoplayer.h"
#include <QCoreApplication>
#include <QDebug>

// =====================================================================
// 前向声明 — 各线程入口函数和辅助函数，定义在下方
// =====================================================================
static void audio_callback(void *userdata, Uint8 *stream, int len);
static int audio_decode_frame(VideoState *is, uint8_t *audio_buf, int buf_size);
static int find_stream_index(AVFormatContext *pformat_ctx, int *video_stream, int *audio_stream);
static Uint32 timer_callback(Uint32 interval, void *param);
static double synchronize_video(VideoState *is, AVFrame *src_frame, double pts);
static int video_thread(void *arg);

// =====================================================================
// FFmpeg 中断回调 — 注册到 AVFormatContext，NetDisk 调用 stop() 时通过
// 设置 interrupted=1 让阻塞在网络 I/O 上的 av_read_frame 尽快返回
// =====================================================================
static int interrupt_cb(void *opaque) {
    VideoState *is = (VideoState *)opaque;
    if (is->interrupted) {
        qDebug() << "interrupt_cb: returning 1 (interrupt!)";
        return 1;
    }
    return 0;
}

// =====================================================================
// 音视频同步 — 视频帧 PTS 修正 + video_clock 推进
//
// 核心思路：视频帧时钟 = 帧自身 PTS + 帧间隔预估
//   - 如果帧带有 PTS → 直接用作 video_clock
//   - 如果没有 PTS → 用上一帧的 video_clock 作为估计值
//
// 返回值：修正后的当前帧 PTS（用于和 audio_clock 比较做同步等待）
// 副作用：更新 is->video_clock 为"下一帧的预期显示时间"
// =====================================================================
double synchronize_video(VideoState *is, AVFrame *src_frame, double pts) {
    double frame_delay;
    if (pts != 0) {
        is->video_clock = pts;          // 帧带了 PTS，直接信任
    } else {
        pts = is->video_clock;          // 无 PTS，用上次的时钟估算
    }
    // 从视频流的时间基换算每帧理论时长（例如 30fps → 1/30 秒 ≈ 33333μs）
    frame_delay = av_q2d(is->video_st->codec->time_base);
    // repeat_pict：帧需要重复显示次数（telecine 等场景），补偿额外延迟
    frame_delay += src_frame->repeat_pict * (frame_delay * 0.5);
    is->video_clock += frame_delay;     // 推进到"下一帧的预期显示时间"
    return pts;
}

// =====================================================================
// 视频解码线程 — 独立的 SDL 线程
//
// 职责：videoq → H.264 解码 → YUV→RGB 转换 → 发信号给 Qt UI 线程
//
// 音画同步策略：视频追随音频（audio_clock 为主时钟）
//   如果 video_pts > audio_clock → 视频跑快了，SDL_Delay 等待
//   如果 video_pts ≤ audio_clock → 立刻渲染当前帧
//
// seek_reset 三层防御（修复 seek 死锁的关键）：
//   ① 取包后立即检查 → 丢弃旧包，重置 PTS，继续下一个包
//   ② 同步等待循环中检查 → 防止 audio_clock 已跳变而 video_pts 还是旧值导致死循环
//   ③ 同步等待后再次检查 → 跳过旧帧解码，避免 got_picture=0 时的 PTS 污染
// =====================================================================
int video_thread(void *arg)
{
    VideoState *is = (VideoState *) arg;
    AVPacket pkt1, *packet = &pkt1;
    int ret, got_picture, numBytes;
    double video_pts = 0;    // 当前帧 PTS（微秒）
    double audio_pts = 0;    // 音频时钟快照（微秒）
    AVFrame *pFrame, *pFrameRGB;
    uint8_t *out_buffer_rgb;
    struct SwsContext *img_convert_ctx;
    AVCodecContext *pCodecCtx = is->pCodecCtx;

    // ---- 初始化：分配 YUV 帧、RGB 帧、色彩转换上下文 ----
    pFrame = av_frame_alloc();                              // 解码后的原始 YUV 帧
    pFrameRGB = av_frame_alloc();                           // 转换后的 RGB 帧
    img_convert_ctx = sws_getContext(pCodecCtx->width, pCodecCtx->height,
                                     pCodecCtx->pix_fmt, pCodecCtx->width, pCodecCtx->height,
                                     AV_PIX_FMT_RGB32, SWS_BICUBIC, NULL, NULL, NULL);
    numBytes = avpicture_get_size(AV_PIX_FMT_RGB32,
                                  pCodecCtx->width, pCodecCtx->height);
    out_buffer_rgb = (uint8_t *) av_malloc(numBytes * sizeof(uint8_t));  // RGB 输出缓冲区
    avpicture_fill((AVPicture *) pFrameRGB, out_buffer_rgb, AV_PIX_FMT_RGB32,
                   pCodecCtx->width, pCodecCtx->height);

    // ---- 主循环：从视频队列取包 → 解码 → 同步 → 渲染 ----
    while(1)
    {
        if(is->quit) break;               // stop() 或播放完毕
        if(is->isPause) {
           SDL_Delay(5);                  // 暂停时自旋等待，避免 CPU 空转
           continue;
        }
        // ① 从视频包队列阻塞取包
        if (packet_queue_get(is->videoq, packet, 1) <= 0) break;

        // ② seek 后第一条：包队列已被 flush 清空，av_seek_frame 后读到的第一个包
        //    需要重置 video_pts，因为旧 PTS 已经无效
        if (is->seek_reset) {
            video_pts = 0;
            is->seek_reset = 0;
        }

        // ③ 音画同步等待（仅当有音频流时执行）
        if (is->audioStream != -1) {
            while(1)
            {
                if (is->quit) break;
                // seek 中途检测：audio_clock 已被 seek 重设为目标位置，
                // 如果 video_pts 还是 seek 前的大值，会永远 <= 不了 → 死锁
                if (is->seek_reset) {
                    video_pts = 0;
                    break;
                }
                audio_pts = is->audio_clock;        // 获取音频当前播放位置
                if (video_pts <= audio_pts) break;   // 视频没超前，可以显示
                SDL_Delay(5);                       // 视频超前了，等 5ms 再检查
            }
            if (is->quit) break;
        }

        // ④ seek 中途检测（第三层）：同步等待期间 seek 被触发，丢弃这个旧包
        if (is->seek_reset) {
            av_free_packet(packet);
            continue;
        }

        // ⑤ 解码：H.264 压缩包 → YUV 原始图像帧
        SDL_LockMutex(is->codec_mutex);
        ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
        SDL_UnlockMutex(is->codec_mutex);
        if (ret < 0) {
            av_log(NULL, AV_LOG_ERROR, "Error decoding video frame\n");
            break;
        }

        // ⑥ 解码成功 → YUV→RGB 转换 → 发送到 UI
        // ⚠️ PTS 计算必须在 got_picture==1 分支内：
        //    avcodec_flush_buffers 后 pFrame->best_effort_timestamp 可能是上一帧的脏值，
        //    如果 got_picture==0 还用它计算 PTS，会导致 video_clock 被污染 → 视频卡死
        if (got_picture) {
            // PTS 换算：帧时间戳 * 时间基 * 1000000 = 微秒级时钟
            video_pts = pFrame->pts = pFrame->best_effort_timestamp;
            video_pts *= 1000000 * av_q2d(is->video_st->time_base);
            video_pts = synchronize_video(is, pFrame, video_pts);  // 帧同步修正

            // YUV → RGB32 色彩空间转换（FFmpeg 原始帧格式 → Qt QImage 支持的格式）
            sws_scale(img_convert_ctx,
                      (uint8_t const * const *) pFrame->data,
                      pFrame->linesize, 0, pCodecCtx->height, pFrameRGB->data,
                      pFrameRGB->linesize);
            // ⚠️ 必须 .copy() 深拷贝：out_buffer_rgb 是循环复用的，
            //    不拷贝的话 QImage 底层引用的内存下一次循环会被覆盖 → UI 花屏或崩溃
            QImage tmpImg((uchar *)out_buffer_rgb, pCodecCtx->width,
                          pCodecCtx->height, QImage::Format_RGB32);
            QImage image = tmpImg.copy();
            is->m_player->SendGetOneImage(image);   // 跨线程信号发送到 UI
        }
        av_free_packet(packet);   // 释放 FFmpeg 内部分配的包内存
    }

    // 播放完毕收尾：通知外层 run() 退出
    if (!is->quit)
    {
        is->quit = true;
    }

    // 释放帧缓冲和转换上下文
    av_free(pFrame);
    av_free(pFrameRGB);
    av_free(out_buffer_rgb);

    is->videoThreadFinished = true;
    return 0;
}

// =====================================================================
// 队列背压上限
// =====================================================================
#define MAX_AUDIO_SIZE (1024*16*25*10)    // 音频队列最大字节数
#define MAX_VIDEO_SIZE (1024*255*25*2)    // 视频队列最大字节数

// =====================================================================
// VideoPlayer 类实现
// =====================================================================

VideoPlayer::VideoPlayer()
    : m_playerState(PlayerState::Stop)
{
}

// 视频线程 → UI 线程的跨线程信号转发
void VideoPlayer::SendGetOneImage(QImage& img)
{
    emit SIG_setImage(img);
}

// 设置播放 URL 并启动 QThread（run() 将在新线程中执行）
void VideoPlayer::setUrl(const QString &url)
{
    if (m_playerState != PlayerState::Stop) return;   // 仅 Stop 状态可设置
    m_url = url;
    m_playerState = PlayerState::Playing;
    this->start();   // QThread::start() → 内部创建线程 → 调用 run()
}

// 从暂停恢复播放
void VideoPlayer::play()
{
    m_videoState.isPause = false;
    if (m_playerState != Pause) return;
    m_playerState = Playing;
}

// 暂停：设标志位，解码线程检测到后自旋等待
void VideoPlayer::pause()
{
    m_videoState.isPause = true;
    if (m_playerState != Playing) return;
    m_playerState = Pause;
}

// 停止播放：
//   1. 设 quit=1 → 所有循环退出
//   2. 设 interrupted=1 → av_read_frame 中断回调返回 1，从网络阻塞中唤醒
//   3. isWait=true → 阻塞等待 QThread 线程退出（最多 3 秒）
void VideoPlayer::stop(bool isWait)
{
    qDebug() << "VideoPlayer::stop() called, thread running:" << this->isRunning();
    m_videoState.isPause = false;
    m_videoState.interrupted = true;
    m_videoState.quit = true;
    m_playerState = PlayerState::Stop;
    if (isWait) {
        bool finished = this->wait(3000);
        qDebug() << "VideoPlayer::stop() wait(3000) returned:" << finished
                 << "thread running:" << this->isRunning();
    }
}

PlayerState VideoPlayer::playerState() const
{
    return m_playerState;
}

// 当前播放位置（微秒），取 audio_clock 作为权威时钟
int64_t VideoPlayer::getCurrentPos()
{
    if (m_videoState.pFormatCtx == nullptr) return 0;
    if (m_videoState.videoStream == -1 && m_videoState.audioStream == -1) return 0;
    return (int64_t)m_videoState.audio_clock;
}

// 视频总时长（微秒），直接取自 AVFormatContext::duration
int64_t VideoPlayer::getDuration()
{
    if (m_videoState.pFormatCtx == nullptr) return 0;
    int64_t duration = m_videoState.pFormatCtx->duration;
    if (duration == AV_NOPTS_VALUE) return 0;
    return duration;
}

// 请求跳转：设置目标位置和标志位，由 run() 主循环检测并执行
void VideoPlayer::seekTo(int64_t pos)
{
    if (m_videoState.pFormatCtx == nullptr) return;  // 格式上下文未就绪，忽略
    m_videoState.seek_pos = pos;   // 目标位置（微秒）
    m_videoState.seek_req = 1;     // 发起 seek 请求
}

// =====================================================================
// QThread 线程入口 — 整个播放流程的编排者（解封装 + 协调各子线程）
//
// 这个函数运行在独立的 QThread 中，负责：
//   1. 初始化 FFmpeg / SDL
//   2. 打开网络流，创建解封装上下文
//   3. 打开音/视频解码器
//   4. 启动视频解码线程 + 音频 SDL 回调线程
//   5. 执行解封装主循环（av_read_frame → 包队列）
//   6. 退出时清理所有资源
// =====================================================================
void VideoPlayer::run()
{
    int audioStream = -1;
    AVCodecContext *pAudioCodecCtx = NULL;
    AVCodec *pAudioCodec = NULL;
    SDL_AudioSpec wanted_spec;       // 期望的音频参数
    SDL_AudioSpec spec;              // 实际得到的音频参数
    AVCodecContext *pCodecCtx;
    AVCodec *pCodec;
    AVPacket *packet;

    // ======= 阶段 1：初始化 FFmpeg 和 SDL =======
    qDebug() << "[run] phase 1: init FFmpeg/SDL";
    av_register_all();              // 注册所有 FFmpeg 组件（muxer/demuxer/编解码器/协议）
    avformat_network_init();        // 启用网络协议栈（http/https/tcp），不调这句打不开 HTTP URL
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER))
    {
        printf("Couldn't init SDL:%s\n", SDL_GetError());
        return;
    }
    qDebug() << "[run] phase 1 done";
    memset(&m_videoState, 0, sizeof(VideoState));   // 清零 VideoState
    m_videoState.codec_mutex = SDL_CreateMutex();   // 保护编解码器，防止 seek 竞态

    // ======= 阶段 2：打开网络流 =======
    qDebug() << "[run] phase 2: alloc context + set opts";
    AVFormatContext *pFormatCtx = avformat_alloc_context();
    // 注册中断回调：stop() 时 interrupted=1 → av_read_frame 从阻塞中返回
    pFormatCtx->interrupt_callback.callback = interrupt_cb;
    pFormatCtx->interrupt_callback.opaque = &m_videoState;

    AVDictionary *opts = NULL;
    // FFmpeg 4.0+ 安全机制：默认禁用所有网络协议，必须通过白名单显式放行
    av_dict_set(&opts, "protocol_whitelist", "file,http,https,tcp,tls,crypto", 0);
    av_dict_set(&opts, "timeout", "10000000", 0);          // 网络超时 10 秒（微秒）
    av_dict_set(&opts, "reconnect", "1", 0);               // 断线自动重连
    av_dict_set(&opts, "reconnect_streamed", "1", 0);      // 流式场景也重连
    av_dict_set(&opts, "reconnect_delay_max", "5", 0);     // 重连最大间隔 5 秒

    qDebug() << "[run] phase 2 done, opening url:" << m_url;
    // avformat_open_input：打开网络流，读取文件头，探测封装格式（MP4/FLV/MKV…）
    int ret = avformat_open_input(&pFormatCtx, m_url.toStdString().c_str(), NULL, &opts);
    qDebug() << "[run] avformat_open_input returned:" << ret;
    if (ret != 0)
    {
        char errbuf[256];
        av_strerror(ret, errbuf, sizeof(errbuf));           // 用 FFmpeg 错误码获取人类可读信息
        qDebug() << "can't open url:" << m_url << "\nerror:" << errbuf;
        av_dict_free(&opts);
        return;
    }
    av_dict_free(&opts);

    // avformat_find_stream_info：读取部分数据探测编码参数（分辨率/码率/帧率等）
    qDebug() << "[run] phase 3: find stream info";
    if (avformat_find_stream_info(pFormatCtx, NULL) < 0)
    {
        qDebug() << "Couldn't find stream information.";
        return;
    }
    qDebug() << "[run] phase 3 done";

    // ======= 阶段 4：查找音视频流索引 =======
    qDebug() << "[run] phase 4: find stream index";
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

    // ======= 阶段 4：打开视频解码器 + 创建视频解码线程 =======
    if (videoStream != -1)
    {
        pCodecCtx = pFormatCtx->streams[videoStream]->codec;   // 从流中获取解码器上下文
        pCodec = avcodec_find_decoder(pCodecCtx->codec_id);    // 根据 codec_id 查找解码器
        if (pCodec == NULL) { printf("Codec not found."); return; }
        if (avcodec_open2(pCodecCtx, pCodec, NULL) < 0) {     // 打开解码器（分配内部缓冲）
            printf("Could not open codec."); return;
        }
        m_videoState.video_st = pFormatCtx->streams[videoStream];
        m_videoState.pCodecCtx = pCodecCtx;
        // 初始化视频包队列
        m_videoState.videoq = new PacketQueue;
        packet_queue_init(m_videoState.videoq);

        // 启动策略：有音频 → 创建视频解码线程（音画同步模式）
        //          无音频 → 用 SDL 定时器按帧率驱动（纯视频模式）
        if (m_videoState.audioStream != -1) {
            m_videoState.video_tid = SDL_CreateThread(video_thread, "video_thread", &m_videoState);
        } else {
            double fps = av_q2d(m_videoState.video_st->r_frame_rate);   // 帧率
            double pts_diff = 1 / fps;                                   // 帧间隔（秒）
            SDL_TimerID timer_id = SDL_AddTimer(pts_diff * 1000, timer_callback, &m_videoState);
            if (timer_id == 0) {
                fprintf(stderr, "SDL_AddTimer Error: %s\n", SDL_GetError());
                return;
            }
        }
    }

    // ======= 阶段 5：打开音频解码器 + 设置 SDL 音频回调 =======
    if (audioStream != -1)
    {
        pAudioCodecCtx = pFormatCtx->streams[audioStream]->codec;
        pAudioCodec = avcodec_find_decoder(pAudioCodecCtx->codec_id);
        if (!pAudioCodec) { printf("Couldn't find decoder\n"); return; }
        avcodec_open2(pAudioCodecCtx, pAudioCodec, NULL);
        m_videoState.audio_st = pFormatCtx->streams[audioStream];
        m_videoState.pAudioCodecCtx = pAudioCodecCtx;

        // 配置 SDL 音频参数（采样率/格式/声道数/回调函数）
        SDL_LockAudio();
        wanted_spec.freq = pAudioCodecCtx->sample_rate;            // 采样率 44100/48000
        // FFmpeg 采样格式 → SDL 音频格式映射
        switch (pFormatCtx->streams[audioStream]->codec->sample_fmt)
        {
        case AV_SAMPLE_FMT_U8:  wanted_spec.format = AUDIO_S8;   break;   // 8位无符号
        case AV_SAMPLE_FMT_S16: wanted_spec.format = AUDIO_S16SYS; break; // 16位有符号
        default:                wanted_spec.format = AUDIO_S16SYS; break;
        };
        wanted_spec.channels = pAudioCodecCtx->channels;          // 声道数 1(单声道)/2(立体声)
        wanted_spec.silence = 0;
        wanted_spec.samples = SDL_AUDIO_BUFFER_SIZE;              // 每次回调取 1024 个样本
        wanted_spec.callback = audio_callback;                    // SDL 声卡回调函数
        wanted_spec.userdata = &m_videoState;                     // 传给回调的上下文指针

        // 打开音频设备（SDL 内部会创建独立的音频线程）
        m_videoState.audioID = SDL_OpenAudioDevice(NULL, 0, &wanted_spec, &spec, 0);
        if (m_videoState.audioID < 0) {
            printf("Couldn't open Audio: %s\n", SDL_GetError());
            return;
        }

        // 设置重采样输出格式（与 SDL 期望格式对齐）
        switch (pFormatCtx->streams[audioStream]->codec->sample_fmt)
        {
        case AV_SAMPLE_FMT_U8:  m_videoState.out_frame.format = AV_SAMPLE_FMT_U8;  break;
        case AV_SAMPLE_FMT_S16: m_videoState.out_frame.format = AV_SAMPLE_FMT_S16; break;
        default:                m_videoState.out_frame.format = AV_SAMPLE_FMT_S16; break;
        };
        m_videoState.out_frame.sample_rate = pAudioCodecCtx->sample_rate;
        m_videoState.out_frame.channel_layout =
                av_get_default_channel_layout(pAudioCodecCtx->channels);
        m_videoState.out_frame.channels = pAudioCodecCtx->channels;
        // 初始化音频包队列和临时帧
        m_videoState.audioq = new PacketQueue;
        packet_queue_init(m_videoState.audioq);
        m_videoState.audioFrame = av_frame_alloc();
        SDL_UnlockAudio();
        SDL_PauseAudioDevice(m_videoState.audioID, 0);    // 0 = 取消暂停，开始回调 audio_callback
    }

    // ======= 阶段 6：解封装主循环 — 读网络流 → 分流到音/视频队列 =======
    packet = (AVPacket *) malloc(sizeof(AVPacket));
    int DelayCount = 0;   // av_read_frame 连续失败计数器
    while(1)
    {
        if (m_videoState.quit) break;

        // --- Seek 处理 ---
        if (m_videoState.seek_req)
        {
            // ① 清空音视频包队列（唤醒所有阻塞在 packet_queue_get 的线程）
            if (m_videoState.videoStream != -1)
                packet_queue_flush(m_videoState.videoq);
            if (m_videoState.audioStream != -1)
                packet_queue_flush(m_videoState.audioq);
            // ② 跳转文件位置（AVSEEK_FLAG_BACKWARD：跳到最近的关键帧）
            av_seek_frame(pFormatCtx, -1,
                          m_videoState.seek_pos, AVSEEK_FLAG_BACKWARD);
            // ③ 清空解码器内部缓冲（残留的参考帧会干扰解码）
            // 加锁保护：解码线程可能正在使用 codec 上下文
            SDL_LockMutex(m_videoState.codec_mutex);
            if (m_videoState.videoStream != -1)
                avcodec_flush_buffers(m_videoState.pCodecCtx);
            if (m_videoState.audioStream != -1)
                avcodec_flush_buffers(m_videoState.pAudioCodecCtx);
            SDL_UnlockMutex(m_videoState.codec_mutex);
            // ④ 重置音视频时钟为目标位置 → 解码线程的同步等待会看到新时钟
            m_videoState.video_clock = (double)m_videoState.seek_pos;
            m_videoState.audio_clock = (double)m_videoState.seek_pos;
            m_videoState.seek_req = 0;
            m_videoState.seek_reset = 1;   // 通知解码线程：seek 发生了，旧包无效
        }

        // --- 背压控制：音/视频队列满了就暂停读网络，等解码线程消费 ---
        if (m_videoState.audioStream != -1 && m_videoState.audioq->size > MAX_AUDIO_SIZE) {
            SDL_Delay(10);
            continue;
        }
        if (m_videoState.videoStream != -1 && m_videoState.videoq->size > MAX_VIDEO_SIZE) {
            SDL_Delay(10);
            continue;
        }

        // --- 读一帧（av_read_frame 返回的是压缩包，不是原始帧）---
        if (av_read_frame(pFormatCtx, packet) < 0)
        {
            DelayCount++;
            if (DelayCount >= 300)          // 连续 300 次读空 → 流结束
            {
                m_videoState.readFinished = true;
                DelayCount = 0;
            }
            if (m_videoState.quit) break;
            SDL_Delay(10);
            continue;
        }

        // --- 分流：按 stream_index 把包放入对应队列 ---
        if (packet->stream_index == m_videoState.videoStream)
        {
            packet_queue_put(m_videoState.videoq, packet);     // 视频包 → videoq
        }
        else if (packet->stream_index == m_videoState.audioStream)
        {
            packet_queue_put(m_videoState.audioq, packet);     // 音频包 → audioq
        }
        else
        {
            av_free_packet(packet);     // 字幕或其他流直接丢弃
        }
    }

    // ======= 阶段 7：等待外部 stop() 信号 =======
    while (!m_videoState.quit)
    {
        SDL_Delay(100);
    }

    // ======= 阶段 8：清理资源 =======
    // 8.1 清空队列（CondBroadcast 唤醒所有阻塞线程，让它们退出）
    if (m_videoState.videoStream != -1)
        packet_queue_flush(m_videoState.videoq);
    if (m_videoState.audioStream != -1)
        packet_queue_flush(m_videoState.audioq);
    // 8.2 等待视频解码线程退出
    while (m_videoState.videoStream != -1 && !m_videoState.videoThreadFinished)
    {
        SDL_Delay(10);
    }
    // 8.3 关闭解码器
    if (audioStream != -1)
        avcodec_close(pAudioCodecCtx);
    if (videoStream != -1)
        avcodec_close(pCodecCtx);
    // 8.3b 销毁编解码器互斥锁
    SDL_DestroyMutex(m_videoState.codec_mutex);
    // 8.4 关闭解封装器（释放网络连接和内存）
    avformat_close_input(&pFormatCtx);
    // 8.5 关闭 SDL 音频设备
    if (m_videoState.audioStream != -1 && m_videoState.audioID != 0)
        SDL_CloseAudioDevice(m_videoState.audioID);
    // 注意：不调用 SDL_Quit() —— 全局函数，会影响同一进程内其他 VideoPlayer 实例

    m_videoState.readThreadFinished = true;
    m_playerState = PlayerState::Stop;
    qDebug() << "VideoPlayer::run() finished, thread exiting normally";
}

// =====================================================================
// 音频解码函数 — 由 audio_callback（SDL 音频线程）调用
//
// 流程：audioq 取包 → avcodec_decode_audio4 解码（AAC → PCM）
//       → swr_convert 重采样（适配 SDL 格式）→ 把 PCM 写入 audio_buf 返回
//
// 同时更新 audio_clock（微秒），作为音画同步的主时钟
// =====================================================================
int audio_decode_frame(VideoState *is, uint8_t *audio_buf, int buf_size)
{
    AVPacket pkt;
    uint8_t *audio_pkt_data = NULL;
    int audio_pkt_size = 0;
    int len1, data_size;
    AVCodecContext *aCodecCtx = is->pAudioCodecCtx;
    AVFrame *audioFrame = is->audioFrame;
    PacketQueue *audioq = is->audioq;
    AVFrame wanted_frame = is->out_frame;    // 期望的输出格式（S16/44100/立体声…）
    if (!aCodecCtx || !audioFrame || !audioq) return -1;
    struct SwrContext *swr_ctx = NULL;
    int convert_len;

    for (;;)
    {
        if (is->quit) return -1;
        if (is->isPause) return -1;              // 暂停时返回 -1，audio_callback 会用静音填充

        // ① 从音频包队列非阻塞取一个压缩包
        if (packet_queue_get(audioq, &pkt, 0) <= 0) return -1;
        audio_pkt_data = pkt.data;
        audio_pkt_size = pkt.size;

        // ② 一个压缩包可能包含多个音频帧，循环解码全部
        while (audio_pkt_size > 0)
        {
            if (is->quit) return -1;
            int got_picture;
            memset(audioFrame, 0, sizeof(AVFrame));

            // ③ 解码：AAC/MP3 压缩包 → PCM 原始音频样本（AVFrame）
            SDL_LockMutex(is->codec_mutex);
            int ret = avcodec_decode_audio4(aCodecCtx, audioFrame, &got_picture, &pkt);
            SDL_UnlockMutex(is->codec_mutex);
            if (ret < 0) {
                printf("Error in decoding audio frame.\n");
                exit(0);
            }

            // ④ 计算解码后的 PCM 数据大小（样本数 × 声道数 × 每样本字节数）
            switch (is->out_frame.format)
            {
            case AV_SAMPLE_FMT_U8:  data_size = audioFrame->nb_samples * is->out_frame.channels * 1; break;
            case AV_SAMPLE_FMT_S16: data_size = audioFrame->nb_samples * is->out_frame.channels * 2; break;
            default:                data_size = audioFrame->nb_samples * is->out_frame.channels * 2; break;
            }

            // ⑤ 更新音频时钟（微秒）— 音画同步的"主时钟"
            if (pkt.pts != AV_NOPTS_VALUE)
            {
                // 有 PTS：直接换算  PTS * time_base * 1000000 = 微秒
                is->audio_clock = pkt.pts * av_q2d(is->audio_st->time_base) * 1000000;
            }
            else
            {
                // 无 PTS：从 AVFrame 的 opaque 字段获取估计值
                is->audio_clock = (*(uint64_t *)audioFrame->opaque) *
                                  av_q2d(is->audio_st->time_base) * 1000000;
            }

            // ⑥ 重采样：FFmpeg 解码格式 → SDL 期望格式
            //    例如 AV_SAMPLE_FMT_FLTP (float planar) → AV_SAMPLE_FMT_S16 (interleaved)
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

            audio_pkt_size -= ret;               // 减去已解码的字节数
            if (audioFrame->nb_samples <= 0) continue;   // 空帧跳过
            av_free_packet(&pkt);
            return data_size;                    // 返回解码后的 PCM 数据大小
        }
        av_free_packet(&pkt);
    }
}

// =====================================================================
// 查找音视频流索引
// 遍历 AVFormatContext 的所有流，找到第一个视频流和第一个音频流的索引
// 兼容纯视频（无音频）、纯音频（无视频）两种场景
// =====================================================================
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

// =====================================================================
// SDL 音频回调 — SDL 音频线程在声卡需要数据时调用
//
// 这是"拉"模式：声卡主动要数据，播放器被动响应
// 每次回调需要在 len 字节内填满 PCM 数据，否则会产生爆音或卡顿
//
// 双缓冲设计：
//   audio_buf[]：FFmpeg 解码后的 PCM 环形缓冲区（全局）
//   audio_buf_index / audio_buf_size：读指针 / 当前有效数据量
//   SDL stream：声卡 DMA 缓冲区（每次回调的参数）
// =====================================================================
void audio_callback(void *userdata, Uint8 *stream, int len)
{
    VideoState *is = (VideoState *) userdata;
    int len1, audio_data_size;

    memset(stream, 0, len);           // 先填充静音
    if (is->isPause) return;          // 暂停时不填数据

    while (len > 0)                    // 直到填满 SDL 要求的 len 字节
    {
        // 缓冲区被吃完了，现场解码新数据
        if (is->audio_buf_index >= is->audio_buf_size) {
            audio_data_size = audio_decode_frame(is, is->audio_buf, sizeof(is->audio_buf));
            if (audio_data_size < 0) {
                // 解码失败（队列空/暂停/退出），用静音填充
                is->audio_buf_size = 1024;
                memset(is->audio_buf, 0, is->audio_buf_size);
            } else {
                is->audio_buf_size = audio_data_size;
            }
            is->audio_buf_index = 0;   // 重置读指针
        }

        len1 = is->audio_buf_size - is->audio_buf_index;   // 缓冲区剩余数据量
        if (len1 > len) len1 = len;                         // 不超过声卡要的量
        memset(stream, 0, len1);
        // SDL_MixAudioFormat：混合音频数据到 stream（支持多路混音）
        SDL_MixAudioFormat(stream, (uint8_t *) is->audio_buf + is->audio_buf_index,
                           AUDIO_S16SYS, len1, 100);        // 100 = 最大音量
        len -= len1;
        stream += len1;
        is->audio_buf_index += len1;
    }
}

// =====================================================================
// SDL 定时器回调 — 仅无音频流时使用
//
// 当视频文件没有音频轨道时，没有 audio_callback 来驱动播放进度，
// 必须用定时器按帧率周期性地解码并显示视频帧。
//
// 与 video_thread 的逻辑基本一致，区别：
//   - video_thread 是独立线程，持续循环
//   - timer_callback 是 SDL 定时器回调，按帧间隔触发
// =====================================================================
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

    // 每次回调都重新分配 YUV/RGB 帧和转换上下文（区别于 video_thread 复用）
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
        // 非阻塞取包
        if (packet_queue_get(is->videoq, packet, 0) <= 0)
        {
            if (is->readFinished && is->audioq->nb_packets == 0)
                break;                       // 播完了
            else
            {
                SDL_Delay(1);                // 没包可解，等一下
                continue;
            }
        }

        // 同步等待（如果也有音频流且音频队列有数据）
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

        // 解码
        SDL_LockMutex(is->codec_mutex);
        ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
        SDL_UnlockMutex(is->codec_mutex);
        if (ret < 0) {
            av_log(NULL, AV_LOG_ERROR, "Error decoding video frame\n");
            break;
        }

        // 解码成功 → 转换 → 发送给 UI
        if (got_picture) {
            video_pts = pFrame->pts = pFrame->best_effort_timestamp;
            video_pts *= 1000000 * av_q2d(is->video_st->time_base);
            video_pts = synchronize_video(is, pFrame, video_pts);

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
    } while (0);   // do{...}while(0)：仅执行一次，但可以 break 进行错误处理

    av_free(pFrame);
    av_free(pFrameRGB);
    av_free(out_buffer_rgb);
    return interval;   // 返回 interval 表示保持定时周期不变
}
