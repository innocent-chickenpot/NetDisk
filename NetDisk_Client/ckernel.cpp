#include "ckernel.h"
#include <QDebug>
#include<QCoreApplication>
#include<QFileInfo>
#include"TcpClientMediator.h"
#include"TcpServerMediator.h"
#include<QMessageBox>
#include <QSettings>
#include "playerdialog.h"
#include "videoplayer.h"
#include "streambuffer.h"
#include "playcontext.h"

//宏定义协议映射表，方便阅读
#define NetMap(a) m_netPackMAP [a - _DEF_PACK_BASE]

CKernel::CKernel(QObject *parent) : QObject(parent),m_id(0),m_curDir("/")
  ,m_quit(false)
{
    //最开始的时候加载配置文件
    loadIniFile();
    //协议映射组初始化
    setNetPackMap();
    //设置下载默认路径
    setSystemPath();

    m_tcpClient = new TcpClientMediator;
    connect(m_tcpClient,SIGNAL(SIG_ReadyData(uint,char*,int))
            ,this,SLOT(slot_dealClientData( uint,char*,int )));

    //客户端连接真实地址
    m_tcpClient->OpenNet(m_ip.toStdString().c_str(),
                         m_port.toInt());

    //让窗口归核心类管理
    m_mainDialog = new MainDialog;

    connect(m_mainDialog,SIGNAL(SIG_changeName(QString)),
            this,SLOT(slot_changeName(QString)));

    connect(m_mainDialog,SIGNAL(SIG_close()),
            this,SLOT(slot_destory()));
    //m_mainDialog->show();

    //绑定上传文件的信号和槽
    connect(m_mainDialog,SIGNAL(SIG_uploadFile(QString,QString)),
            this,SLOT(slot_uploadFile(QString,QString)));

    //绑定上传文件夹的信号和槽
    connect(m_mainDialog,SIGNAL(SIG_uploadFolder(QString,QString)),
            this,SLOT(slot_uploadFolder(QString,QString)));

    m_loginDialog = new LoginDialog;
    connect(m_loginDialog, SIGNAL(SIG_registerRq(QString,QString,QString)),
            this, SLOT(slot_registerRq(QString,QString,QString)));

    connect(m_loginDialog, SIGNAL(SIG_loginRq(QString,QString)),
            this, SLOT(slot_loginRq(QString,QString)));

    connect(this,SIGNAL(SIG_updateUploadFileProgress( int ,int )),
            m_mainDialog,SLOT(slot_updateUploadFileProgress( int ,int )));

    m_loginDialog->show();
    connect( m_mainDialog , SIGNAL(SIG_downloadFile(int,QString)) ,
             this ,SLOT(slot_downloadFile(int,QString)) );

    connect( m_mainDialog , SIGNAL(SIG_downloadFolder(int,QString)) ,
             this ,SLOT(slot_downloadFolder(int,QString)) );
    connect(this,SIGNAL(SIG_updateDownloadFileProgress( int ,int )),
            m_mainDialog,SLOT(slot_updateDownloadFileProgress( int ,int )));

    connect( m_mainDialog , SIGNAL(SIG_addFolder(QString,QString)) ,
             this ,SLOT(slot_addFolder(QString,QString)) );
    connect(m_mainDialog,SIGNAL(SIG_changeDir(QString)),
            this,SLOT( slot_changeDir(QString)));
    connect(m_mainDialog,SIGNAL(SIG_shareFile( QVector<int>, QString )),
            this,SLOT(slot_shareFile( QVector<int>, QString)));
    connect(m_mainDialog,SIGNAL(SIG_getShareByLink(int ,QString )),
            this,SLOT(slot_getShareByLink(int ,QString )));
    connect(m_mainDialog,SIGNAL(SIG_deleteFile( QVector<int>, QString )),
            this,SLOT(slot_deleteFile( QVector<int>, QString)));

    connect( m_mainDialog , SIGNAL(SIG_setUploadPause(int,int)) ,
             this ,SLOT(slot_setUploadPause(int,int)) );
    connect( m_mainDialog , SIGNAL(SIG_setDownloadPause(int,int)) ,
             this ,SLOT(slot_setDownloadPause(int,int)) );

    connect(m_mainDialog, SIGNAL(SIG_playVideo(int,QString)),
            this, SLOT(slot_playVideo(int,QString)));

#ifdef USE_SERVER
    m_tcpServer = new TcpServerMediator;
    connect(m_tcpServer,SIGNAL(SIG_ReadyData(uint,char*,int))
            ,this,SLOT(slot_dealServerData( uint,char*,int ) )   );
    m_tcpServer->OpenNet();
#endif



     #ifdef USE_SERVER
    //TODO：测试，对服务器发送数据
    char strBuf[100] = "hello server";
    int len = strlen("hello server") + 1;
    m_tcpClient->SendData(0,strBuf,len);//客户端一定发给服务器的，套接字参数随意
    STRU_LOGIN_RQ rq;
     m_tcpClient->SendData(0,(char*)&rq,sizeof(rq));
    #endif


}



//如果是桥接方式 换地方ip会改变，我们可以将ip和端口号写到一个配置文件里，然后运行程序之后，
//可以从配置文件取p和端口号，就不需要程序重新编译了

//配置文件 .ini  什么位置？  exe同级目录
//思路：根据目录 看文件是否存在 存在就加载，不存在就创建并且写入默认值
//格式
//[组名]
//key=value

//例如
//[net]
//ip=192.168.5.198
//port=8888

//配置文件
void CKernel::loadIniFile()
{
     //默认值
    m_ip = "0";
    m_port = "8003";

    //获取exe 目录  D:/build-debug
      QString path = QCoreApplication::applicationDirPath() + "/config.ini";
      qDebug() << "程序读取的ini文件路径：" << path; // 加这行
    //根据目录
    //看文件是否存在 存在就加载，不存在就创建并且写入默认值
    QFileInfo info(path);
    if(info.exists() ){
       //存在
       QSettings setting(path,QSettings::IniFormat);
       //打开组
       setting.beginGroup("net");
       //读取
       QVariant strIP = setting.value("ip","");;
       QVariant strPort = setting.value("port","");
       if(!strIP.toString().isEmpty()) m_ip= strIP.toString();
       if(!strPort.toString().isEmpty()) m_port = strPort.toString();
       //关闭组
       setting.endGroup();
    }else{
       //不存在
       QSettings setting(path,QSettings::IniFormat ); //没有会创建
       //打开组
       setting.beginGroup("net");
       //设置key value
       setting.setValue("ip",m_ip);
       setting.setValue("port",m_port);
       //关闭组
       setting.endGroup();
    }
    qDebug()<<"ip:"<<m_ip<<" port:"<<m_port;
}

void CKernel::setNetPackMap()
{
    //给协议映射数组初始化
    memset(m_netPackMAP,0,sizeof(PFUN)*_DEF_PACK_COUNT);

    //协议映射表 key 协议头偏移量 value 函数指针
    //通过协议头 找到 对应处理函数
    NetMap(_DEF_PACK_LOGIN_RS)         = &CKernel::slot_dealLoginRs;
    NetMap(_DEF_PACK_REGISTER_RS)      = &CKernel::slot_dealRegisterRs;
    NetMap(_DEF_PACK_UPLOAD_FILE_RS)   = &CKernel::slot_dealUploadFileRs;
    NetMap(_DEF_PACK_FILE_CONTENT_RS)  = &CKernel::slot_dealFileContentRs;
    NetMap(_DEF_PACK_GET_FILE_INFO_RS) = &CKernel::slot_dealGetFileInfoRs;
    NetMap(_DEF_PACK_FILE_HEADER_RQ)   = &CKernel::slot_dealFileHeaderRq;
    NetMap(_DEF_PACK_FILE_CONTENT_RQ)  = &CKernel::slot_dealFileContentRq;
    NetMap(_DEF_PACK_ADD_FOLDER_RS)    = &CKernel::slot_dealAddFolderRs;
    NetMap(_DEF_PACK_QUICK_UPLOAD_RS)  = &CKernel::slot_dealQuickUploadRs;
    NetMap(_DEF_PACK_SHARE_FILE_RS)    = &CKernel::slot_dealShareFileRs;
    NetMap(_DEF_PACK_MY_SHARE_RS)      = &CKernel::slot_dealMyShareRs;
    NetMap(_DEF_PACK_GET_SHARE_RS)     = &CKernel::slot_dealGetShareRs;
    NetMap(_DEF_PACK_FOLDER_HEADER_RQ) = &CKernel::slot_dealFolderHeadRq;
    NetMap(_DEF_PACK_DELETE_FILE_RS)   = &CKernel::slot_dealDeleteFileRs;
    NetMap(_DEF_PACK_CHANGE_NAME_RS)   = &CKernel::slot_dealChangeNameRs;
    NetMap(_DEF_PACK_CONTINUE_UPLOAD_RS)   = &CKernel::slot_dealContinueUploadRs;
}

//系统路径组成 :  exe 同级   ./NetDisk
#include<QDir>
void CKernel::setSystemPath()
{
    QString path = QCoreApplication::applicationDirPath() +"/NetDisk";

    QDir dir;
    //没有文件夹 创建
    if( !dir.exists( path ) ){
        dir.mkdir( path );  //只能创建一层
    }
    //默认路径
    m_sysPath = path;
}
void CKernel::SendData(char *buf, int len)
{
    m_tcpClient->SendData(0,buf,len);
}


#define MD5_KEY "1234"
//password_1234
#include "md5.h"
//生成MD5函数
static std::string getMD5 (QString val) //static 函数 当前文件可用
{
    QString str = QString("%1_%2").arg(val).arg(MD5_KEY);
    MD5 md( str.toStdString() );
    qDebug() << str << "md5: " << md.toString().c_str();
    return md.toString();
}


#include<QTextCodec>
// QString -> char* gb2312
void Utf8ToGB2312( char* gbbuf , int nlen ,QString& utf8)
{
    //转码的对象
    QTextCodec * gb2312code = QTextCodec::codecForName( "gb2312");
    //QByteArray char 类型数组的封装类 里面有很多关于转码 和 写IO的操作
    QByteArray ba = gb2312code->fromUnicode( utf8 );// Unicode -> 转码对象的字符集

    strcpy_s ( gbbuf , nlen , ba.data() );
}

//生成文件的MD5函数
static std::string getFileMD5( QString path)
{
    //打开文件，读取文件内容，读到md5类 生成md5
    FILE* pFile = nullptr;
    //fopen 如果有中文 支持ANSI 编码 使用ascii码
    //path 里面是 utf8( qt默认的 )编码
    char buf[1000] = "";
    Utf8ToGB2312( buf , 1000 , path );
    pFile = fopen( buf , "rb" ); //二进制只读
    if( !pFile ){
        qDebug() << "file md5 open fail";
        return string();
    }
    int len = 0;
    MD5 md;
    do{
        //缓冲区 , 一次读多少 , 读多少次 , 文件指针  返回值读成功次数
        len = fread( buf , 1 , 1000 , pFile );
        md.update( buf , len ); //不断拼接，不断更新MD5

        //为了避免阻塞窗口线程, 影响事件循环 , 加入下面的处理 将信号取出并执行
        QCoreApplication::processEvents( QEventLoop::AllEvents , 100 );
    }while( len > 0 );
    fclose( pFile );

    qDebug() << "file md5:" << md.toString().c_str();
    return md.toString();
}
//回收资源
void CKernel::slot_destory()
{
    m_quit = true;
    qDebug()<<__func__;
    m_tcpClient->CloseNet();
    delete m_tcpClient;

    delete m_mainDialog;
    delete m_loginDialog;
}

//注册请求
void CKernel::slot_registerRq(QString tel, QString password, QString name)
{
    STRU_REGISTER_RQ rq;
    strcpy( rq.tel , tel.toStdString().c_str() );

    //strcpy( rq.password , password.toStdString().c_str() );
    strcpy(rq.password,getMD5( password ).c_str());
    //ea135e06cd37ab7e304e1dc440c93ea2
    //"1_1234" md5:  ea135e06cd37ab7e304e1dc440c93ea2

    //兼容中文
    std::string strName = name.toUtf8().toStdString();
    strcpy( rq.name , strName.c_str() );

    SendData( (char*)&rq , sizeof(rq) );
}

//登录请求
void CKernel::slot_loginRq(QString tel, QString password)
{
    STRU_LOGIN_RQ rq;
    strcpy( rq.tel , tel.toStdString().c_str() );
    //strcpy( rq.password , password.toStdString().c_str() );
    strcpy(rq.password,getMD5( password ).c_str());

    SendData( (char*)&rq , sizeof(rq) );
}
#include<QFileInfo>
#include<QDateTime>
//上传文件槽函数
void CKernel::slot_uploadFile(QString path, QString dir)
{
    QFileInfo qFileInfo(path);

    //文件信息存储
    FileInfo info;
    info.absolutePath = path;
    info.dir = dir;
    info.md5 = QString::fromStdString(getFileMD5(path));
    info.name = qFileInfo.fileName();
    info.size = qFileInfo.size();
    info.time = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");
    info.type = "file";

    char buf[1000] = "";
    Utf8ToGB2312(buf,1000,path);
    info.pFile = fopen(buf,"rb");
    if(!info.pFile )
    {
        qDebug()<< "file open fail";
        return;
    }

    int timestamp = QDateTime::currentDateTime().toString("hhmmsszzz").toInt();
    // bug修复 反复检测时间戳是否存在
    while (m_mapTimestampToFileInfo.count(timestamp) > 0)
    {
        timestamp++;
    }

    info.timestamp = timestamp;
    qDebug() << "timestamp:"<< timestamp ;
    //存储到map里面 key 时间戳 value 文件信息
    m_mapTimestampToFileInfo[ timestamp ] = info;

    //发送文件上传请求
    STRU_UPLOAD_FILE_RQ rq;
    // 兼容中文
    std::string strDir = dir.toStdString();
    strcpy( rq.dir , strDir.c_str() );
    // 兼容中文
    std::string strName = info.name.toStdString();
    strcpy( rq.fileName , strName.c_str() );

    strcpy(rq.fileType, "file");

    strcpy( rq.md5 , info.md5.toStdString().c_str() );

    rq.size = info.size;
    strcpy( rq.time , info.time.toStdString().c_str() );
    rq.timestamp = timestamp;
    rq.userid = m_id;
    SendData((char*)&rq,sizeof(rq));
    qDebug()<<"dir: "<<rq.dir;
}
//什么绝对路径的文件夹，就上传到什么目录下
void CKernel::slot_uploadFolder(QString path, QString dir)
{
    qDebug()<<__func__;
     QFileInfo info( path ); // 用于获取文件名字
     QDir dr(path);
     //当前文件夹的处理 addFolder c:/项目 下面 是有 /0314/ /0527/ 1.txt 上传到/05/
     //qDebug() <<"folder:" << info.fileName() <<" dir:" << dir;
     slot_addFolder( info.fileName() , dir );
     //获取文件夹下面一层 所有文件的路径(文件信息)
     QFileInfoList lst = dr.entryInfoList(); //获取路径下所有文件的文件信息列表
     // 遍历所有文件
     QString newDir = dir + info.fileName() + "/";
     for( int i = 0 ; i < lst.size() ; ++i )
     {
         QFileInfo file = lst.at( i );
         //如果是 . 继续
         if( file.fileName() == "." ) continue;
         //如果是 .. 继续
         if( file.fileName() == ".." ) continue;
         //如果是文件 uploadFile -> 路径 文件信息的绝对路径 传到什么目录 /05/项目
         if( file.isFile() )
         {
             //qDebug() <<"file:" << file.absoluteFilePath() <<" dir:" << newDir;
             slot_uploadFile( file.absoluteFilePath(), newDir); // 1.txt -> /05/项目
         }
         //如果是文件夹 slot_uploadFolder 递归
         if( file.isDir() )
         {
             slot_uploadFolder( file.absoluteFilePath() , newDir );
         }
     }
}

void CKernel::slot_getCurDirFileList()
{
    qDebug()<<__func__;
    //向服务器发送获取当前目录文件列表请求
    STRU_GET_FILE_INFO_RQ rq;
    rq.userid = m_id;
    //让目录兼容中文
    std::string strDir = m_curDir.toStdString();
    strcpy(rq.dir,strDir.c_str());

    SendData((char*)&rq,sizeof(rq));
}
//什么文件id, 什么目录下的文件 下载
void CKernel::slot_downloadFile(int fileid, QString dir)
{
    qDebug()<<"CKernel:"<<__func__;
    //写请求
    STRU_DOWNLOAD_FILE_RQ rq;
    //兼容中文
    std::string strDir = dir.toStdString();
    strcpy( rq.dir , strDir.c_str() );
    qDebug()<<"dir: "<<rq.dir;
    rq.fileid = fileid;


   int timestamp = QDateTime::currentDateTime().toString("hhmmsszzz").toInt();
    // bug修复 反复检测时间戳是否存在
    while (m_mapTimestampToFileInfo.count(timestamp) > 0)
    {
        timestamp++;
    }


    rq.timestamp = timestamp;
    rq.userid = m_id;

    SendData( ( char*)&rq , sizeof(rq) );
}
//什么文件id, 什么目录下的文件夹 下载
void CKernel::slot_downloadFolder(int fileid, QString dir)
{
    STRU_DOWNLOAD_FOLDER_RQ rq;
    string strDir = dir.toStdString();
    strcpy( rq.dir , strDir.c_str() );

    rq.fileid = fileid;
    int timestamp = QDateTime::currentDateTime().toString("hhmmsszzz").toInt();
    while( m_mapTimestampToFileInfo.count( timestamp ) > 0 ){
        timestamp ++;
    }
    rq.timestamp = timestamp;
    rq.userid = m_id;

    SendData( (char*)&rq , sizeof(rq) );
}
//新建文件夹 （向服务器发送新建文件夹请求）
void CKernel::slot_addFolder(QString name, QString dir)
{
        //发请求包
       STRU_ADD_FOLDER_RQ rq;

       string strDir = dir.toStdString();
       strcpy(rq.dir , strDir.c_str());

       string strName = name.toStdString();
       strcpy(rq.fileName , strName.c_str());

       string strTime = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss").toStdString();
       strcpy(rq.time , strTime.c_str());

       rq.timestamp = QDateTime::currentDateTime().toString("hhmmsszzz").toInt();

       rq.userid = m_id;

       SendData((char*)&rq , sizeof(rq));
}

void CKernel::slot_changeDir(QString dir)
{
    m_curDir = dir;

    m_mainDialog->slot_deleteAllFileInfo();
    slot_getCurDirFileList();
}
//分享 什么目录下面的文件列表
void CKernel::slot_shareFile(QVector<int> fileidArray, QString dir)
{
    //打包
    int packlen = sizeof(STRU_SHARE_FILE_RQ) + sizeof(int)*fileidArray.size();

    STRU_SHARE_FILE_RQ * rq = (STRU_SHARE_FILE_RQ *)malloc( packlen );
    rq->init();
    rq->itemCount = fileidArray.size();
    for( int i = 0 ; i< fileidArray.size() ; ++i){
        rq->fileidArray[i] = fileidArray[i];
    }
    rq->userid = m_id;
    std::string strDir = dir.toStdString();
    strcpy( rq->dir , strDir.c_str() );
    QString time = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");
    strcpy( rq->shareTime , time.toStdString().c_str() );

    SendData( (char*)rq , packlen );
    free(rq);
}

//客户端处理数据
void CKernel::slot_dealClientData(unsigned int lSendIP, char *buf, int nlen)
{
    //QString str = QString("来自服务端：%1").arg(QString::fromStdString(buf));
    //QMessageBox::about(NULL,"提示",str);//about 阻塞函数，模态窗口
    int type = *(int*)buf;
    qDebug()<<__func__;

    //通过协议头拿处理函数并且执行
    if(type >= _DEF_PACK_BASE && type < _DEF_PACK_BASE + _DEF_PACK_COUNT){
        PFUN pf = NetMap(type);
        if( pf ){
            (this->*pf)(lSendIP,buf,nlen);
        }
    }

    //回收空间
    delete[]buf;

}

//客户端处理登录回复
void CKernel::slot_dealLoginRs(unsigned int lSendIP, char *buf, int nlen)
{
    qDebug()<< __func__;
     //拆包
     STRU_LOGIN_RS * rs = (STRU_LOGIN_RS *)buf;

     //根据不同结果 显示
     switch( rs->result ){
     case tel_not_exist:
         QMessageBox::about( m_loginDialog , "提示", "手机号不存在，登录失败" );
         break;
     case password_error:
         QMessageBox::about( m_loginDialog , "提示", "密码错误，登录失败" );
         break;
     case login_success:
         //前台
         m_loginDialog ->hide();
         m_mainDialog->show();
         //后台
         m_name = rs->name;
         m_id = rs->userid;


         //显示个人信息如名字等等
         m_mainDialog->slot_setInfo(m_name);
         //获取 根目录下文件列表
         slot_getCurDirFileList();
         InitDatabase(m_id);
         //刷新 发获取请求
         slot_getMyShare();

         break;
     }
}

//客户端处理注册回复
void CKernel::slot_dealRegisterRs(unsigned int lSendIP, char *buf, int nlen)
{
    //拆包
    STRU_REGISTER_RS* rs = (STRU_REGISTER_RS*)buf;
    //根据不同的结果 有不同的提示
    switch( rs->result ){
    case tel_is_exist:
        QMessageBox::about( m_loginDialog , "提示", "手机号已存在，注册失败" );
        break;
    case name_is_exist:
        QMessageBox::about( m_loginDialog , "提示", "昵称已存在，注册失败" );
        break;
    case register_success:
        QMessageBox::about( m_loginDialog , "提示", "注册成功" );
        break;
    }
}

//客户端处理上传文件回复（给服务器回复文件块）
void CKernel::slot_dealUploadFileRs(unsigned int lSendIP, char *buf, int nlen)
{
    // 1. 拆包：把原始数据缓冲区转成协议结构体
        STRU_UPLOAD_FILE_RS* rs = (STRU_UPLOAD_FILE_RS*)buf;

        // 2. 第一步校验：判断上传结果是否成功
        if( !rs->result ) {
            qDebug() << "上传失败";
            return; // 失败直接返回，不处理后续逻辑
        }

        // 3. 第二步校验：根据时间戳查找本地文件信息
        if( m_mapTimestampToFileInfo.count( rs->timestamp ) == 0 ){
            qDebug() << "not found";
            return; // 找不到对应记录，说明请求已失效，直接返回
        }

        // 4. 获取文件信息
        FileInfo& info = m_mapTimestampToFileInfo[rs->timestamp];

        // 保存fileid
        info.fileid = rs->fileid;
        //插入上传信息到"上传中"的控件里
        slot_writeUploadTask(info);
        m_mainDialog->slot_insertUploadFile(info);
        // 发送文件块(内容)请求
        STRU_FILE_CONTENT_RQ rq;

        rq.fileid = rs->fileid;
        rq.timestamp = rs->timestamp;
        rq.userid = m_id;
        rq.len = fread( rq.content , 1 , _DEF_BUFFER , info.pFile );

        SendData( (char*)&rq , sizeof(rq) );
}

//客户端处理文件块回复
void CKernel::slot_dealFileContentRs(unsigned int lSendIP, char *buf, int nlen)
{
    // 拆包
    STRU_FILE_CONTENT_RS * rs = (STRU_FILE_CONTENT_RS *)buf;

    // 找文件信息结构体
    if( m_mapTimestampToFileInfo.count( rs->timestamp ) == 0 ) {
        qDebug() << "file not found";
        return;
    }
    FileInfo & info = m_mapTimestampToFileInfo[ rs->timestamp ];

    //判断是否暂停
    while( info.isPause )
    {
        //sleep();
        QThread::msleep( 100 );
        //为了避免阻塞窗口线程, 影响事件循环 , 加入下面的处理 将信号取出并执行
        QCoreApplication::processEvents( QEventLoop::AllEvents , 100 );
        //避免程序退出一直卡在这里
        if(m_quit) return;
    }


    // 结果
    if( !rs->result ){
        // 假 跳回
        fseek( info.pFile , -1*( rs->len ), SEEK_CUR );
    }else{
        // 真 pos +len
        info.pos += rs->len;
        // 更新上传进度 todo
        //方案1: 写信号槽  考虑多线程
        //方案2: 直接调用  一定是当前函数在主线程
        Q_EMIT SIG_updateUploadFileProgress( info.timestamp , info.pos );
    }

    // 判断是否结束
    if( info.pos >= info.size ){
        slot_deleteUploadTask(info);
        // 是 关闭文件 回收 返回
        fclose( info.pFile);
        m_mapTimestampToFileInfo.erase( rs->timestamp );

        //上传完成之后刷新一下显示列表
        m_mainDialog->slot_deleteAllFileInfo();
        slot_getCurDirFileList();

        return;
    }

    // 发文件块
    STRU_FILE_CONTENT_RQ rq;
    rq.fileid = rs->fileid;
    rq.timestamp = rs->timestamp;
    rq.userid = m_id;
    rq.len = fread( rq.content , 1 , _DEF_BUFFER , info.pFile );

    SendData( (char*)&rq , sizeof(rq) );
}

//登录后显示文件列表
void CKernel::slot_dealGetFileInfoRs(unsigned int lSendIP, char *buf, int nlen)
{
    //拆包
    STRU_GET_FILE_INFO_RS * rs = (STRU_GET_FILE_INFO_RS *)buf;

    if( m_curDir != QString::fromStdString( rs->dir ) ) return;

    m_mainDialog->slot_deleteAllFileInfo();
    //获取元素
    int count = rs->count;
    for( int i = 0 ; i < count ; ++i ){
        FileInfo info;

        info.fileid = rs->fileInfo[i].fileid;
        info.type = QString::fromStdString( rs->fileInfo[i].fileType );
        info.name = QString::fromStdString( rs->fileInfo[i].name );
        info.size = rs->fileInfo[i].size;
        info.time = rs->fileInfo[i].time;

        //插入到控件
        m_mainDialog->slot_insertFileInfo( info );
    }
}
//客户端处理文件头请求
void CKernel::slot_dealFileHeaderRq(unsigned int lSendIP, char *buf, int nlen)
{
    //拆包
    STRU_FILE_HEADER_RQ* rq = (STRU_FILE_HEADER_RQ*)buf;

    // 播放路径：检查是否是播放请求
    if (m_pendingPlayTimestamps.contains(rq->timestamp) > 0)
    {
        m_pendingPlayTimestamps.erase(rq->timestamp);

        PlayContext* ctx = new PlayContext;
        ctx->fileid = rq->fileid;
        ctx->timestamp = rq->timestamp;

        ctx->streamBuffer = new StreamBuffer(rq->size);

        ctx->playerDialog = new PlayerDialog;
        ctx->videoPlayer = ctx->playerDialog->getVideoPlayer();
        ctx->videoPlayer->setStreamBuffer(ctx->streamBuffer);

        connect(ctx->playerDialog, &PlayerDialog::SIG_closePlay, this, [this, timestamp = rq->timestamp]() {
            cleanupPlayContext(timestamp);
        });

        // 播放器 seek 时发送续传请求
        connect(ctx->videoPlayer, &VideoPlayer::SIG_seekRequest, this, [this, timestamp = rq->timestamp](int64_t pos) {
            if (m_mapPlayContext.count(timestamp) == 0) return;
            PlayContext* pctx = m_mapPlayContext[timestamp];
            STRU_CONTINUE_DOWNLOAD_RQ rq;
            rq.fileid = pctx->fileid;
            rq.timestamp = timestamp;
            rq.pos = (int)pos;
            rq.userid = m_id;
            memset(rq.dir, 0, sizeof(rq.dir));
            SendData((char*)&rq, sizeof(rq));
        });

        m_mapPlayContext[timestamp] = ctx;

        ctx->playerDialog->show();

        // 发送 FILE_HEADER_RS 触发服务端开始发送数据
        STRU_FILE_HEADER_RS rs;
        rs.fileid = rq->fileid;
        rs.result = 1;
        rs.timestamp = rq->timestamp;
        rs.userid = m_id;
        SendData((char*)&rs, sizeof(rs));

        return;
    }

    //创建文件信息结构体 赋值
    FileInfo info;
    //默认路径：syspath(不含最后的'/') + dir + name
    //dir 可能有很多层 需要循环创建目录
    QString tmpDir = QString::fromStdString( rq->dir ); // /NetDisk/111 1.txt
    QStringList dirList = tmpDir.split( "/" ); // 分割函数 NetDisk 111

    QString pathsum = m_sysPath;
    for( QString & node : dirList )
    {
        if( !node.isEmpty() ) {
            pathsum += "/";
            pathsum += node;

            QDir dir;
            if( !dir.exists( pathsum )){
                dir.mkdir( pathsum );
            }
        }
    }

    info.dir = QString::fromStdString( rq->dir );
    info.name = QString::fromStdString( rq->fileName );
    qDebug()<<"info.dir: "<<info.dir<<"m_syspath: "<<m_sysPath;
    info.absolutePath = QString( "%1%2%3" )
        .arg(m_sysPath).arg(info.dir).arg( info.name ); //默认路径
    info.fileid = rq->fileid;
    info.md5 = QString::fromStdString( rq->md5 );

    info.size = rq->size;
    info.time = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");
    info.timestamp = rq->timestamp;
    info.type = "file";

    //打开文件
    char pathbuf[1000] ="";
    Utf8ToGB2312( pathbuf , 1000 , info.absolutePath );
    info.pFile = fopen( pathbuf , "wb" );
    if( !info.pFile ){
        qDebug() << "file open fail";
        return;
    }
    //保存下载信息到控件
    slot_writeDownloadTask(info);
    m_mainDialog->slot_insertDownloadFile(info);
    //保存map里面
    m_mapTimestampToFileInfo[rq->timestamp] = info;
    //写回复
    STRU_FILE_HEADER_RS rs;
    rs.fileid = rq->fileid;
    rs.result = 1;
    rs.timestamp = rq->timestamp;
    rs.userid = m_id;

    SendData( (char*)&rs , sizeof(rs ) );
}

void CKernel::slot_dealFileContentRq(unsigned int lSendIP, char *buf, int nlen)
{
    //拆包
    STRU_FILE_CONTENT_RQ * rq = (STRU_FILE_CONTENT_RQ *)buf;

    // 播放路径
    if (m_mapPlayContext.count(rq->timestamp) > 0)
    {
        PlayContext* ctx = m_mapPlayContext[rq->timestamp];
        ctx->streamBuffer->write((const uint8_t*)rq->content, rq->len);

        STRU_FILE_CONTENT_RS rs;
        rs.fileid = rq->fileid;
        rs.len = rq->len;
        rs.timestamp = rq->timestamp;
        rs.userid = m_id;

        if (rq->len < _DEF_BUFFER)
        {
            rs.result = 1;
            ctx->streamBuffer->setEOF();
        }
        else
        {
            rs.result = 1;
        }

        SendData((char*)&rs, sizeof(rs));
        return;
    }

    //拿到文件信息结构
    if( m_mapTimestampToFileInfo.count( rq->timestamp ) == 0 ) return;
    FileInfo & info = m_mapTimestampToFileInfo[ rq->timestamp ];
    //判断是否暂停
    while( info.isPause )
    {
        //sleep();
        QThread::msleep( 100 );
        //为了避免阻塞窗口线程, 影响事件循环 , 加入下面的处理 将信号取出并执行
        QCoreApplication::processEvents( QEventLoop::AllEvents , 100 );
        //避免程序退出一直卡在这里
        if(m_quit) return;
    }

    STRU_FILE_CONTENT_RS rs;
    //写文件
    int len = fwrite( rq->content , 1 , rq->len , info.pFile );
    if( len != rq->len ){
        //不成功 跳回去
        rs.result = 0;
        fseek( info.pFile , -1*len , SEEK_CUR );
    }else{
        //成功 pos+=len
        rs.result = 1;
        info.pos += len;
        //更新进度
        Q_EMIT SIG_updateDownloadFileProgress( rq->timestamp , info.pos );
    }

    //要看 有没有到末尾 是否结束
    if( info.pos >= info.size ){
        slot_deleteDownloadTask(info);
        //结束 关闭文件 回收
        fclose( info.pFile );
        m_mapTimestampToFileInfo.erase( rq->timestamp );
    }

    //写回复
    rs.fileid = rq->fileid;
    rs.len = rq->len;
    rs.timestamp = rq->timestamp ;
    rs.userid = m_id;

    //发送
    SendData( (char*)&rs , sizeof(rs) );
}

//处理服务器发送的添加文件夹回复
void CKernel::slot_dealAddFolderRs(unsigned int lSendIP, char *buf, int nlen)
{
    //拆包
    STRU_ADD_FOLDER_RS * rs = (STRU_ADD_FOLDER_RS *)buf;

    //判断是否成功
    if( rs->result != 1 ) return;
    //先删除原来的
    m_mainDialog->slot_deleteAllFileInfo();
    //更新文件列表
    slot_getCurDirFileList();
}
//处理服务器返回的快传回复包
void CKernel::slot_dealQuickUploadRs(unsigned int lSendIP, char *buf, int nlen)
{
    qDebug()<<__func__;
    //拆包
    STRU_QUICK_UPLOAD_RS* rs = (STRU_QUICK_UPLOAD_RS*)buf;

    //获取文件信息
    if( m_mapTimestampToFileInfo.count( rs->timestamp ) == 0 ) return;
    FileInfo & info = m_mapTimestampToFileInfo[rs->timestamp ];

    //关闭文件
    if( info.pFile )
        fclose(info.pFile);

    //写入上传已完成信息
    m_mainDialog->slot_insertUploadFileComplete( info );

    //发送刷新文件列表
    if( m_curDir == info.dir ) //判断是不是当前目录
    {
        m_mainDialog->slot_deleteAllFileInfo();
        slot_getCurDirFileList();
    }

    //删除节点
    m_mapTimestampToFileInfo.erase( rs->timestamp );
}
//客户端处理服务器的分享文件的回复
void CKernel::slot_dealShareFileRs(unsigned int lSendIP, char *buf, int nlen)
{
    //拆包
    STRU_SHARE_FILE_RS * rs = (STRU_SHARE_FILE_RS *)buf;

    //判断是否成功
    if( rs->result != 1 ) return;

    //刷新 发获取请求
    slot_getMyShare();
}
//客户端处理服务器的发送的  个人所分享的所有的文件信息的  回复
void CKernel::slot_dealMyShareRs(unsigned int lSendIP, char *buf, int nlen)
{
        qDebug()<<__func__;
        //拆包
        STRU_MY_SHARE_RS * rs = (STRU_MY_SHARE_RS *)buf;
        int count = rs->itemCount;
        //    rs->items;
        //遍历 分享文件的信息 添加到控件上面

        m_mainDialog->slot_deleteAllShareInfo();
        for( int i = 0 ; i < count ; ++i){
            m_mainDialog->slot_insertShareFileInfo( rs->items[i].name, rs->items[i].size ,
           rs->items[i].time , rs->items[i].shareLink );
        }

}
//客户端处理获得分享的回复
void CKernel::slot_dealGetShareRs(unsigned int lSendIP, char *buf, int nlen)
{
    //拆包
    STRU_GET_SHARE_RS * rs = (STRU_GET_SHARE_RS *)buf;

    //根据结果
    if( rs->result == 0 ){
        //错误返回提示
       QMessageBox::about(this->m_mainDialog, "提示" , "获取分享失败");
    }else{
        //正确刷新
        if( QString::fromStdString( rs->dir ) == m_curDir ){
            slot_getCurDirFileList();
        }
    }
}
//客户端处理文件夹头请求
void CKernel::slot_dealFolderHeadRq(unsigned int lSendIP, char *buf, int nlen)
{
    STRU_FOLDER_HEADER_RQ *rq = (STRU_FOLDER_HEADER_RQ *)buf;

    //rq->dir;
    //rq->fileName;

    //创建目录
    //dir 可能有很多层 需要循环创建目录
    QString tmpDir = QString::fromStdString( rq->dir );  // /NetDisk/111
    QStringList dirList = tmpDir.split( "/" ); // 分割函数 NetDisk 111

    QString pathsum = m_sysPath;
    for( QString & node : dirList )
    {
        if( !node.isEmpty() ) {
            pathsum += "/";
            pathsum += node;

            QDir dir;
            if( !dir.exists( pathsum ) )
            {
                dir.mkdir( pathsum );
            }
        }
    }

    pathsum += "/";
    pathsum += QString::fromStdString( rq->fileName );

    QDir dir;
    if( !dir.exists( pathsum ) )
    {
        dir.mkdir( pathsum );
    }
}
void CKernel::slot_getMyShare()
{
    qDebug()<<__func__;
    STRU_MY_SHARE_RQ rq;
    rq.userid = m_id;

    SendData( (char*)&rq , sizeof(rq) );
}
//获取什么分享码的文件，添加到什么目录
void CKernel::slot_getShareByLink(int code, QString dir)
{
    //发请求
    STRU_GET_SHARE_RQ rq;
    string tmpDir = dir.toStdString();
    strcpy( rq.dir , tmpDir.c_str() );
    rq.shareLink = code;
    string time = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss").toStdString();
    strcpy( rq.time  , time.c_str() );
    rq.userid = m_id;

    SendData( (char*)&rq , sizeof(rq) );
}
//删除什么目录下的一系列文件&文件夹
void CKernel::slot_deleteFile(QVector<int> fileidArray, QString dir)
{
    //发请求
    int packlen = sizeof(STRU_DELETE_FILE_RQ) +
    fileidArray.size()*sizeof(int);

    STRU_DELETE_FILE_RQ *rq = (STRU_DELETE_FILE_RQ *)malloc(packlen);
    rq->init();
    string strDir = dir.toStdString();
    strcpy( rq->dir , strDir.c_str() );
    rq->fileCount = fileidArray.size();
    rq->userid = m_id;

    for( int i = 0 ; i < rq->fileCount ; ++i ){
        rq->fileidArray[i] = fileidArray[i];
    }

    SendData( (char*)rq , packlen );

    free(rq);
}
//设置上传暂停 0 开始 1 暂停
void CKernel::slot_setUploadPause(int timestamp, int isPause)
{
    // isPause 1 从正在上传变为暂停  isPause 0 从暂停 变为开始继续上传
    // 需要找到文件信息结构体
    // map里面 有 程序未退的情况  直接置位
    // map中没有 证明程序退出的   断点续传 需要走协议
    if( m_mapTimestampToFileInfo.count( timestamp ) > 0 ){
        m_mapTimestampToFileInfo[timestamp].isPause = isPause;
    }else{
        //断点续传
        if( isPause == 0 ){
            //断点续传
            //1.创建信息结构体 装到map里面
            //信息 在哪里?  可以直接从空间里面取出
            FileInfo info;
            bool res = m_mainDialog->slot_getUploadFileInfoByTimestamp( timestamp,info);
            if(!res){
                //没找到
                return;
            }

            //转化 路径转成ASCII
            char pathbuf[1000] = "";
            Utf8ToGB2312( pathbuf , 1000 , info.absolutePath );
            //打开文件 二进制只读  不能是 w 因为 会清空

            info.pFile = fopen( pathbuf , "rb" );
            //打开文件 如果文件无法打开, 就退出
            if( !info.pFile ){
                qDebug()<< "打开失败" << info.absolutePath; return;
            }
            info.isPause = 0 ; // 避免开始 就停在循环那里
            m_mapTimestampToFileInfo[ timestamp ] = info;

            //发送上传续传请求
            STRU_CONTINUE_UPLOAD_RQ rq;
            string strDir = info.dir.toStdString();
            strcpy( rq.dir , strDir.c_str() );
            rq.fileid = info.fileid;
            rq.timestamp = timestamp;
            rq.userid = m_id;

            SendData( (char*)&rq , sizeof(rq) );
        }
    }
}
//设置下载暂停 0 开始 1 暂停
void CKernel::slot_setDownloadPause(int timestamp, int isPause)
{

    // isPause 1 从正在下载变为暂停  isPause 0 从暂停 变为开始继续下载
    // 需要找到文件信息结构体
    // map里面 有 程序未退的情况  直接置位
    // map中没有 证明程序退出的   断点续传 需要走协议
    if( m_mapTimestampToFileInfo.count( timestamp ) > 0 ){
        m_mapTimestampToFileInfo[timestamp].isPause = isPause;
    }else{

        //断点续传 todo
        //下载的信息 存到数据库 , 重新登录加载 , 然后点击开始(继续)
        if( isPause == 0 ){
           qDebug()<<__func__;
            //断点续传
            //1.创建信息结构体 装到map里面
            //信息 在哪里? 可以直接从空间里面取出
           FileInfo info;
           bool res  = m_mainDialog->slot_getDownloadFileInfoByTimestamp( timestamp ,info);
            if(!res){
                //没找到
                return;
            }
            //转化 路径转成ASCII
            char pathbuf[1000] = "";
            Utf8ToGB2312( pathbuf , 1000 , info.absolutePath );
            //打开文件 二进制追加 不能是w 因为 会清空
            info.pFile = fopen( pathbuf , "ab" );

            if( !info.pFile ){
                qDebug()<< "打开失败" << info.absolutePath; return;
            }

            info.isPause = 0 ; // 避免开始 就停在循环那里
            m_mapTimestampToFileInfo[ timestamp ] = info;

            //2.发协议 告诉服务器 文件下载到哪里了 , 然后服务器跳转到哪里 , 从那开始继续读, 然后文件块发送
            //服务器接收 有两种可能 1. 文件信息还在 (客户端出现异常很快好了, 没有超过预订删除客户端所有信息的时间) 2. 不在 ( 超过了时间 )
            STRU_CONTINUE_DOWNLOAD_RQ rq;
            rq.fileid = info.fileid;
            string dirstr = info.dir.toStdString();
            strcpy( rq.dir , dirstr.c_str() );
            rq.pos = info.pos;
            rq.timestamp = info.timestamp;
            rq.userid = m_id;
            SendData( (char*)&rq , sizeof(rq) );
        }
    }
}

//修改名字
void CKernel::slot_changeName(QString newName)
{
    qDebug()<<__func__;
    //发请求
    STRU_CHANGE_NAME_RQ rq;、
    std::string strName = newName.toUtf8().toStdString();
    strcpy(rq.newName,strName.c_str());
    rq.userid = m_id;
    SendData((char*)&rq,sizeof(rq));
}

void CKernel::slot_dealDeleteFileRs(unsigned int lSendIP, char *buf, int nlen)
{
    //拆包
    STRU_DELETE_FILE_RS * rs = (STRU_DELETE_FILE_RS * )buf;

    //看是否刷新
    if( rs->result == 1 ){
        if( QString::fromStdString( rs->dir ) == m_curDir )
            m_mainDialog->slot_deleteAllFileInfo();
        slot_getCurDirFileList();
    }
}
//处理修改名字回复
void CKernel::slot_dealChangeNameRs(unsigned int lSendIP, char *buf, int nlen)
{
    qDebug()<<__func__;
    //拆包
    STRU_CHANGE_NAME_RS* rs = (STRU_CHANGE_NAME_RS*)buf;
    m_name = rs->newName;
    //显示名字
    m_mainDialog->slot_setInfo(m_name);

}

void CKernel::slot_dealContinueUploadRs(unsigned int lSendIP, char *buf, int nlen)
{
    //拆包
    STRU_CONTINUE_UPLOAD_RS* rs = (STRU_CONTINUE_UPLOAD_RS*)buf;

    //更新进度条（登录后查询进度时 info 不在 map 中，只更新进度条不开始上传）
    m_mainDialog->slot_updateUploadFileProgress( rs->timestamp, rs->pos );

    //通过map拿到文件信息
    if( m_mapTimestampToFileInfo.count( rs->timestamp ) == 0 ) return;
    FileInfo & info = m_mapTimestampToFileInfo[rs->timestamp];
    //文件位置跳转 pos 更新
    info.pos = rs->pos;
    fseek( info.pFile , rs->pos , SEEK_SET ); //从起始位置跳 pos那么多

    //发送文件块请求
    STRU_FILE_CONTENT_RQ rq;
    //读文件
    int len = fread(rq.content , 1 , _DEF_BUFFER , info.pFile );
    rq.len = len;

    rq.fileid = info.fileid;
    rq.timestamp = info.timestamp;
    rq.userid = m_id;

    SendData( (char*)&rq , sizeof(rq) );
}



#include<QDir>
#include<QDebug>
void CKernel::InitDatabase(int id)
{

    m_sql = new CSqlite;

    //首先 找到exe 去同级目录 /database/id.db
    QString path = QCoreApplication::applicationDirPath() + "/database/";
    //先看路径是否存在 要不要创建
    QDir dir;
    if( !dir.exists( path ) ){
        dir.mkdir( path );
    }
    path = path + QString("%1.db").arg( id );
    //查看有没有这个文件
    QFileInfo info( path);
    if( info.exists() )
    {
        //有直接加载
        //连接
        m_sql->ConnectSql( path );

       //测试 读取数据
       //QString sqlbuf = "select count(*) from t_upload;";
       //QStringList lst;
       //m_sql->SelectSql( sqlbuf , 1 , lst );
       //qDebug() << "upload item count:" << lst.front();
       //lst.clear();
       //
       //sqlbuf = "select count(*) from t_download;";
       //m_sql->SelectSql( sqlbuf , 1 , lst );
       //qDebug() << "download item count:" << lst.front();
       //lst.clear();
        QList<FileInfo> uploadTaskList;
        QList<FileInfo> downloadTaskList;

        slot_getUploadTask( uploadTaskList );
        slot_getDownloadTask( downloadTaskList );

        ///加载上传任务
        for( FileInfo & info : uploadTaskList ){
            //如果这个文件没有了不能继续
            QFileInfo fi( info.absolutePath );
            if( !fi.exists() ) continue;

            //修改任务的初始状态
            info.isPause = 1;

            m_mainDialog->slot_insertUploadFile( info );

            //向服务端查询已上传进度，更新进度条
            STRU_CONTINUE_UPLOAD_RQ rq;
            string strDir = info.dir.toStdString();
            strcpy( rq.dir , strDir.c_str() );
            rq.fileid = info.fileid;
            rq.timestamp = info.timestamp;
            rq.userid = m_id;
            SendData( (char*)&rq , sizeof(rq) );
        }

        //加载下载任务
        for( FileInfo & info : downloadTaskList )
        {
            //如果这个文件没有了不能继续
            QFileInfo fi( info.absolutePath );
            if( !fi.exists() ) continue;

            //修改任务的初始状态
            info.isPause = 1;
            //进行到多少 可以知道
            info.pos = fi.size();

            m_mainDialog->slot_insertDownloadFile( info );

            //控件同步位置
            m_mainDialog->slot_updateDownloadFileProgress( info.timestamp, fi.size() );
        }
    }else{
        //没有 创建表
        QFile file( path );
        if( !file.open( QIODevice::WriteOnly ) ) return;
        file.close();
        //连接
        m_sql->ConnectSql( path );
        //创建表
        QString sqlbuf = "create table t_upload(timestamp int ,f_id int ,f_name varchar(260),f_dir varchar(260),f_time varchar(60),f_size int,f_md5 varchar(60),f_type varchar(60),f_absolutePath varchar(260));";
        m_sql->UpdateSql(sqlbuf);

        sqlbuf = "create table t_download(timestamp int ,f_id int ,f_name varchar(260),f_dir varchar(260),f_time varchar(60),f_size int,f_md5 varchar(60),f_type varchar(60),f_absolutePath varchar(260));";
        m_sql->UpdateSql(sqlbuf);
    }
}
void CKernel::slot_writeUploadTask(FileInfo &info)
{
    QString sqlbuf = QString("insert into t_upload values( %1 , %2 , '%3' , '%4' , '%5' , %6 , '%7' ,'%8' ,'%9' );"
    ).arg(info.timestamp).arg(info.fileid).arg(info.name).arg(info.dir).
    arg(info.time).arg(info.size).arg(info.md5).arg(info.type).arg(info.absolutePath);

    m_sql->UpdateSql( sqlbuf );
}

void CKernel::slot_writeDownloadTask(FileInfo &info)
{
    qDebug()<<__func__;
    QString sqlbuf = QString("insert into t_download values( %1 , %2 , '%3' , '%4' , '%5' , %6 , '%7' ,'%8' ,'%9' );"
    ).arg(info.timestamp).arg(info.fileid).arg(info.name).arg(info.dir).
    arg(info.time).arg(info.size).arg(info.md5).arg(info.type).arg(info.absolutePath);

    m_sql->UpdateSql( sqlbuf );
}

void CKernel::slot_deleteUploadTask(FileInfo &info)
{
    QString sqlbuf = QString("delete from t_upload where timestamp = %1;").arg(info.timestamp);
    m_sql->UpdateSql( sqlbuf );
}

void CKernel::slot_deleteDownloadTask(FileInfo &info)
{
     qDebug()<<__func__;
    //两种判断条件都可以 时间戳or 时间戳＋绝对路径
    QString sqlbuf = QString("delete from t_download where timestamp = %1 and f_absolutePath = '%2'; ").arg(info.timestamp).arg(info.absolutePath);
    m_sql->UpdateSql( sqlbuf );
}

void CKernel::slot_getUploadTask(QList<FileInfo> &infoList)
{
    //获取所有的任务
    QString sqlbuf = "select * from t_upload;";
    QStringList lst;
    m_sql->SelectSql( sqlbuf , 9 , lst );
    /*timestamp int ,f_id int ,f_name varchar(260),f_dir varchar(260)
     * ,f_time varchar(60),f_size int,f_md5 varchar(60),
     * f_type varchar(60),f_absolutePath varchar(260)*/
    while(lst.size() != 0){
        FileInfo info;
        info.timestamp = QString(lst.front()).toInt();  lst.pop_front();
        info.fileid = QString(lst.front()).toInt();  lst.pop_front();
        info.name = lst.front(); lst.pop_front();
        info.dir = lst.front(); lst.pop_front();
        info.time = lst.front(); lst.pop_front();
        info.size = QString(lst.front()).toInt();  lst.pop_front();
        info.md5 = lst.front(); lst.pop_front();
        info.type = lst.front(); lst.pop_front();
        info.absolutePath = lst.front(); lst.pop_front();

        infoList.push_back( info );
    }
}

void CKernel::slot_getDownloadTask(QList<FileInfo> &infoList)
{
    qDebug()<<__func__;
    //获取所有的任务
    QString sqlbuf = "select * from t_download;";
    QStringList lst;
    m_sql->SelectSql( sqlbuf , 9 , lst );
    /*timestamp int ,f_id int ,f_name varchar(260),f_dir varchar(260)
     * ,f_time varchar(60),f_size int,f_md5 varchar(60),
     * f_type varchar(60),f_absolutePath varchar(260)*/
    while(lst.size() != 0){
        FileInfo info;
        info.timestamp = QString(lst.front()).toInt();  lst.pop_front();
        info.fileid = QString(lst.front()).toInt();  lst.pop_front();
        info.name = lst.front(); lst.pop_front();
        info.dir = lst.front(); lst.pop_front();
        info.time = lst.front(); lst.pop_front();
        info.size = QString(lst.front()).toInt();  lst.pop_front();
        info.md5 = lst.front(); lst.pop_front();
        info.type = lst.front(); lst.pop_front();
        info.absolutePath = lst.front(); lst.pop_front();

        infoList.push_back( info );
    }
}




void CKernel::slot_playVideo(int fileid, QString dir)
{
    int timestamp = QDateTime::currentDateTime().toString("hhmmsszzz").toInt();
    while (m_mapTimestampToFileInfo.count(timestamp) > 0
           || m_pendingPlayTimestamps.contains(timestamp) > 0)
    {
        timestamp++;
    }
    m_pendingPlayTimestamps.insert(timestamp);

    STRU_DOWNLOAD_FILE_RQ rq;
    std::string strDir = dir.toStdString();
    strcpy(rq.dir, strDir.c_str());
    rq.fileid = fileid;
    rq.timestamp = timestamp;
    rq.userid = m_id;

    SendData((char*)&rq, sizeof(rq));
}

void CKernel::cleanupPlayContext(int timestamp)
{
    if (m_mapPlayContext.count(timestamp) == 0) return;

    PlayContext* ctx = m_mapPlayContext[timestamp];
    ctx->videoPlayer->stop(true);
    ctx->videoPlayer->wait(3000);

    delete ctx->videoPlayer;
    delete ctx->streamBuffer;
    delete ctx->playerDialog;
    delete ctx;
    m_mapPlayContext.erase(timestamp);
}

#ifdef USE_SERVER
void CKernel::slot_dealServerData(unsigned int lSendIP, char *buf, int nlen)
{
    QString str = QString("来自客户端：%1").arg(QString::fromStdString(buf));
    QMessageBox::about(NULL,"提示",str);//about 阻塞函数，模态窗口

    m_tcpServer->SendData(lSendIP,buf,nlen);

    //回收空间
    delete[]buf;
}
#endif
