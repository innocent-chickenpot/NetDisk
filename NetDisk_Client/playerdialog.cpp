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
