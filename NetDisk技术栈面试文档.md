# NetDisk 网盘系统 — 技术面试全模块详解

> 本项目为 C++ 实现的客户端-服务端架构云存储系统，涵盖注册登录、文件上传下载（含断点续传/秒传）、文件夹递归传输、分享、删除等完整网盘功能。

---

## 一、系统架构总览

```
┌──────────────────────────────────────────────────────┐
│                    客户端 (Qt5 + Windows)              │
│                                                      │
│  UI 层:  LoginDialog / MainDialog (信号槽驱动)        │
│     ↓                                                │
│  CKernel (单例核心调度)                               │
│     ├── INetMediator (网络中介者，抽象 TCP/UDP)        │
│     │     └── TcpClientMediator → TcpClient (WinSocket)│
│     ├── CSqlite (本地 SQLite 缓存，断点续传任务持久化)   │
│     ├── MD5 (密码加密 + 文件完整性校验)                │
│     └── 协议映射表: PFUN m_netPackMAP[_DEF_PACK_COUNT] │
│                                                      │
├──────────────────────────────────────────────────────┤
│                    服务端 (Linux, 纯 C++)              │
│                                                      │
│  Block_Epoll_Net (Epoll LT + EPOLLONESHOT)           │
│     ├── 自实现线程池 (生产者-消费者模型)                 │
│     ├── MyMap<K,V> (pthread_mutex 线程安全 Map)       │
│     └── TcpKernel (单例核心调度)                       │
│           ├── CLogic (全部业务逻辑)                    │
│           ├── CMysql (MySQL 操作)                     │
│           └── 协议映射表: PFUN m_NetPackMap[100]       │
└──────────────────────────────────────────────────────┘
```

### 设计模式
| 模式 | 应用位置 | 作用 |
|------|---------|------|
| **单例模式** | CKernel、TcpKernel | 核心调度器全局唯一，静态局部变量保证线程安全 |
| **中介者模式** | INetMediator → TcpClientMediator | 屏蔽 TCP/UDP 差异，网络层可替换 |
| **生产者-消费者** | 线程池 | Epoll 接收线程投递任务，工作线程处理 |

### 协议分发机制（核心）
```
接收数据 → 读取前4字节作为 PackType → 
  if(type >= 10000 && type < 10100):
    PFUN pf = m_netPackMAP[type - 10000]
    (this->*pf)(socket, buf, len)  // 函数指针直接调用

// 服务端同理，通过 NetPackMap 宏定位函数指针
#define NetMap(a) m_netPackMAP[a - _DEF_PACK_BASE]
#define NetPackMap(a) TcpKernel::GetInstance()->m_NetPackMap[a - _DEF_PACK_BASE]
```
**面试要点**: 这是一个 O(1) 的协议分发，用函数指针数组替代 switch-case 或 if-else 链，效率高且可扩展。

---

## 二、注册模块

### 流程图
```
客户端                                  服务端
  │                                       │
  ├─ 输入手机号/密码/昵称                   │
  ├─ 前端校验: 空值/正则/长度/一致性        │
  ├─ Q_EMIT SIG_registerRq() ──────────→  │
  │  CKernel::slot_registerRq()            │
  │    ├─ 密码 MD5(pw + "1234") 加盐       │
  │    └─ SendData(STRU_REGISTER_RQ) ──→  dealRegisterRq()
  │                                          ├─ 查 t_user: tel 是否存在
  │                                          │   → 存在: result=tel_is_exist
  │                                          ├─ 查 t_user: name 是否存在
  │                                          │   → 存在: result=name_is_exist
  │                                          ├─ 都不存在:
  │                                          │   ├─ INSERT INTO t_user
  │                                          │   ├─ 查回 u_id
  │                                          │   └─ mkdir(/home/colin/NetDisk/<id>/, 0777)
  │                                          └─ SendData(STRU_REGISTER_RS)
  ├─ slot_dealRegisterRs() ←──────────────┘
  │    switch(result):
  │      tel_is_exist → 弹窗"手机号已存在"
  │      name_is_exist → 弹窗"昵称已存在"
  │      register_success → 弹窗"注册成功"
```

### 关键代码
```cpp
// 密码加盐 MD5
static std::string getMD5(QString val) {
    QString str = QString("%1_%2").arg(val).arg(MD5_KEY); // "password_1234"
    MD5 md(str.toStdString());
    return md.toString();
}

// 服务端创建用户目录
sprintf(pathbuf, "%s%d/", DEF_PATH, id);
umask(0);
mkdir(pathbuf, 0777);
```

### 面试要点
- **密码安全**: 使用 MD5 + 固定盐值 `"1234"` 加密，明文不落盘不传网。可改进为随机盐+bcrypt/scrypt。
- **昵称唯一**: 手机号和昵称双唯一性校验，防止重复注册。
- **目录隔离**: 每个用户以 `userid` 命名独立存储目录。

---

## 三、登录模块

### 流程图
```
客户端                                  服务端
  │                                       │
  ├─ 输入手机号/密码                        │
  ├─ 前端校验                               │
  ├─ Q_EMIT SIG_loginRq() ──────────────→  │
  │  CKernel::slot_loginRq()               │
  │    └─ 密码 MD5 后 SendData ──────────→ dealLoginRq()
  │                                          ├─ SELECT u_id,u_password,u_name FROM t_user WHERE u_tel=?
  │                                          ├─ 无记录 → tel_not_exist
  │                                          ├─ 密码不匹配 → password_error
  │                                          └─ 匹配 → login_success
  │                                             ├─ 创建 UserInfo{id,name,clientfd}
  │                                             └─ m_mapIDToUserInfo.insert(id, info)
  ├─ slot_dealLoginRs() ←─────────────────┘
  │    case login_success:
  │      ├─ m_loginDialog->hide(), m_mainDialog->show()
  │      ├─ 保存 m_id, m_name
  │      ├─ slot_getCurDirFileList() // 刷新文件列表
  │      ├─ InitDatabase(m_id)       // 初始化 SQLite，加载续传任务
  │      └─ slot_getMyShare()        // 刷新分享列表
```

### 登录后的初始化链路
```
登录成功
  ├── slot_getCurDirFileList()     → 发 GET_FILE_INFO_RQ 获取网盘根目录文件列表
  ├── InitDatabase(m_id)
  │     ├── 打开/创建 database/<id>.db
  │     ├── 不存在 → CREATE TABLE t_upload / t_download
  │     ├── 存在 → 加载历史任务
  │     │    ├── slot_getUploadTask() → 遍历 t_upload → 设置 isPause=1
  │     │    │    └── 发 CONTINUE_UPLOAD_RQ 询问服务端已上传进度
  │     │    └── slot_getDownloadTask() → 遍历 t_download → 设置 isPause=1
  │     │         └── 用本地文件大小更新 pos，插入下载列表
  │     └── 将任务插入 UI 控件
  └── slot_getMyShare()           → 发 MY_SHARE_RQ 获取个人分享
```

### 面试要点
- **会话管理**: 用 `MyMap<int, UserInfo*>` 存储在线用户（userid→UserInfo），UserInfo 包含 clientfd 用于定向推送。
- **断线重连**: 若用户重复登录（map 中已存在），目前仅覆盖，可扩展为踢下线逻辑。
- **断点续传恢复**: 登录后自动加载 SQLite 中的未完成任务，向服务端查询进度。

---

## 四、文件上传模块

### 完整流程
```
客户端                                        服务端
  │                                             │
  ├─ MainDialog: 用户选择文件                    │
  ├─ SIG_uploadFile(path, dir) ────────────────→│
  │  CKernel::slot_uploadFile()                  │
  │    ├─ QFileInfo 获取 size/name/time          │
  │    ├─ getFileMD5(path) 计算文件 MD5           │
  │    ├─ 生成 timestamp (hhmmsszzz) 作为任务标识  │
  │    ├─ m_mapTimestampToFileInfo[ts] = info    │
  │    ├─ fopen(path, "rb")                      │
  │    └─ SendData(STRU_UPLOAD_FILE_RQ) ───────→ dealUploadFileRq()
  │                                                │
  │                                    ┌─ MD5 秒传检查 ─┐
  │                                    │  SELECT f_id    │
  │                                    │  FROM t_file    │
  │                                    │  WHERE f_MD5=?  │
  │                                    │  AND f_state=1  │
  │                                    └──┬── 找到 ──┬──┘
  │                                       │          │
  │                                  未找到│     找到了│
  │                                       ↓          ↓
  │                          普通上传流程    秒传(快传)流程
  │                          ┌─────────┐   ┌──────────────┐
  │                          │open()    │   │INSERT INTO    │
  │                          │INSERT    │   │t_user_file    │
  │                          │t_file    │   │(引用计数+1)    │
  │                          │t_user_file│  │               │
  │                          │存入Map    │   │QUICK_UPLOAD_RS│
  │                          └────┬────┘   └──────┬────────┘
  │                               │               │
  │  ← UPLOAD_FILE_RS ────────────┘               │
  │  ← QUICK_UPLOAD_RS ───────────────────────────┘
  │                                             │
  │  slot_dealUploadFileRs():                   │
  │    ├─ 写入 UI 上传列表                       │
  │    ├─ slot_writeUploadTask() → SQLite       │
  │    └─ fread() 读第一块数据                   │
  │       SendData(STRU_FILE_CONTENT_RQ) ──────→ dealFileContentRq()
  │                                                ├─ write(fd, content, len)
  │                                                ├─ 成功: pos+=len
  │                                                ├─ 失败: lseek(fd, -len, SEEK_CUR)
  │                                                ├─ 文件完成:
  │                                                │   ├─ close(fd)
  │                                                │   ├─ erase from map
  │                                                │   └─ UPDATE t_file SET f_state=1
  │                                                └─ SendData(STRU_FILE_CONTENT_RS) ──→
  │  ← FILE_CONTENT_RS ─────────────────────────────────────────────────────────┘
  │  slot_dealFileContentRs():
  │    ├─ 暂停检测: while(info.isPause) msleep(100) + processEvents
  │    ├─ result==0 → fseek(pFile, -len, SEEK_CUR) // 回退重传
  │    ├─ result==1 → info.pos+=len, 更新进度条
  │    ├─ pos >= size → fclose, erase, 完成
  │    └─ fread() 读下一块 → SendData(FILE_CONTENT_RQ) // 循环
```

### 秒传机制
```
核心原理: 文件 MD5 唯一标识
条件: t_file 表中 f_MD5 相同 且 f_state=1 (已完整上传)

流程:
  1. 客户端计算文件 MD5 随 UPLOAD_FILE_RQ 发送
  2. 服务端 SELECT f_id FROM t_file WHERE f_MD5=? AND f_state=1
  3. 命中 → INSERT INTO t_user_file (建立用户-文件关系)
     → 触发器自动 f_count+1 (引用计数)
     → 直接返回 QUICK_UPLOAD_RS，不传输任何文件数据
```

### 面试要点
- **分块传输**: 每块 4096 字节 (`_DEF_BUFFER`)，客户端读一块→发一块→等回复→再读下一块，停等协议。
- **错误恢复**: 服务端写入失败时 `lseek` 回退，客户端收到 `result=0` 时 `fseek` 回退重读。
- **进度跟踪**: `m_mapTimestampToFileInfo` 以 timestamp 为 key 管理并发传输任务。
- **MD5 完整性**: 文件上传完成后 f_state 才置为 1，保证秒传引用的都是完整文件。
- **GB2312 编码**: 中文文件名通过 `QTextCodec::codecForName("gb2312")` 转码后传给 fopen，兼容 Windows 中文环境。

---

## 五、文件下载模块

### 完整流程
```
客户端                                        服务端
  │                                             │
  ├─ 用户在文件列表勾选文件，右键"下载文件"        │
  ├─ SIG_downloadFile(fileid, dir) ────────────→│
  │  CKernel::slot_downloadFile()                │
  │    ├─ 生成 timestamp                         │
  │    └─ SendData(STRU_DOWNLOAD_FILE_RQ) ─────→│ dealDownloadFileRq()
  │                                                ├─ SELECT f_name,f_path,f_MD5,f_size
  │                                                │   FROM user_file_info
  │                                                │   WHERE u_id=? AND f_dir=? AND f_id=?
  │                                                ├─ open(path, O_RDONLY)
  │                                                ├─ info 存入 m_mapTimestampToFileInfo
  │                                                └─ SendData(STRU_FILE_HEADER_RQ) ──→
  │  ← FILE_HEADER_RQ ───────────────────────────────────────────────────────────┘
  │  slot_dealFileHeaderRq():
  │    ├─ 创建本地目录层次 (mkdir 逐级创建)
  │    ├─ fopen(path, "wb")
  │    ├─ 存入 map + 写入下载列表 + SQLite 记录
  │    └─ SendData(STRU_FILE_HEADER_RS, result=1) ──→ dealFileHeaderRs()
  │                                                      ├─ read(fd, content, 4096)
  │                                                      └─ SendData(FILE_CONTENT_RQ) ──→
  │  ← FILE_CONTENT_RQ ──────────────────────────────────────────────────────────┘
  │  slot_dealFileContentRq():
  │    ├─ 暂停检测 (同上传)
  │    ├─ fwrite(content, len, pFile)
  │    ├─ 成功: info.pos+=len, 更新进度条
  │    ├─ 失败: fseek(pFile, -len, SEEK_CUR)
  │    ├─ pos >= size → fclose, erase, 完成
  │    └─ SendData(STRU_FILE_CONTENT_RS) ──→ dealFileContentRs()
  │                                            ├─ result=1 → lseek 前进
  │                                            ├─ result=0 → lseek 回退
  │                                            └─ read 下一块 → SendData
```

### 下载中的角色反转
注意下载流程中客户端和服务端的角色与上传相反：
- **上传**: 客户端发 FILE_CONTENT_RQ(含数据块) → 服务端返回 FILE_CONTENT_RS(写入结果)
- **下载**: 服务端发 FILE_CONTENT_RQ(含数据块) → 客户端返回 FILE_CONTENT_RS(写入结果)

上传和下载复用了同一对协议 `FILE_CONTENT_RQ/RS`，通过 fileid 关联到对应文件。

---

## 六、文件夹上传/下载（递归）

### 文件夹上传流程
```
slot_uploadFolder(path, dir):
  ├─ QFileInfo 获取文件夹名
  ├─ slot_addFolder(name, dir)  // 先在网盘创建同名文件夹
  ├─ QDir::entryInfoList() 获取当前目录下所有条目
  └─ 遍历:
       ├─ "." / ".." → continue
       ├─ isFile()  → slot_uploadFile(absoluteFilePath, newDir)
       └─ isDir()   → slot_uploadFolder(absoluteFilePath, newDir) // 递归
```

### 文件夹下载流程
```
服务端 dealDownloadFolderRq():
  ├─ SELECT 一条记录
  └─ downloadFolder(userid, timestamp, clientfd, lstRes)

downloadFolder():
  ├─ 取一条记录
  ├─ SendData(FOLDER_HEADER_RQ)  // 通知客户端创建目录
  ├─ 拼接 newdir = dir + name + "/"
  ├─ SELECT newdir 下所有条目
  └─ 遍历:
       ├─ type=="file" → downloadFile() // 发 FILE_HEADER_RQ
       └─ type=="folder" → downloadFolder() // 递归
```

### 时间戳递增策略
```cpp
// 文件夹传输中，每个子文件需要唯一 timestamp
// 通过引用传递 int& timestamp，每处理一个文件 ++timestamp
int64_t user_time = userid * getNumber() + (++timestamp);
```
这样每个子文件有独立的时间戳，客户端可以区分不同传输任务。

---

## 七、新建文件夹

```
客户端 slot_addFolder()           服务端 dealAddFolderRq()
  │                                  │
  ├─ 输入文件夹名                     │
  ├─ 非法字符过滤                     │
  │   (\/:*?"<>|)                    │
  └─ SendData(ADD_FOLDER_RQ) ──→    ├─ INSERT INTO t_file (type='folder')
                                       ├─ SELECT f_id
                                       ├─ INSERT INTO t_user_file (建立关系)
                                       ├─ mkdir(pathbuf, 0777)
                                       └─ SendData(ADD_FOLDER_RS) ──→
  ← ADD_FOLDER_RS ─────────────────┘
  slot_dealAddFolderRs():
    ├─ 删除当前文件列表
    └─ slot_getCurDirFileList() // 刷新
```

### 面试要点
- 文件夹在数据库中也是 `t_file` 的一条记录（`f_type='folder'`, `f_size=0`）
- 文件夹通过 MD5='?' 占位，f_state=1 表示已创建
- 用户与文件夹的关系同样存入 `t_user_file`

---

## 八、文件分享模块

### 分享文件流程
```
客户端                               服务端
  │                                    │
  ├─ 勾选文件/文件夹，右键"分享"        │
  ├─ SIG_shareFile(fileidArray, dir) →│
  │  slot_shareFile():                 │
  │    ├─ 可变长包 malloc              │
  │    │   STRU_SHARE_FILE_RQ          │
  │    │   + fileidArray[] (柔性数组)   │
  │    └─ SendData ──────────────────→│ dealShareFileRq()
  │                                      ├─ do-while 生成9位分享码
  │                                      │   link = (1-9)*10^8 + random(10^8)
  │                                      │   查 t_user_file 去重
  │                                      └─ 直到 link != 0 (不重复)
  │                                      ├─ 遍历选中的文件列表
  │                                      │   └─ ShareItem(userid, fileid, dir, time, link)
  │                                      │        UPDATE t_user_file
  │                                      │        SET s_link=?, s_linkTime=?
  │                                      └─ SendData(SHARE_FILE_RS) ──→
  ← SHARE_FILE_RS ───────────────────┘
  slot_dealShareFileRs():
    └─ slot_getMyShare() // 刷新分享列表
```

### 获取分享列表
```
客户端 slot_getMyShare()            服务端 dealMyShareRq()
  │                                    │
  └─ SendData(MY_SHARE_RQ) ──→        ├─ SELECT f_name,f_size,s_linkTime,s_link
                                         │   FROM user_file_info
                                         │   WHERE u_id=? AND s_link IS NOT NULL
                                         ├─ 可变长回复 MY_SHARE_RS + items[]
                                         └─ SendData ──→
  ← MY_SHARE_RS ───────────────────┘
  slot_dealMyShareRs():
    └─ 遍历 items → slot_insertShareFileInfo(名称,大小,时间,分享码)
```

### 获取他人分享（转存）
```
客户端 slot_getShareByLink(code, dir) → 服务端 dealGetShareRq()
                                           ├─ SELECT f_id,f_name,f_dir,f_type,u_id
                                           │   FROM user_file_info WHERE s_link=?
                                           └─ 遍历结果:
                                                ├─ type=="file"
                                                │   → GetShareByFile(userid, fileid, dir, name, time)
                                                │      INSERT INTO t_user_file (引用计数+1)
                                                └─ type=="folder"
                                                    → GetShareByFolder() [递归]
                                                       ├─ INSERT INTO t_user_file
                                                       ├─ 拼接新路径
                                                       ├─ SELECT 分享人目录下所有子文件
                                                       └─ 递归: file→GetShareByFile, folder→GetShareByFolder
```

### 面试要点
- **分享码算法**: 首位 1-9 避免 0 开头导致 8 位数，`do-while` 循环去重保证唯一。
- **引用计数**: 分享时 INSERT INTO `t_user_file` 建立新关系，由触发器自动 f_count+1，不复制物理文件。
- **递归分享**: 文件夹分享时，递归将目录树下所有文件/子文件夹分别建立用户文件关系。
- **可变长协议**: 使用 C99 柔性数组 `int fileidArray[]`，发包时 `malloc(sizeof(STRU) + N*sizeof(int))`。

---

## 九、删除文件/文件夹

```
客户端 slot_deleteFile(fileidArray, dir) → 服务端 dealDeleteFileRq()
                                              ├─ 遍历 fileidArray
                                              │    └─ DeleteOneItem(userid, fileid, dir)
                                              │         ├─ SELECT f_type, f_name, f_path
                                              │         ├─ type=="file" → DeleteFile()
                                              │         │    ├─ DELETE FROM t_user_file (触发器 f_count-1)
                                              │         │    └─ SELECT f_id FROM t_file (引用计数=0?)
                                              │         │         └─ 无记录 → unlink(path) 物理删除
                                              │         └─ type=="folder" → DeleteFolder()
                                              │              ├─ DELETE FROM t_user_file
                                              │              ├─ SELECT 子目录下所有条目
                                              │              └─ 递归: file→DeleteFile, folder→DeleteFolder
                                              └─ SendData(DELETE_FILE_RS)

物理删除条件: t_file 中不再有该 f_id 的引用 (触发器减到0后自动清理)
```

### 面试要点
- **软删除 + 引用计数**: 删除用户文件关系 ≠ 删除物理文件。只有当所有引用该文件的用户都删除后（f_count 归零），物理文件才被清理。
- **级联删除**: 删除文件夹时先查子目录，递归删除所有子文件和子文件夹。
- **触发器机制**: 数据库使用触发器自动维护 f_count：INSERT t_user_file → f_count+1，DELETE t_user_file → f_count-1。

---

## 十、暂停/续传机制

### 暂停流程
```
用户点击"暂停"按钮
  → MainDialog: 遍历勾选行，button文字切换"暂停"→"开始"
  → Q_EMIT SIG_setUploadPause(timestamp, 1)
  → CKernel::slot_setUploadPause(timestamp, 1):
       ├─ map中存在(程序未退出) → info.isPause = 1
       └─ map中不存在(程序退出过) → 不处理，等用户点击"开始"

实际暂停效果 (在传输循环中):
  // ckernel.cpp:625 / ckernel.cpp:768
  while(info.isPause) {
      QThread::msleep(100);                    // 休眠
      QCoreApplication::processEvents(...);    // 保持UI响应
      if(m_quit) return;                       // 程序退出检测
  }
```

### 续传流程（上传续传为例）
```
用户点击"开始" (isPause=0)
  → slot_setUploadPause(timestamp, 0):
       ├─ map中存在(暂停后未退出)
       │    └─ info.isPause = 0 → 传输循环自动继续
       └─ map中不存在(程序重启)
            ├─ slot_getUploadFileInfoByTimestamp() → 从UI控件取FileInfo
            ├─ fopen(path, "rb")  // 重新打开文件（注意是rb不是wb）
            ├─ info.isPause = 0
            ├─ m_mapTimestampToFileInfo[ts] = info
            └─ SendData(STRU_CONTINUE_UPLOAD_RQ) ──→

服务端 dealContinueUploadRq():
  ├─ map中存在 → 直接用
  ├─ map中不存在 → SELECT 查表重建 FileInfo，open() 重新打开
  └─ info->pos = lseek(fd, 0, SEEK_END) // 获取已上传到哪个位置
     SendData(STRU_CONTINUE_UPLOAD_RS{pos=info->pos})

客户端 slot_dealContinueUploadRs():
  ├─ 更新进度条 UI
  ├─ info.pos = rs->pos
  ├─ fseek(pFile, rs->pos, SEEK_SET) // 文件指针跳到续传位置
  └─ fread() + SendData(FILE_CONTENT_RQ) // 继续传输
```

### 下载续传
```
下载续传与上传类似，但确定位置的方式不同:
  - 客户端: info.pos = fi.size()  // 本地已有的文件大小 = 已下载量
  - 服务端: lseek(fd, rq->pos, SEEK_SET) // 跳到客户端指定的位置开始读
  - 直接发送 FILE_CONTENT_RQ (不需要回复)
```

### 面试要点
- **两种暂停状态**: 程序运行中的暂停（map 中有 info，直接置标志位）vs 程序退出后的续传（需重建 info，发协议协商位置）。
- **文件打开模式**: 续传时上传用 `"rb"`（只读，不会清空），下载用 `"ab"`（追加，不会清空已下载内容）。
- **UI 不冻结**: `QThread::msleep(100)` + `processEvents()` 保证暂停期间界面可响应。
- **SQLite 持久化**: 上传/下载任务写入本地 SQLite，程序重启后能恢复未完成任务。

---

## 十一、客户端网络层（Mediator 模式 + WinSocket）

### 架构层次
```
CKernel
  └── INetMediator (抽象基类，定义 OpenNet/CloseNet/SendData/DealData)
        └── TcpClientMediator (中介实现)
              └── TcpClient (底层 WinSocket 操作)
                    ├── socket() → connect() → 创建接收线程
                    └── RecvThread → RecvData() → DealData() → Q_EMIT SIG_ReadyData
```

### 粘包处理方案
```
发送端 (TcpClient::SendData):
  +--------------+----------------------------+
  | 4字节: nlen  | 实际数据 (nlen 字节)        |
  +--------------+----------------------------+
  ↑ 先告知对方数据长度

  vector<char> vecbuf(nlen + 4);
  *(int*)buf = nlen;           // 前4字节写入数据长度
  memcpy(buf+4, szbuf, nlen);  // 后面是数据
  send(sock, buf, nlen+4, 0);

接收端 (TcpClient::RecvData):
  recv(sock, &nPackSize, 4, 0);     // 先读4字节得长度
  char* buf = new char[nPackSize];  // 分配精确大小
  while(nPackSize) {
      nRes = recv(sock, buf+offset, nPackSize, 0);
      offset += nRes;
      nPackSize -= nRes;
  }
  m_pMediator->DealData(sock, buf, offset);
```

### 断线重连
```cpp
bool TcpClientMediator::SendData(...) {
    if(IsConnected())
        return m_pNet->SendData(0, buf, nlen);
    else {
        // 未连接: 重建 TcpClient → 重新连接 → 重发
        m_pNet->UnInitNet();
        delete m_pNet;
        m_pNet = new TcpClient(this);
        if(this->OpenNet(m_szBufIP, m_port))
            return m_pNet->SendData(0, buf, nlen);
    }
}
```

### 面试要点
- **中介者模式**: 如果将来需要切换到 UDP 或加密传输，只需实现新的 Mediator 子类。
- **TCP_NODELAY**: 禁用 Nagle 算法，避免小包延迟。
- **接收线程**: 使用 Windows `_beginthreadex`（而不用 CreateThread），确保 CRT 线程安全。
- **信号槽解耦**: 网络层通过 `SIG_ReadyData` 信号将数据抛给 CKernel，不直接依赖业务逻辑。

---

## 十二、服务端网络层（Epoll + 线程池 + EPOLLONESHOT）

### 整体架构
```
main()
  → TcpKernel::Open(port)
      ├─ CMysql::ConnectMysql()      // 连接数据库
      └─ Block_Epoll_Net::InitNet()  // 初始化网络
           ├─ socket() → bind() → listen()
           ├─ epoll_create(4096)
           ├─ 监听 fd 加入 epoll (EPOLLIN | LT)
           └─ InitThreadPool()
                └─ Pool_create(max=200, min=10, que_max=50000)
  → TcpKernel::EventLoop()
      └─ Block_Epoll_Net::EventLoop()
           └─ while(1) { epoll_wait() → 事件分发 }
```

### 事件处理流程
```
epoll_wait 返回事件列表
  ├─ fd == listenfd  → accept_event()
  │    ├─ accept() 获取 clientfd
  │    ├─ setRecvBufSize / setSendBufSize / setNoDelay
  │    ├─ new myevent_s(clientfd)
  │    └─ eventadd(EPOLLIN | EPOLLONESHOT) // 关键!
  │
  ├─ EPOLLIN (普通fd) → recv_event(ev)
  │    └─ 线程池投递 recv_task(ev)
  │         ├─ read(fd, &nPackSize, 4)    // 读4字节包头
  │         ├─ new char[nPackSize]
  │         ├─ recv 循环读完 nPackSize 字节
  │         ├─ 线程池投递 Buffer_Deal()   // 接收和处理分离到不同线程
  │         │    └─ m_recv_callback(sockfd, buf, nlen)
  │         │         → TcpKernel::DealData() → 协议分发 → CLogic::dealXxx()
  │         └─ eventadd(EPOLLIN | EPOLLONESHOT) // 重新注册(EPOLLONESHOT需要)
  │
  └─ EPOLLOUT → epollout_event() // 当前使用阻塞发送，无需处理
```

### 线程池设计
```
结构: pool_t
  ├── 任务队列: task_t queue_task[que_max]  (环形队列)
  ├── 线程数组: pthread_t tids[max]
  ├── 条件变量: not_full(生产者等待), not_empty(消费者等待)
  └── 管理线程: manager_tid

Custom (消费者工作线程):
  while(线程池未关闭):
    pthread_cond_wait(&not_empty)  // 等待任务
    取任务 → 执行 task(arg)
    任务完成 → thread_busy--

Manager (管理线程):
  每10秒检查一次:
    扩容: cur > (alive-busy) || busy/alive >= 80% → 创建新线程(最多max)
    缩容: busy*2 < alive-busy → 唤醒多余线程让其自毁(不少于min)
```

### EPOLLONESHOT 的作用
```
问题：多线程环境下，同一 socket 的 EPOLLIN 可能被多个线程同时处理，
     导致同一个数据包被多个线程 recv，出现数据竞争。

解决：使用 EPOLLONESHOT 标志。
  - epoll 触发一次后自动将该 fd 从监听树移除
  - 当前线程处理完接收后，手动 eventadd() 重新注册
  - 保证同一时刻只有一个线程处理该 socket
```

### 面试要点
- **LT + EPOLLONESHOT**: LT 模式简单可靠（不会漏事件），EPOLLONESHOT 解决多线程并发安全问题。
- **接收与处理分离**: recv_task 负责收数据，Buffer_Deal 负责业务处理，分配到不同线程池任务，避免慢业务阻塞接收。
- **线程安全的 MyMap**: 对 `std::map` 包装 `pthread_mutex_lock/unlock`，用于 Socket→Event 映射和文件信息映射。
- **生产者-消费者**: 线程池是典型的该模式，通过两个条件变量（not_full/not_empty）协调。
- **动态扩缩容**: 管理线程根据 busy/alive 比例自动调整线程数（20%空闲阈值→缩容，80%繁忙→扩容）。

---

## 十三、数据存储设计

### 服务端 MySQL 表结构
```
t_user:      用户表
  u_id (PK), u_tel, u_password(MD5), u_name

t_file:      文件元数据表 (全局唯一文件)
  f_id (PK), f_size, f_path, f_count(引用计数), f_MD5, f_state, f_type

t_user_file: 用户-文件关系表
  u_id, f_id, f_dir, f_name, f_uploadtime, s_link, s_linkTime

user_file_info: 视图 (JOIN 简化查询)
  SELECT t_user_file.*, t_file.f_size, f_path, f_MD5, f_type, f_state
  FROM t_user_file JOIN t_file USING(f_id)
```

### 触发器
```sql
-- INSERT t_user_file 时 f_count+1
CREATE TRIGGER inc_count AFTER INSERT ON t_user_file
FOR EACH ROW UPDATE t_file SET f_count = f_count + 1 WHERE f_id = NEW.f_id;

-- DELETE t_user_file 时 f_count-1，减到0时删除 t_file 记录
CREATE TRIGGER dec_count AFTER DELETE ON t_user_file
FOR EACH ROW
BEGIN
  UPDATE t_file SET f_count = f_count - 1 WHERE f_id = OLD.f_id;
  DELETE FROM t_file WHERE f_id = OLD.f_id AND f_count <= 0;
END;
```

### 客户端 SQLite 表结构
```sql
t_upload:   timestamp, f_id, f_name, f_dir, f_time, f_size, f_md5, f_type, f_absolutePath
t_download: timestamp, f_id, f_name, f_dir, f_time, f_size, f_md5, f_type, f_absolutePath
```
以用户 ID 命名数据库文件 `database/<userid>.db`，每个用户独立存储。

---

## 十四、MD5 应用

### 两处使用场景
```
1. 密码加密: MD5(password + "1234")  → 盐值 MD5，网络传输和数据库存储均为密文
2. 文件校验: MD5::update(文件内容流) → 用于秒传判断和完整性校验
```

### 文件 MD5 分块计算（大文件友好）
```cpp
static std::string getFileMD5(QString path) {
    FILE* pFile = fopen(buf, "rb");
    MD5 md;
    do {
        len = fread(buf, 1, 1000, pFile);
        md.update(buf, len);
        QCoreApplication::processEvents(...); // 保持UI响应
    } while(len > 0);
    fclose(pFile);
    return md.toString();  // 32位十六进制字符串
}
```

---

## 十五、协议体系总结

### 协议分层
```
传输层: TCP (WinSocket / Linux Socket)
  ↓
编码层: 4字节包头(nlen) + 二进制结构体
  ↓
协议层: PackType type(4字节) + 结构体数据
  ↓
业务层: 32个协议 (注册/登录/上传/下载/分享/删除/续传...)
```

### 协议定义规则
```
协议号范围: 10000 ~ 10099 (_DEF_PACK_BASE ~ _DEF_PACK_BASE + _DEF_PACK_COUNT)
命名规范: _DEF_PACK_<功能>_RQ (请求) / _DEF_PACK_<功能>_RS (回复)
常量缓冲区: _DEF_BUFFER = 4096 (文件块大小)
路径长度: _MAX_PATH_SIZE = 260
```

### 可变长协议（柔性数组）
```cpp
// 分享文件请求 (文件数量不定)
struct STRU_SHARE_FILE_RQ {
    PackType type;
    int userid;
    char dir[260];
    char shareTime[40];
    int itemCount;
    int fileidArray[];  // 柔性数组，实际长度 = sizeof(int)*itemCount
};

// 发送时:
int packlen = sizeof(STRU_SHARE_FILE_RQ) + sizeof(int)*fileidArray.size();
STRU_SHARE_FILE_RQ* rq = (STRU_SHARE_FILE_RQ*)malloc(packlen);
// ... 赋值后 SendData((char*)rq, packlen)
```

### 全部 32 个协议一览
| 编号 | 名称 | 方向 | 说明 |
|------|------|------|------|
| 10000 | REGISTER_RQ | C→S | 注册请求 |
| 10001 | REGISTER_RS | S→C | 注册回复 |
| 10002 | LOGIN_RQ | C→S | 登录请求 |
| 10003 | LOGIN_RS | S→C | 登录回复 |
| 10004 | UPLOAD_FILE_RQ | C→S | 上传请求(含MD5) |
| 10005 | UPLOAD_FILE_RS | S→C | 上传回复(含fileid) |
| 10006 | FILE_CONTENT_RQ | 双向 | 文件块(上传C发/下载S发) |
| 10007 | FILE_CONTENT_RS | 双向 | 文件块结果 |
| 10008 | GET_FILE_INFO_RQ | C→S | 获取目录文件列表 |
| 10009 | GET_FILE_INFO_RS | S→C | 文件列表回复(柔性数组) |
| 10010 | DOWNLOAD_FILE_RQ | C→S | 下载请求 |
| 10011 | DOWNLOAD_FOLDER_RQ | C→S | 下载文件夹请求 |
| 10012 | DOWNLOAD_FILE_RS | S→C | 下载回复(未使用) |
| 10013 | FILE_HEADER_RQ | S→C | 文件头(通知客户端创建文件) |
| 10014 | FILE_HEADER_RS | C→S | 文件头回复(客户端确认) |
| 10015 | ADD_FOLDER_RQ | C→S | 新建文件夹 |
| 10016 | ADD_FOLDER_RS | S→C | 新建文件夹回复 |
| 10017 | QUICK_UPLOAD_RS | S→C | 秒传回复 |
| 10018 | SHARE_FILE_RQ | C→S | 分享文件请求(柔性数组) |
| 10019 | SHARE_FILE_RS | S→C | 分享文件回复 |
| 10020 | MY_SHARE_RQ | C→S | 获取个人分享 |
| 10021 | MY_SHARE_RS | S→C | 个人分享列表(柔性数组) |
| 10022 | GET_SHARE_RQ | C→S | 通过分享码获取 |
| 10023 | GET_SHARE_RS | S→C | 获取分享回复 |
| 10024 | FOLDER_HEADER_RQ | S→C | 文件夹头(通知客户端创建目录) |
| 10025 | DELETE_FILE_RQ | C→S | 删除请求(柔性数组) |
| 10026 | DELETE_FILE_RS | S→C | 删除回复 |
| 10027 | CHANGE_NAME_RQ | C→S | 修改昵称 |
| 10028 | CHANGE_NAME_RS | S→C | 修改昵称回复 |
| 10029 | CONTINUE_DOWNLOAD_RQ | C→S | 下载续传 |
| 10030 | CONTINUE_UPLOAD_RQ | C→S | 上传续传 |
| 10031 | CONTINUE_UPLOAD_RS | S→C | 上传续传回复 |

---

## 面试常见追问

### Q1: 如何保证文件传输的可靠性？
**A**: 停等协议+错误回退。发送方发一块→等对方确认→再发下一块。服务端写入失败 `lseek` 回退，客户端收到失败 `fseek` 回退重读。MD5 在整个文件传输完成后验证完整性。

### Q2: 为什么用 EPOLLONESHOT？
**A**: 多线程线程池中，同一 socket 可能被多个线程并发处理，EPOLLONESHOT 保证一次事件只由一个线程处理，处理完重新注册，避免数据竞争。

### Q3: 大文件传输如何处理？
**A**: 当前设计 `FileInfo::size` 为 32 位 int，单文件上限约 2GB。4096 字节分块传输，通过 timestamp 跟踪每个传输任务。如需支持更大文件可改为 64 位并增加分片机制。

### Q4: 为什么客户端和服务端各有一份 packdef.h？
**A**: 客户端用 Qt/Windows，服务端用纯 C++/Linux，构建体系不同。协议定义需要手动保持同步，这是 C++ 项目的常见做法。改进方向是使用 protobuf 或统一协议定义生成工具。

### Q5: 如何防止粘包？
**A**: 自定义应用层协议：先发 4 字节包长度（网络字节序），再发实际数据。接收方先读 4 字节得到长度，再按长度精确接收。不使用分隔符方案（因为传输二进制文件内容可能包含任意字节）。

### Q6: 秒传的安全性如何保证？
**A**: MD5 已足够用于去重判断（非安全场景）。若需防碰撞攻击，可改用 SHA-256。此外 `f_state=1` 确保只有完整上传的文件才能被秒传引用。

### Q7: 程序崩溃后如何恢复？
**A**: 客户端 SQLite 持久化了上传/下载任务。登录时 `InitDatabase()` 自动加载未完成任务，设置 `isPause=1`（暂停状态），用户可手动点击"开始"触发续传流程。上传续传发 CONTINUE_UPLOAD_RQ 询问服务端进度，下载续传根据本地文件大小确定进度直接续传。

### Q8: 服务端如何支持高并发？
**A**: Epoll LT + 线程池（最多 200 线程）+ EPOLLONESHOT 保证线程安全。接收和处理分离在不同线程。MySQL 操作通过 pthread_mutex 串行化。管理线程自动扩缩容适配负载。
