# 秒传硬链接方案 — 完整改动指南

## 背景

秒传时，服务端只在数据库里给新用户插入 `t_user_file` 关系记录，但不在新用户目录下创建文件。因为物理文件只存在原始上传者的目录里。

新用户点击播放视频时，URL 里的路径指向的是**新用户自己的目录**，文件不存在，播放失败。

## 方案：秒传时创建硬链接（hard link）

硬链接的特点是：多个路径指向同一个 inode，共享同一份数据。不占额外磁盘空间。

---

## 改动清单

只在服务端改，客户端和 Nginx 完全不动。

| 文件 | 位置 | 改什么 |
|------|------|--------|
| `clogic.cpp` | `dealUploadFileRq`（秒传分支） | 查 `f_path` + 创建硬链接 |
| `clogic.cpp` | `DeleteFile` | f_count 归零时 unlink 所有硬链接 |
| `clogic.cpp` | 文件顶部或尾部 | 新增 `CreateDirRecursive` 工具函数 |
| `clogic.cpp` | 文件顶部 | 新增 `#include` |

---

## 改动一：秒传分支 — 创建硬链接

**位置**：`NetDisk_Server/src/clogic.cpp`，函数 `dealUploadFileRq`

### 步骤 1：修改 SQL 查询，多取一个 f_path 字段

找到这行（大约第 171 行）：

```cpp
sprintf( sqlbuf , "select f_id from t_file where f_MD5 = '%s' and f_state = 1;" , rq->md5 );
```

改成：

```cpp
sprintf( sqlbuf , "select f_id, f_path from t_file where f_MD5 = '%s' and f_state = 1;" , rq->md5 );
```

下面那行 `m_sql->SelectMysql( sqlbuf , 1 , lstRes )` 里的 `1` 改成 `2`：

```cpp
// 改前
bool res = m_sql->SelectMysql( sqlbuf , 1 , lstRes );

// 改后
bool res = m_sql->SelectMysql( sqlbuf , 2 , lstRes );
```

### 步骤 2：读出 f_path，创建硬链接

找到秒传分支的代码块（大约第 179-200 行），整个替换：

**原代码**：
```cpp
        if( lstRes.size() > 0 ){//已上传 查到了
            std::cout<<"需要秒传"<<endl;;
            int fileid = stoi( lstRes.front() ); lstRes.pop_front();

            //写入用户文件关系 由于有触发器 文件引用计数自动+1
            sprintf( sqlbuf , "insert into t_user_file ( u_id , f_id , f_dir , f_name , f_uploadtime ) values( %d , %d , '%s' , '%s' , '%s' );" ,
            rq->userid , fileid , rq->dir , rq->fileName , rq->time );

            res = m_sql->UpdataMysql( sqlbuf );
            if( !res ){
                printf( "update fail:%s\n" , sqlbuf );
            }

            //写回复包 客户端收到之后 就更新列表
            STRU_QUICK_UPLOAD_RS rs;
            rs.result = 1;
            rs.timestamp = rq->timestamp;
            rs.userid = rq->userid;
            //发送
            SendData( clientfd , (char*)&rs ,sizeof(rs) );
            //返回
            return;
        }
```

**替换为**：
```cpp
        if( lstRes.size() > 0 ){//已上传 查到了
            std::cout<<"需要秒传"<<endl;;
            int fileid = stoi( lstRes.front() ); lstRes.pop_front();
            string srcPath = lstRes.front(); lstRes.pop_front();        // ★ 取原始文件路径

            //写入用户文件关系 由于有触发器 文件引用计数自动+1
            sprintf( sqlbuf , "insert into t_user_file ( u_id , f_id , f_dir , f_name , f_uploadtime ) values( %d , %d , '%s' , '%s' , '%s' );" ,
            rq->userid , fileid , rq->dir , rq->fileName , rq->time );

            res = m_sql->UpdataMysql( sqlbuf );
            if( !res ){
                printf( "update fail:%s\n" , sqlbuf );
            }

            // ★★★ 新增：创建硬链接到新用户的目录 ★★★
            char dstPath[1000] = "";
            sprintf( dstPath , "%s%d%s%s" , DEF_PATH , rq->userid , rq->dir , rq->md5 );

            // 确保目标目录存在（如 /home/colin/NetDisk/2/videos/）
            string dstDir = string(DEF_PATH) + to_string(rq->userid) + string(rq->dir);
            CreateDirRecursive( dstDir );

            // link(源文件, 目标路径)
            if ( link( srcPath.c_str() , dstPath ) == 0 ) {
                cout << "硬链接成功: " << srcPath << " -> " << dstPath << endl;
            } else {
                // 失败不阻塞秒传，只打日志
                // EEXIST(17): 目标已存在 → 忽略
                // 其他错误: 打印 errno 方便排查
                printf( "硬链接失败 errno=%d: %s -> %s\n" , errno , srcPath.c_str() , dstPath );
            }

            //写回复包 客户端收到之后 就更新列表
            STRU_QUICK_UPLOAD_RS rs;
            rs.result = 1;
            rs.timestamp = rq->timestamp;
            rs.userid = rq->userid;
            //发送
            SendData( clientfd , (char*)&rs ,sizeof(rs) );
            //返回
            return;
        }
```

---

## 改动二：删除文件 — 清理所有硬链接

**位置**：`NetDisk_Server/src/clogic.cpp`，函数 `DeleteFile`

**原因**：硬链接让 inode 有多个目录入口。`f_count` 归零时只 `unlink` 原始路径不够，其他硬链接会变成孤儿文件（磁盘泄露）。

**原代码**（大约第 1067-1090 行）：
```cpp
//删除文件
void CLogic::DeleteFile( int userid , int fileid , string dir , string path )
{
    //删除用户文件对应的关系
    char sqlbuf[1000] = "";
    sprintf( sqlbuf , "delete from t_user_file where u_id = %d and f_id = %d and f_dir = '%s';" , userid , fileid , dir.c_str() );
    bool res = m_sql->UpdataMysql( sqlbuf );
    if(!res)
    {
        cout << "delete fail:"<<sqlbuf <<endl;return;
    }

    //再次查询 id 看能不能找到数据库记录 , 如果不能 , 删除本地文件
    sprintf( sqlbuf , "select f_id from t_file where f_id = %d" , fileid );

    list<string> lst;
    res = m_sql->SelectMysql( sqlbuf , 1 , lst );
    if(!res)
    {
        cout << "SelectMysql fail:"<<sqlbuf <<endl;return;
    }
    if( lst.size() == 0 ){
        unlink( path.c_str() );  // 文件io 删除文件
    }
}
```

**替换为**：
```cpp
//删除文件
void CLogic::DeleteFile( int userid , int fileid , string dir , string path )
{
    char sqlbuf[1000] = "";

    // ★★★ 新增：删关系之前，先判断这是不是最后一个引用 ★★★
    //         如果是最后一个，提前查出所有用户的路径，后面全部 unlink
    bool isLastRef = false;
    string fileMd5;
    {
        sprintf( sqlbuf , "select f_count, f_MD5 from t_file where f_id = %d" , fileid );
        list<string> lstTmp;
        if( m_sql->SelectMysql( sqlbuf , 2 , lstTmp ) && lstTmp.size() >= 2 ) {
            int count = stoi( lstTmp.front() ); lstTmp.pop_front();
            fileMd5 = lstTmp.front();
            isLastRef = ( count == 1 );   // f_count=1，删完当前用户就归零
        }
    }

    // ★★★ 如果是最后一个引用，查出所有 t_user_file 记录，
    //     用于重建每个用户的硬链接路径
    list<string> allPaths;
    if ( isLastRef ) {
        sprintf( sqlbuf ,
            "select u_id, f_dir from t_user_file where f_id = %d;" , fileid );
        list<string> lstUserDir;
        if( m_sql->SelectMysql( sqlbuf , 2 , lstUserDir ) ) {
            while ( lstUserDir.size() >= 2 ) {
                int uid = stoi( lstUserDir.front() ); lstUserDir.pop_front();
                string fdir = lstUserDir.front(); lstUserDir.pop_front();
                char p[1000];
                sprintf( p , "%s%d%s%s" , DEF_PATH , uid , fdir.c_str() , fileMd5.c_str() );
                allPaths.push_back( string(p) );
            }
        }
    }

    // --- 以下是原逻辑：删除用户文件关系 ---
    sprintf( sqlbuf , "delete from t_user_file where u_id = %d and f_id = %d and f_dir = '%s';" , userid , fileid , dir.c_str() );
    bool res = m_sql->UpdataMysql( sqlbuf );
    if(!res)
    {
        cout << "delete fail:"<<sqlbuf <<endl;return;
    }

    // 再次查询 id 看能不能找到数据库记录 , 如果不能 , 删除本地文件
    sprintf( sqlbuf , "select f_id from t_file where f_id = %d" , fileid );

    list<string> lst;
    res = m_sql->SelectMysql( sqlbuf , 1 , lst );
    if(!res)
    {
        cout << "SelectMysql fail:"<<sqlbuf <<endl;return;
    }
    if( lst.size() == 0 ){
        // ★★★ 改后：unlink 所有硬链接，不只是原始路径 ★★★
        if ( isLastRef && !allPaths.empty() ) {
            for ( auto &p : allPaths ) {
                if ( unlink( p.c_str() ) == 0 ) {
                    cout << "unlink success: " << p << endl;
                } else {
                    printf( "unlink fail errno=%d: %s\n" , errno , p.c_str() );
                }
            }
        } else {
            // 兼容旧逻辑（非秒传场景，只有一个路径）
            unlink( path.c_str() );
        }
    }
}
```

---

## 改动三：新增工具函数 `CreateDirRecursive`

**位置**：`NetDisk_Server/src/clogic.cpp`，放在文件顶部 `#define DEF_PATH` 下面（大约第 25 行之后），或者文件尾部。建议放 `#define DEF_PATH` 下面。

```cpp
// ★★★ 新增：递归创建目录（类似 mkdir -p） ★★★
// 用于秒传时为目标用户创建嵌套目录结构
#include <errno.h>
#include <string.h>    // strerror

static void CreateDirRecursive( const string &fullPath )
{
    size_t pos = 1;   // 跳过开头的 '/'
    while ( ( pos = fullPath.find( '/' , pos ) ) != string::npos )
    {
        string subPath = fullPath.substr( 0 , pos );
        mkdir( subPath.c_str() , 0755 );   // 已存在会返回 -1，errno=EEXIST，忽略
        pos++;
    }
    mkdir( fullPath.c_str() , 0755 );
}
```

> **注意**：如果你的 clogic.cpp 文件顶部还没有 `#include <errno.h>` 和 `#include <string.h>`，需要手动加上。可以先不急着加，编译报错再补。

---

## 改动四（如需要）：添加头文件

**位置**：`NetDisk_Server/src/clogic.cpp`，文件最顶部

如果编译时报 `errno` 或 `strerror` 未定义，在文件顶部 `#include "clogic.h"` 下面加上：

```cpp
#include <errno.h>
#include <string.h>
```

---

## 验证方法

服务端代码改完后，重新编译：

```bash
cd NetDisk_Server
make
```

测试步骤：

```bash
# 1. 启动服务端
./NetDisk_Server

# 2. User A（uid=1）上传一个视频文件 → 正常上传
# 3. User B（uid=2）上传同一个视频文件 → 应触发秒传

# 4. 在服务器上检查硬链接
ls -li /home/colin/NetDisk/1/videos/
ls -li /home/colin/NetDisk/2/videos/
# inode 号（第一列）应该相同，link count（第三列）应该 ≥ 2

# 5. 用 stat 确认
stat /home/colin/NetDisk/1/videos/文件md5
stat /home/colin/NetDisk/2/videos/文件md5
# 输出的 Inode 相同，Links 显示为 2
```

---

## 注意事项

1. **硬链接不能跨文件系统**。如果 `/home/colin/NetDisk/` 跨了多个分区，`link()` 会返回 `EXDEV`（errno=18）。正常一台服务器的 NetDisk 目录都在同一个分区下，不会出现这个问题。

2. **硬链接失败不阻塞秒传**。即使 `link()` 调用失败，数据库关系已经建立了，秒传本身是成功的。失败只影响新用户播放视频（路径下无文件），而原始上传者不受影响。极端情况下可以用日志监控 errno。

3. **删除顺序很重要**。改动二中，必须在 `delete from t_user_file` **之前**查出所有路径（因为删了之后查不到当前用户了）。代码已经按这个顺序写的。

4. **`f_count` 和硬链接引用计数的关系**：
   - DB 的 `f_count`：记录有多少用户在 `t_user_file` 中有这个文件的引用
   - 文件系统的 link count：记录 inode 有多少个目录入口（硬链接数）
   - 正常情况这两个数字应该相等。`f_count` 归零时，所有硬链接都被 unlink，inode 释放。
