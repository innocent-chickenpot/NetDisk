#ifndef MAINDIALOG_H
#define MAINDIALOG_H

#include <QDialog>
#include <QCloseEvent>
#include <QMenu>
#include <QAction>
#include "common.h"
#include "mytablewidgetitem.h"
QT_BEGIN_NAMESPACE
namespace Ui { class MainDialog; }
QT_END_NAMESPACE

class MainDialog : public QDialog
{
    Q_OBJECT
signals:
    void SIG_close();

    //修改什么名字
    void SIG_changeName(QString newName);
    //什么绝对路径的文件，就上传到什么目录下
    void SIG_uploadFile(QString path , QString dir);
    //什么绝对路径的文件夹，就上传到什么目录下
    void SIG_uploadFolder(QString path , QString dir );
    //什么文件id, 什么目录下的文件 下载
    void SIG_downloadFile( int fileid , QString dir);
    //什么文件id, 什么目录下的文件夹 下载
    void SIG_downloadFolder( int fileid , QString dir);
    //什么路径下创建什么名字的文件夹
    void SIG_addFolder( QString name , QString dir );
    //双击文件夹之后发送信号，更新文件列表
    void SIG_changeDir(QString);
    //分享 什么目录下面的文件列表
    void SIG_shareFile( QVector<int> fileidArray , QString dir);
    //删除什么目录下的一系列文件&文件夹
    void SIG_deleteFile(  QVector<int> fileidArray  , QString dir);
    //获取什么分享码的文件，添加到什么目录
    void SIG_getShareByLink(int code,QString dir );

    //设置上传暂停 0 开始 1 暂停
    void SIG_setUploadPause( int timestamp , int isPause );
    //设置下载暂停 0 开始 1 暂停
    void SIG_setDownloadPause( int timestamp , int isPause );
    //播放视频(在线流式)
    void SIG_playVideo( int fileid , QString dir , QString fileName, QString md5);
public:
    MainDialog(QWidget *parent = nullptr);
    ~MainDialog();

    void closeEvent(QCloseEvent* event);
private slots:
    void on_pb_file_clicked();

    void on_pb_transmit_clicked();

    void on_pb_share_clicked();

    void on_pb_addFile_clicked();
    void on_table_file_cellClicked(int row, int column);

    void on_table_file_customContextMenuRequested(const QPoint &pos);

    void on_table_file_cellDoubleClicked(int row, int column);

    void on_pb_prev_clicked();

    void on_table_upload_cellClicked(int row, int column);

    void on_table_download_cellClicked(int row, int column);

    void on_pb_name_clicked();

public slots:
    void slot_addFolder(bool flag);
    void slot_uploadFile(bool flag);
    void slot_uploadFolder(bool flag);
    void slot_downloadFile(bool flag);
    void slot_shareFile(bool flag);
    void slot_deleteFile(bool flag);
    void slot_storeFile(bool flag);
    void slot_getShare(bool flag);
    void slot_playVideo(bool flag);

    void slot_uploadPause(bool flag);
    void slot_uploadResume(bool flag);
    void slot_uploadAllPause(bool flag);
    void slot_uploadAllResume(bool flag);
    void slot_downloadPause(bool flag);
    void slot_downloadResume(bool flag);
    void slot_downloadAllPause(bool flag);
    void slot_downloadAllResume(bool flag);

    //设置个人信息
    void slot_setInfo(QString name);
    //将文件信息插入到上传中的控件上
    void slot_insertUploadFile(FileInfo& info);
    void slot_insertDownloadFile(FileInfo &info);
    void slot_insertShareFileInfo( QString name, int size , QString time, int shareLink );
    //文件上传完成
    void slot_insertUploadFileComplete(FileInfo& info);
    void slot_updateUploadFileProgress( int timestamp,int pos);
    void slot_deleteUploadFileByRow(int row);
    //文件下载完成
    void slot_insertDownloadFileComplete(FileInfo& info);
    void slot_updateDownloadFileProgress( int timestamp,int pos);
    void slot_deleteDownloadFileByRow(int row);
    void slot_openPath(bool flag);
    //获取文件信息
    void slot_insertFileInfo(FileInfo &info);
    //清空文件列表
    void slot_deleteAllFileInfo();
    //清空分享列表
    void slot_deleteAllShareInfo();
    //根据时间戳获取下载文件信息
    bool slot_getDownloadFileInfoByTimestamp(int timestamp,FileInfo& info );
    //根据时间戳获取上传文件信息
    bool slot_getUploadFileInfoByTimestamp(int timestamp,FileInfo& info);
private:
    Ui::MainDialog *ui;
    QMenu m_menuAddFile;  //菜单对象
    QMenu m_menuFileInfo; //文件信息菜单
    QMenu m_menuUpload;   //上传中菜单
    QMenu m_menuDownload; //下载中菜单
};
#endif // MAINDIALOG_H


//点击x--》执行关闭事件--->弹窗询问---》 发送关闭信号 核心类接受 然后回收资源
