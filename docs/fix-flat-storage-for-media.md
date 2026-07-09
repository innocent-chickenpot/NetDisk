# 视频/音频扁平存储 — 完整代码修改方案

## 原理

视频和音频文件的物理路径从 **用户归属** 改为 **内容寻址**：

```
改前: /home/colin/NetDisk/{uid}/{dir}/{md5}
改后: /home/colin/NetDisk/files/{前2位MD5}/{完整MD5}
```

非视频/音频文件（文档、图片等）保持原来的用户目录结构不变。

这样不同用户秒传同一个视频后，磁盘上只有一份文件，所有用户通过相同的扁平 URL 访问。

---

## 改动总览

| 文件 | 位置 | 改动量 |
|------|------|--------|
| `NetDisk_Server/src/clogic.cpp` | `dealUploadFileRq` 函数 | ~20 行 |
| `NetDisk_Server/src/clogic.cpp` | 文件顶部 | ~10 行（工具函数） |
| `NetDisk_Client/ckernel.cpp` | `slot_playVideo` 函数 | 改 1 行 |
| Nginx 配置 | `location /files/` | 改 1 行 |

**不需要改动的部分**（自动兼容）：
- 下载：服务端从 `t_file.f_path` 读文件，扁平路径自动生效
- 删除：`unlink(path)` 用 `f_path` 的值，扁平路径只有一个入口，删了就释放
- 秒传分支：不操作物理文件，不需要改
- 断点续传：读 `f_path` 打开文件，自动兼容

---

## 改动一：服务端 — 上传时按类型选择存储路径

**文件**: `NetDisk_Server/src/clogic.cpp`
**位置**: 函数 `dealUploadFileRq`，找到第 203-224 行

### 1.1 替换路径生成 + 文件打开代码

**原代码**（第 203-224 行）：
```cpp
    //不是秒传
    //文件信息创建  打开文件
    FileInfo *info = new FileInfo;
    char strpath[1000] = "";

    sprintf( strpath , "%s%d%s%s" , DEF_PATH , rq->userid , rq->dir , rq->md5 );
    std::cout<<"用户"<<rq->userid<<"要存储的文件路径为："<<strpath<<std::endl;
    //_DEF_PATH + userid + dir + name-md5
    info->absolutePath = strpath ;// 通过这个 写数据库 打开文件  文件名字 md5
    // 文件名字 md5
    info->dir = rq->dir ;
    info->md5 = rq->md5;
    info->name = rq->fileName;
    info->size = rq->size;
    info->time = rq->time;
    info->type = rq->type;

    //使用linux 文件io 操作
    info->fileFd = open( strpath , O_CREAT| O_WRONLY | O_TRUNC , 00777  );
    if( info->fileFd < 0 ){
        std::cout << "file open fail" << std::endl;
        return;
    }
```

**替换为**：
```cpp
    //不是秒传
    //文件信息创建  打开文件
    FileInfo *info = new FileInfo;
    char strpath[1000] = "";

    // ★ 判断是否是视频/音频文件 → 用扁平存储
    if ( IsMediaFile( rq->fileName ) ) {
        // 视频/音频：扁平路径  files/{前2位MD5}/{完整MD5}
        char subdir[3] = { rq->md5[0], rq->md5[1], '\0' };
        // 确保目录存在
        MediaMkdir( string(DEF_PATH) + "files/" );
        MediaMkdir( string(DEF_PATH) + "files/" + subdir + "/" );
        // 拼接完整路径
        sprintf( strpath, "%sfiles/%c%c/%s",
                 DEF_PATH, rq->md5[0], rq->md5[1], rq->md5 );
    } else {
        // 非视频/音频：保持原样  {uid}/{dir}/{md5}
        sprintf( strpath, "%s%d%s%s",
                 DEF_PATH, rq->userid, rq->dir, rq->md5 );
    }

    std::cout<<"用户"<<rq->userid<<"要存储的文件路径为："<<strpath<<std::endl;
    info->absolutePath = strpath ;
    info->dir = rq->dir ;
    info->md5 = rq->md5;
    info->name = rq->fileName;
    info->size = rq->size;
    info->time = rq->time;
    info->type = rq->type;

    // 使用linux 文件io 操作
    info->fileFd = open( strpath , O_CREAT| O_WRONLY | O_TRUNC , 00777  );
    if( info->fileFd < 0 ){
        std::cout << "file open fail, errno=" << errno
                  << " path=" << strpath << std::endl;
        return;
    }
```

### 1.2 新增两个工具函数

**位置**: `NetDisk_Server/src/clogic.cpp`，放在 `#define DEF_PATH "/home/colin/NetDisk/"` 下面（第 25 行之后），`getNumber()` 函数上面。

```cpp
// ★★★ 新增头文件（如果编译报错再补，一般已有） ★★★
#include <errno.h>
#include <string.h>
#include <sys/stat.h>

// ★ 判断文件是否是视频或音频（只看扩展名） ★
static bool IsMediaFile( const char* fileName )
{
    if ( fileName == NULL || fileName[0] == '\0' ) return false;

    // 找到最后一个 '.'
    const char* dot = strrchr( fileName , '.' );
    if ( dot == NULL ) return false;

    // 转小写
    char ext[16] = {0};
    int i = 0;
    for ( const char* p = dot + 1 ; *p && i < 15 ; p++, i++ ) {
        ext[i] = tolower( *p );
    }

    // 视频扩展名
    if ( strcmp( ext , "mp4"  ) == 0 ) return true;
    if ( strcmp( ext , "mkv"  ) == 0 ) return true;
    if ( strcmp( ext , "avi"  ) == 0 ) return true;
    if ( strcmp( ext , "mov"  ) == 0 ) return true;
    if ( strcmp( ext , "wmv"  ) == 0 ) return true;
    if ( strcmp( ext , "flv"  ) == 0 ) return true;
    if ( strcmp( ext , "webm" ) == 0 ) return true;
    if ( strcmp( ext , "m4v"  ) == 0 ) return true;
    if ( strcmp( ext , "ts"   ) == 0 ) return true;
    if ( strcmp( ext , "rmvb" ) == 0 ) return true;
    if ( strcmp( ext , "3gp"  ) == 0 ) return true;
    if ( strcmp( ext , "m3u8" ) == 0 ) return true;

    // 音频扩展名
    if ( strcmp( ext , "mp3"  ) == 0 ) return true;
    if ( strcmp( ext , "aac"  ) == 0 ) return true;
    if ( strcmp( ext , "flac" ) == 0 ) return true;
    if ( strcmp( ext , "wav"  ) == 0 ) return true;
    if ( strcmp( ext , "ogg"  ) == 0 ) return true;
    if ( strcmp( ext , "wma"  ) == 0 ) return true;
    if ( strcmp( ext , "m4a"  ) == 0 ) return true;
    if ( strcmp( ext , "opus" ) == 0 ) return true;

    return false;
}

// ★ 创建目录（已存在则忽略） ★
static void MediaMkdir( const string& path )
{
    mkdir( path.c_str() , 0755 );
    // 目录已存在时 errno=EEXIST，不管它
}
```

> **注意**：如果文件顶部已经有 `#include <errno.h>` 和 `#include <string.h>` 和 `#include <sys/stat.h>`（一般通过其他头文件间接包含了），就不需要重复加。编译时如果报错再补。

---

## 改动二：客户端 — 视频 URL 存扁平格式

**文件**: `NetDisk_Client/ckernel.cpp`
**位置**: 函数 `CKernel::slot_playVideo`，大约第 1345 行

**原代码**：
```cpp
    // 2. 用 QUrl 构建 URL（磁盘文件用 MD5 命名，不是原始文件名）
    QString path = "/files/" + QString::number(m_id) + dir + fileMd5;
```

**替换为**：
```cpp
    // 2. 用 QUrl 构建 URL（视频用扁平存储: /files/{前2位MD5}/{完整MD5}）
    QString path = "/files/" + fileMd5.mid(0, 2) + "/" + fileMd5;
```

> URL 示例：
> `http://192.168.1.100:8080/files/d4/d41d8cd98f00b204e9800998ecf8427e?md5=xxx&ts=xxx&uid=1`

---

## 改动三：Nginx — alias 指向 files 目录

**文件**: nginx 配置文件（如 `/usr/local/nginx/conf/nginx.conf`）

**原配置**：
```nginx
location /files/ {
    alias /home/colin/NetDisk/;

    secure_link $arg_md5,$arg_ts;
    secure_link_md5 "$arg_ts$arg_uid NetDisk_Secret_Key";

    if ($secure_link = "") { return 403; }
    if ($secure_link = "0") { return 410; }
}
```

**替换为**：
```nginx
location /files/ {
    alias /home/colin/NetDisk/files/;   # ★ 指向视频扁平目录，不是用户根目录

    secure_link $arg_md5,$arg_ts;
    secure_link_md5 "$arg_ts$arg_uid NetDisk_Secret_Key";

    if ($secure_link = "") { return 403; }
    if ($secure_link = "0") { return 410; }
}
```

修改后测试并重载：
```bash
sudo /usr/local/nginx/sbin/nginx -t
sudo /usr/local/nginx/sbin/nginx -s reload
```

---

## 改动四（可选）：已有视频文件的迁移脚本

如果服务端已有视频文件，需要把它们从旧路径迁移到新的扁平路径：

```bash
#!/bin/bash
# migrate-videos.sh — 一次性迁移

DEF_PATH="/home/colin/NetDisk"
FLAT_DIR="$DEF_PATH/files"

mkdir -p "$FLAT_DIR"

# 遍历所有用户目录
for user_dir in "$DEF_PATH"/*/; do
    uid=$(basename "$user_dir")
    [[ "$uid" == "files" ]] && continue
    [[ ! "$uid" =~ ^[0-9]+$ ]] && continue

    find "$user_dir" -type f | while read oldpath; do
        md5=$(basename "$oldpath")
        subdir="${md5:0:2}"
        newpath="$FLAT_DIR/$subdir/$md5"

        mkdir -p "$FLAT_DIR/$subdir"

        if [ -f "$newpath" ]; then
            # 目标已存在（重复视频），旧位置删掉
            rm "$oldpath"
            echo "去重: $oldpath"
        else
            mv "$oldpath" "$newpath"
            echo "迁移: $oldpath -> $newpath"
        fi
    done
done

echo "迁移完成！现在更新数据库中的 f_path..."
echo "请手动执行 MySQL:"
echo "  UPDATE t_file SET f_path = CONCAT('$DEF_PATH/files/', SUBSTRING(f_MD5,1,2), '/', f_MD5)"
echo "  WHERE f_type = 'file'"
echo "    AND (f_path LIKE '%.mp4'  OR f_path LIKE '%.mkv'  OR f_path LIKE '%.avi'"
echo "         OR f_path LIKE '%.mov' OR f_path LIKE '%.wmv'  OR f_path LIKE '%.flv'"
echo "         OR f_path LIKE '%.mp3'  OR f_path LIKE '%.aac'  OR f_path LIKE '%.flac');"
```

> **警告**：迁移前先停服，或者确保没有正在进行的上传任务。迁移后需要更新 MySQL 中 `t_file.f_path` 字段。上面那句 SQL 里的扩展名列表需要和你实际用到的对齐。

---

## 验证步骤

### 1. 编译服务端
```bash
cd NetDisk_Server
make clean && make
```

### 2. 编译客户端（Qt）
在 Qt Creator 中重新构建。

### 3. 测试流程
```bash
# Step 1: User A (uid=1) 上传 video.mp4
# → 服务端日志应输出: 用户1要存储的文件路径为：/home/colin/NetDisk/files/d4/d41d8cd9...

# Step 2: 检查磁盘
ls -la /home/colin/NetDisk/files/d4/
# 应有: d41d8cd98f00b204e9800998ecf8427e

# Step 3: User B (uid=2) 上传同一个 video.mp4
# → 服务端日志应输出: 需要秒传
# → 磁盘不变，DB 里 t_user_file 多一条记录，t_file.f_count 变为 2

# Step 4: User B 点击播放
# → 客户端生成的 URL: http://ip:8080/files/d4/d41d8cd9...?md5=...
# → Nginx 映射到: /home/colin/NetDisk/files/d4/d41d8cd9...
# → 200 OK ✅

# Step 5: User A 删除视频
# → f_count 2→1，t_file 记录还在，不触发 unlink ✅

# Step 6: User B 也删除
# → f_count 1→0，触发器删 t_file
# → unlink("/home/colin/NetDisk/files/d4/d41d8cd9...")
# → 文件释放 ✅

# Step 7: 非视频文件上传
# → 路径仍是 /home/colin/NetDisk/1/docs/xxx（保持目录隔离） ✅
```

---

## 需要注意的点

1. **非视频文件的路径不变**。`IsMediaFile` 只对视频/音频返回 true，其他文件走原来的 `{uid}/{dir}/{md5}` 路径。

2. **下载不受影响**。`dealDownloadFileRq` 和 `dealContinueDownloadRq` 都是从 `t_file.f_path` 读路径、`open()` 打开文件，扁平路径自动兼容。

3. **删除不受影响**。`DeleteFile` 用 `unlink(path)`，`path` 来自 `t_file.f_path`。扁平路径只有一个入口，删了就释放。不需要改任何删除逻辑。

4. **秒传不受影响**。秒传只插 `t_user_file` 记录，不操作物理文件。但对于视频文件，首次上传已经存到扁平路径了，秒传用户直接复用。

5. **Nginx 的 location 仍然叫 `/files/`**。虽然 URL 路径变了（从 `/files/{uid}/{dir}/{md5}` 变成 `/files/{前2位}/{md5}`），但 Nginx 的 location 还是 `/files/`，alias 改成指向 `files/` 目录即可。

6. **中途上线需要迁移**。如果服务器上已有视频文件，需要跑改动四的迁移脚本。如果还没有用户数据，不需要迁移。
