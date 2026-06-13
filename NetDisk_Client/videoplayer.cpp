#include "videoplayer.h"
#include <QCoreApplication>
#include <QDebug>

// 前向声明
static void audio_callback(void *userdata, Uint8 *stream, int len);
static int audio_decode_frame(VideoState *is, uint8_t *audio_buf, int buf_size);
static int find_stream_index(AVFormatContext *pformat_ctx, int *video_stream, int *audio_stream);
static Uint32 timer_callback(Uint32 interval, void *param);
static double synchronize_video(VideoState *is, AVFrame *src_frame, double pts);
static int video_thread(void *arg);

static int interrupt_cb(void *opaque) {
    VideoState *is = (VideoState *)opaque;
    if (is->interrupted) {
        qDebug() << "interrupt_cb: returning 1 (interrupt!)";
        return 1;
    }
    return 0;
}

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
        if (is->seek_reset) {
            video_pts = 0;
            is->seek_reset = 0;
        }
        if (is->audioStream != -1) {
            while(1)
            {
                if (is->quit) break;
                if (is->seek_reset) {
                    video_pts = 0;
                    break;
                }
                audio_pts = is->audio_clock;
                if (video_pts <= audio_pts) break;
                SDL_Delay(5);
            }
            if (is->quit) break;
        }
        if (is->seek_reset) {
            av_free_packet(packet);
            continue;
        }
        ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
        if (ret < 0) {
            av_log(NULL, AV_LOG_ERROR, "Error decoding video frame\n");
            break;
        }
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

void VideoPlayer::seekTo(int64_t pos)
{
    m_videoState.seek_pos = pos;
    m_videoState.seek_req = 1;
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
    pFormatCtx->interrupt_callback.callback = interrupt_cb;
    pFormatCtx->interrupt_callback.opaque = &m_videoState;
    AVDictionary *opts = NULL;
    // FFmpeg 4.0+ 安全机制：必须显式放行网络协议，否则无法打开 HTTP URL
    av_dict_set(&opts, "protocol_whitelist", "file,http,https,tcp,tls,crypto", 0);
    av_dict_set(&opts, "timeout", "10000000", 0);  // 10秒超时（微秒）
    av_dict_set(&opts, "reconnect", "1", 0);
    av_dict_set(&opts, "reconnect_streamed", "1", 0);
    av_dict_set(&opts, "reconnect_delay_max", "5", 0);

    qDebug() << "VideoPlayer: opening" << m_url;
    int ret = avformat_open_input(&pFormatCtx, m_url.toStdString().c_str(), NULL, &opts);
    if (ret != 0)
    {
        char errbuf[256];
        av_strerror(ret, errbuf, sizeof(errbuf));
        qDebug() << "can't open url:" << m_url << "\nerror:" << errbuf;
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
        if (m_videoState.quit) {
            qDebug() << "run() main loop: quit=true, breaking";
            break;
        }
        if (m_videoState.seek_req)
        {
            if (m_videoState.videoStream != -1)
                packet_queue_flush(m_videoState.videoq);
            if (m_videoState.audioStream != -1)
                packet_queue_flush(m_videoState.audioq);
            av_seek_frame(pFormatCtx, -1,
                          m_videoState.seek_pos, AVSEEK_FLAG_BACKWARD);
            if (m_videoState.videoStream != -1)
                avcodec_flush_buffers(m_videoState.pCodecCtx);
            if (m_videoState.audioStream != -1)
                avcodec_flush_buffers(m_videoState.pAudioCodecCtx);
            m_videoState.video_clock = (double)m_videoState.seek_pos;
            m_videoState.audio_clock = (double)m_videoState.seek_pos;
            m_videoState.seek_req = 0;
            m_videoState.seek_reset = 1;
        }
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

    if (m_videoState.audioStream != -1 && m_videoState.audioID != 0)
        SDL_CloseAudioDevice(m_videoState.audioID);

    m_videoState.readThreadFinished = true;
    m_playerState = PlayerState::Stop;
    qDebug() << "VideoPlayer::run() finished, thread exiting normally";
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
    } while (0);
    av_free(pFrame);
    av_free(pFrameRGB);
    av_free(out_buffer_rgb);
    return interval;
}
