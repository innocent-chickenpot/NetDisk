# Nginx Secure Link 鉴权排坑记录

## 最终方案

**公式（两边统一）：** `base64(MD5(时间戳 + 用户ID + " 密钥"))`

**nginx 配置：**
```nginx
location /files/ {
    alias /home/colin/NetDisk/;

    secure_link $arg_md5,$arg_ts;
    secure_link_md5 "$arg_ts$arg_uid NetDisk_Secret_Key";

    if ($secure_link = "") { return 403; }   # MD5 不匹配
    if ($secure_link = "0") { return 410; }   # 链接过期
}
```

**客户端（Qt C++）：**
```cpp
int ts = (int)QDateTime::currentSecsSinceEpoch();
QString raw = QString::number(ts) + QString::number(m_id) + " NetDisk_Secret_Key";
MD5 md5(raw.toStdString());
QByteArray digest((const char*)md5.digest(), 16);
QString token = QString::fromLatin1(
    digest.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
// URL: http://IP:8080/files/<uid>/<path>?md5=<token>&ts=<ts>&uid=<uid>
```

---

## 排坑过程

### 坑一：nginx 未启动

编译完 nginx 后没有手动启动，`ps aux | grep nginx` 发现没有进程。

**解决：** `sudo /usr/local/nginx/sbin/nginx`

---

### 坑二：`root` 与 `alias` 的区别

nginx 配置中用了 `root /home/colin/NetDisk`，访问 `/files/1/test.mp4` 时实际找的是 `/home/colin/NetDisk/files/1/test.mp4`，路径多了一层 `/files/`。

**解决：** `location /files/` 内改用 `alias /home/colin/NetDisk/`，alias 末尾斜杠不能省。

---

### 坑三：测试 URL 以 `/` 结尾

用 `curl http://localhost:8080/files/1/` 测试时一直返回 403，实际是 nginx 把 `/files/1/` 当目录请求，没有 index 文件，核心 nginx 返回 403，与 secure_link 无关。

**解决：** 用具体文件路径测试，如 `curl http://localhost:8080/files/1/test.mp4?md5=...`。

---

### 坑四：MD5 编码格式错误（根本原因）

**现象：** 公式明明对了（空格、顺序都正确），始终返回 403。

**原因：** 我们一直用**十六进制字符串**（32 个字符，如 `4133c80442e75bde625b2e7cb95dacee`），但 nginx `secure_link` 模块期望的是 **base64-url-safe 编码**（~22 个字符，如 `QTPIBELnW95iWy58uV2s7g`）。

nginx secure_link 内部的比较流程：

```
MD5(raw) → 16 字节二进制 → base64 → URL-safe  → 与 URL 参数 md5 比较
```

我们传的是 hex 字符串，长度和格式都不对，永远匹配不上。

客户端错误写法：
```cpp
QString token = md5.toString().c_str();  // 十六进制，nginx 不认
```

正确写法：
```cpp
QByteArray digest((const char*)md5.digest(), 16);
QString token = QString::fromLatin1(
    digest.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
```

**验证方法（服务器端）：**
```bash
# hex 方式 → 不匹配，403
echo -n "raw字符串" | md5sum

# base64 方式 → 正确，200
echo -n "raw字符串" | openssl md5 -binary | openssl base64 | tr '+/' '-_' | tr -d '='
```

---

### 坑五：nginx 变量名粘连

nginx 配置中 `$arg_ts$arg_uidNetDisk_Secret_Key` 会被解析为变量 `$arg_uidNetDisk_Secret_Key`（一个不存在的变量），因为 nginx 变量名贪婪匹配。

**解决：** 在 `$arg_uid` 后加空格形成自然分隔，空格本身作为密钥字符串的一部分：

```nginx
secure_link_md5 "$arg_ts$arg_uid NetDisk_Secret_Key";
```

客户端对应：
```cpp
QString raw = QString::number(ts) + QString::number(m_id) + " NetDisk_Secret_Key";
//                                                                 ↑ 注意这个空格
```

---

### 错误码含义

| HTTP 状态码 | `$secure_link` 值 | 含义 |
|:---|:---|:---|
| 200 | 非空 | MD5 匹配，未过期 |
| 403 | `""` | MD5 不匹配，链接被篡改 |
| 410 | `"0"` | MD5 匹配但时间戳已过期 |

---

## 测试命令速查

```bash
# 生成正确的 md5 参数
ts=$(date +%s)
uid=1
md5=$(echo -n "${ts}${uid} NetDisk_Secret_Key" | openssl md5 -binary | openssl base64 | tr '+/' '-_' | tr -d '=')

# 正确鉴权 → 200
curl -I "http://localhost:8080/files/1/test.mp4?md5=$md5&ts=$ts&uid=$uid"

# 错误 md5 → 403
curl -I "http://localhost:8080/files/1/test.mp4?md5=wronghash"

# 过期链接 → 410（用很老的 ts）
curl -I "http://localhost:8080/files/1/test.mp4?md5=$md5&ts=1000000000&uid=1"

# 检查 nginx 运行状态
ps aux | grep nginx

# 测试配置语法
sudo /usr/local/nginx/sbin/nginx -t

# 重载配置
sudo /usr/local/nginx/sbin/nginx -s reload

# 查看错误日志
sudo tail -20 /usr/local/nginx/logs/error.log
```
