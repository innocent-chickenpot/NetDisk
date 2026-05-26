#ifndef CLOGIC_H
#define CLOGIC_H

#include"TCPKernel.h"


class CLogic
{
public:
    CLogic( TcpKernel* pkernel )
    {
        m_pKernel = pkernel;
        m_sql = pkernel->m_sql;
        m_tcp = pkernel->m_tcp;
    }
public:
    //设置协议映射
    void setNetPackMap();
    /************** 发送数据*********************/
    void SendData( sock_fd clientfd, char*szbuf, int nlen )
    {
        m_pKernel->SendData( clientfd ,szbuf , nlen );
    }
    /************** 网络处理 *********************/
    //处理注册请求
    void dealRegisterRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理登录请求
    void dealLoginRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理上传文件请求
    void dealUploadFileRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理上传文件块请求
    void dealFileContentRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理获取文件信息请求
    void dealGetFileInfoRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理下载文件请求
    void dealDownloadFileRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理下载文件夹请求
    void dealDownloadFolderRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理下载文件头回复
    void dealFileHeaderRs(sock_fd clientfd, char*szbuf, int nlen);
    //处理下载文件内容回复
    void dealFileContentRs(sock_fd clientfd, char*szbuf, int nlen);
    //处理添加文件夹请求
    void dealAddFolderRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理分享文件请求
    void dealShareFileRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理获取个人分享的所有文件信息的请求
    void dealMyShareRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理获取分享的请求
    void dealGetShareRq(sock_fd clientfd, char*szbuf, int nlen);
    //插入信息到 用户文件关系表
    void GetShareByFile( int userid, int fileid , string dir , string name , string time );
    void GetShareByFolder( int userid , int fileid , string dir , string name ,
     string time , int fromuserid , string fromdir );
    //处理删除文件请求
    void dealDeleteFileRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理修改名字的请求
    void dealChangeNameRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理断点续传的请求（下载）
    void dealContinueDownloadRq(sock_fd clientfd, char*szbuf, int nlen);
    //处理断点续传的请求（上传）
    void dealContinueUploadRq(sock_fd clientfd, char*szbuf, int nlen);
    /******************************************/
    //分享一个文件
    void ShareItem(int userid, int fileid, string dir, string time, int link);
    //下载文件
    void downloadFile( int userid , int& timestamp , sock_fd clientfd , list<string> & lstRes);
    //下载文件夹
    void downloadFolder( int userid ,int& timestamp , sock_fd clientfd, list<string> &lstRes );
    //删除每一项
    void DeleteOneItem( int userid , int fileid , string dir );
    //删除文件
    void DeleteFile( int userid , int fileid , string dir , string path );
    //删除文件夹
    void DeleteFolder( int userid , int fileid , string dir , string name );

    int getNumber();
private:
    TcpKernel* m_pKernel;
    CMysql * m_sql;
    Block_Epoll_Net * m_tcp;
    //用户身份结构
    MyMap<int, UserInfo*> m_mapIDToUserInfo;
    // key userid*1000000000 + timestamp value 文件信息
    MyMap<int64_t, FileInfo*> m_mapTimestampToFileInfo;
};

#endif // CLOGIC_H
