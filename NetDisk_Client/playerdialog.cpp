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
