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
