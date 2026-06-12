#include "playerdialog.h"
#include "ui_playerdialog.h"
#include<QPixmap>
#define _DEF_PATH "D:/Study/Qtcode/build-RadioPlayerDemo-Desktop_Qt_5_12_11_MinGW_32_bit-Debug/debug/素材/101.mp4"
PlayerDialog::PlayerDialog(QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::PlayerDialog)
{
    ui->setupUi(this);

    m_isSeeking = false;
    m_player = new VideoPlayer;
    connect(m_player,SIGNAL(SIG_setImage(QImage)),
            this,SLOT(slot_setImage(QImage)));

    m_timer.setInterval(200);
    connect(&m_timer, SIGNAL(timeout()), this, SLOT(slot_updateProgress()));

    connect(ui->slider_videoProcess, SIGNAL(sliderPressed()), this, SLOT(slot_sliderPressed()));
    connect(ui->slider_videoProcess, SIGNAL(sliderMoved(int)), this, SLOT(slot_sliderMoved(int)));
    connect(ui->slider_videoProcess, SIGNAL(sliderReleased()), this, SLOT(slot_sliderReleased()));

    slot_PlayerStateChanged(PlayerState::Stop);
}

PlayerDialog::~PlayerDialog()
{
    delete ui;
    delete m_player;
}

#include<QFileDialog>
#include<QMessageBox>
//打开文件


void PlayerDialog::slot_setImage(QImage img)
{
    qDebug()<<__func__;
    QPixmap pixmap = QPixmap::fromImage(img.scaled(ui->lb_show->size()
     ,Qt::KeepAspectRatio));
    ui->lb_show->setPixmap(pixmap);
}


void PlayerDialog::on_pb_start_clicked()
{
    //开始播放 -> 一段时间内 获取图片
//    m_player->start();

    //首先 要先关闭 判断 当前的状态 stop
    if( m_player->playerState() != PlayerState::Stop ){
        m_player->stop( true );
    }
    // 打开浏览选择文件
    QString path = QFileDialog::getOpenFileName( this, "打开文件", "./");
    //判断
    if( path.isEmpty() ) return;

    //设置 m_play fileName
    m_player->setFileName( path );

    slot_PlayerStateChanged(PlayerState::Playing);
}

void PlayerDialog::on_pb_resume_clicked()
{
    if( m_player->playerState() != PlayerState::Pause ) return;
    m_player->play();

    //切换
    ui->pb_resume->hide();
    ui->pb_pause->show();
}

void PlayerDialog::on_pb_pause_clicked()
{
    if( m_player->playerState() != PlayerState::Playing ) return;
    m_player->pause();

    //切换
    ui->pb_resume->show();
    ui->pb_pause->hide();
}

void PlayerDialog::on_pb_stop_clicked()
{
    m_player->stop(true);
    slot_PlayerStateChanged(PlayerState::Stop);
}


void PlayerDialog::slot_PlayerStateChanged(int state)
{
    switch( state )
    {
    case PlayerState::Stop:
        qDebug()<< "VideoPlayer::Stop";
        m_timer.stop();
        ui->slider_videoProcess->setValue(0);
        ui->lb_totalTime->setText("00:00:00");
        ui->lb_curTime->setText("00:00:00");
        ui->pb_pause->hide();
        ui->pb_resume->show();
//    {
//        QImage img;
//        img.fill( Qt::black);
//        slot_setImage( img );
//    }
        this->update();
        isStop = true;
        break;
    case PlayerState::Playing:
        qDebug()<< "VideoPlayer::Playing";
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



