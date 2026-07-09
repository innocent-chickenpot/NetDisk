# MD5 优化与弊端分析

---

## 一、MD5 在项目中的两个用途

### 用途 1：密码哈希（登录/注册）

**代码位置**：[ckernel.cpp:206-216](NetDisk_Client/ckernel.cpp#L206-L216)

```cpp
#define MD5_KEY "1234"

static std::string getMD5(QString val) {
    QString str = QString("%1_%2").arg(val).arg(MD5_KEY);  // 密码_1234
    MD5 md(str.toStdString());
    return md.toString();
}
```

**使用场景**：注册时对密码做 `MD5(password + "_1234")`，存入数据库 `t_user.u_password`；登录时对输入密码同样处理后与数据库比对。

### 用途 2：文件内容哈希（秒传判断）

**代码位置**：[ckernel.cpp:232-255](NetDisk_Client/ckernel.cpp#L232-L255)

```cpp
static std::string getFileMD5(QString path) {
    FILE* pFile = fopen(buf, "rb");
    MD5 md;
    do {
        len = fread(buf, 1, 1000, pFile);
        md.update(buf, len);           // 流式计算，分块读取
        QCoreApplication::processEvents();  // 防止 UI 卡顿
    } while (len > 0);
    return md.toString();
}
```

**使用场景**：上传文件前客户端计算 MD5，发送给服务端，服务端查 `t_file` 表判断是否可以秒传。

---

## 二、MD5 的弊端

### 2.1 碰撞攻击（Collision Attack）—— 威胁文件秒传

**什么是碰撞**：找到两个不同的输入，产生相同的 MD5 输出。

```
MD5(文件A) = d41d8cd98f00b204e9800998ecf8427e
MD5(文件B) = d41d8cd98f00b204e9800998ecf8427e   ← 内容不同，MD5 相同
```

**现状**：2004 年王小云教授团队首次公开 MD5 碰撞攻击方法。现在用普通 PC 几秒内就能构造一对碰撞文件。Google 在 2017 年用 SHA-1 也演示了实际碰撞（SHA-1 的碰撞比 MD5 更难，但已被攻破）。

**对项目的影响**：

攻击者可以精心构造两个内容不同但 MD5 相同的文件。例如：
- 文件 A：正常文档，已上传到服务端（`f_state=1`）
- 文件 B：恶意文件（如病毒），MD5 与文件 A 相同

当其他用户上传文件 B 时，服务端秒传判断命中文件 A，用户得到的"文件 B"实际指向文件 A 的物理副本——**恶意文件被替换为正常文件**。反之，也可以让正常文件秒传到恶意文件的路径上。

**风险等级**：低。需要精心构造输入，普通用户文件碰撞概率约 2^128 分之一，可忽略。但在高安全性场景（如金融、医疗）不可接受。

### 2.2 彩虹表攻击（Rainbow Table）—— 威胁密码安全

**什么是彩虹表**：预先计算大量常见密码的 MD5 哈希值，做成查找表。拿到数据库中的哈希值后，直接查表反推出原始密码。

```
彩虹表（部分）：
  "123456"       → e10adc3949ba59abbe56e057f20f883e
  "password"     → 5f4dcc3b5aa765d61d8327deb882cf99
  "admin_1234"   → （攻击者预先计算好）
```

**对项目的影响**：

项目使用硬编码盐 `"1234"`（[ckernel.cpp:206](NetDisk_Client/ckernel.cpp#L206)），所有用户的盐相同。攻击者只需要针对 `xxx_1234` 这个固定模式预计算彩虹表，就能批量破解所有用户密码。

**风险等级**：高。数据库一旦泄露（SQL 注入、备份泄露等），所有用户密码都能被快速反推。

### 2.3 暴力破解成本低

MD5 设计初衷是快速计算（checksum 场景），计算一次 MD5 耗时约微秒级。这意味着攻击者每秒可以尝试数十亿次密码猜测：

```
GPU 暴力破解速度：
  MD5    → ~100 亿次/秒（单张高端 GPU）
  bcrypt → ~3 万次/秒（同等硬件）
```

MD5 比 bcrypt 快约 30 万倍，暴力破解成本极低。

### 2.4 无盐值随机性

当前项目的盐是硬编码的 `"1234"`（[ckernel.cpp:206](NetDisk_Client/ckernel.cpp#L206)）：

```cpp
#define MD5_KEY "1234"
```

所有用户使用同一个盐，意味着：
- 相同密码的用户，哈希值完全相同（可批量破解）
- 攻击者知道盐值后，彩虹表可精确针对该盐值预计算
- 盐的价值（增加随机性）完全丧失

### 2.5 哈希长度不足

MD5 输出 128 位（32 个十六进制字符），搜索空间为 2^128。虽然目前无法穷举，但相比 SHA-256 的 2^256 空间，安全性低得多。随着量子计算的发展，128 位的安全裕度可能不足。

---

## 三、优化方案

### 3.1 密码哈希：MD5 → bcrypt

#### 为什么选 bcrypt

| 特性 | MD5 | bcrypt |
|------|-----|--------|
| 设计目标 | 快速校验和 | 专门用于密码存储 |
| 计算速度 | 微秒级（太快） | 约 100ms（故意慢） |
| 盐值 | 需手动管理 | 自动生成随机盐，嵌入哈希值中 |
| 成本因子 | 无 | 可调节（work factor），随硬件进步可增大 |
| 暴力破解速度 | ~100 亿次/秒/GPU | ~3 万次/秒/GPU |
| 输出长度 | 128 位 | 184 位（含盐和成本因子） |

#### bcrypt 的工作原理

bcrypt 的哈希结果格式：`$2b$12$salt22chars/hash31chars`

```
$2b$  → 版本号
$12$  → 成本因子（2^12 = 4096 轮计算）
salt  → 22 字符随机盐（自动生成，每个用户不同）
hash  → 31 字符哈希值
```

盐值自动嵌入哈希结果中，验证时自动提取，无需单独存储。

#### 项目改造方案

**客户端**（注册/登录）：

```cpp
// 改前：
#define MD5_KEY "1234"
static std::string getMD5(QString val) {
    QString str = QString("%1_%2").arg(val).arg(MD5_KEY);
    MD5 md(str.toStdString());
    return md.toString();
}

// 改后（使用 libbcrypt 库）：
#include "bcrypt.h"
static std::string hashPassword(QString password) {
    return bcrypt_hashpw(password.toStdString().c_str(), bcrypt_gensalt(12));
}
static bool verifyPassword(QString password, QString hash) {
    return bcrypt_checkpw(password.toStdString().c_str(), hash.toStdString().c_str()) == 0;
}
```

**服务端**（验证）：

```cpp
// 改前：
if (strcmp(strPassword.c_str(), rq->password) != 0) {
    rs.result = password_error;
}

// 改后：
if (!verifyPassword(rq->password, strPassword)) {
    rs.result = password_error;
}
```

**协议变化**：密码字段从固定 32 字符 MD5 扩展为 60 字符 bcrypt 哈希。

**数据库变化**：`t_user.u_password` 字段长度从 `varchar(32)` 扩展为 `varchar(60)`。

### 3.2 文件哈希：MD5 → SHA-256

#### 为什么选 SHA-256

| 特性 | MD5 | SHA-256 |
|------|-----|---------|
| 输出长度 | 128 位（32 字符） | 256 位（64 字符） |
| 碰撞攻击 | 已被攻破（秒级） | 目前无实用碰撞攻击 |
| 计算速度 | 极快 | 较快（约慢 30-50%） |
| 搜索空间 | 2^128 | 2^256 |

#### 项目改造方案

**客户端**：替换 `getFileMD5()` 为 `getFileSHA256()`，使用 OpenSSL 库：

```cpp
#include <openssl/sha.h>

static std::string getFileSHA256(QString path) {
    FILE* pFile = fopen(buf, "rb");
    SHA256_CTX sha256;
    SHA256_Init(&sha256);
    unsigned char hash[SHA256_DIGEST_LENGTH];
    do {
        len = fread(buf, 1, 1000, pFile);
        SHA256_Update(&sha256, buf, len);
        QCoreApplication::processEvents();
    } while (len > 0);
    SHA256_Final(hash, &sha256);

    char hex[65] = "";
    for (int i = 0; i < SHA256_DIGEST_LENGTH; i++)
        sprintf(hex + i*2, "%02x", hash[i]);
    return string(hex);
}
```

**协议变化**：`STRU_UPLOAD_FILE_RQ.md5` 字段从 `char[_MAX_SIZE]` 扩展为 `char[65]`（64 字符 + '\0'）。

**数据库变化**：`t_file.f_MD5` 字段从 `varchar(32)` 扩展为 `varchar(64)`，建议改名为 `f_hash` 以消除歧义。

**服务端秒传判断**：

```cpp
// 改前：
sprintf(sqlbuf, "select f_id from t_file where f_MD5 = '%s' and f_state = 1;", rq->md5);

// 改后：
sprintf(sqlbuf, "select f_id from t_file where f_hash = '%s' and f_state = 1;", rq->hash);
```

### 3.3 改造量评估

| 模块 | 改动内容 | 改动量 |
|------|---------|--------|
| 客户端 `ckernel.cpp` | 替换 `getMD5()` 为 bcrypt，替换 `getFileMD5()` 为 SHA-256 | ~30 行 |
| 客户端 `packdef.h` | 协议字段长度调整 | ~5 行 |
| 服务端 `clogic.cpp` | 秒传 SQL 字段名调整，登录验证改为 bcrypt | ~10 行 |
| 服务端 `packdef.h` | 同步客户端协议变化 | ~5 行 |
| 数据库 | `t_user.u_password` 扩展为 `varchar(60)`，`t_file.f_MD5` 改名 `f_hash` 并扩展为 `varchar(64)` | 2 条 ALTER 语句 |
| 依赖库 | 客户端引入 `libbcrypt`、`OpenSSL` | 配置 .pro 文件 |

---

## 四、优化前后对比

| 维度 | 优化前（MD5） | 优化后（bcrypt + SHA-256） |
|------|-------------|--------------------------|
| 密码存储安全 | 低（硬编码盐 + 彩虹表可破解） | 高（随机盐 + 抗暴力破解） |
| 文件哈希安全 | 低（碰撞已被攻破） | 高（SHA-256 无实用碰撞攻击） |
| 计算开销 | 极低 | 密码哈希 ~100ms（可接受），文件哈希慢 30-50%（可接受） |
| 代码改动量 | — | 约 50 行 + 2 条 SQL |
| 依赖变化 | 无额外依赖 | 需引入 libbcrypt + OpenSSL |

---

## 五、面试回答

> "MD5 在这个项目中有两个用途：密码哈希和文件内容哈希（秒传）。密码哈希的问题是使用了硬编码盐 '1234'，所有用户盐相同，数据库泄露后彩虹表可批量破解。文件哈希的问题是 MD5 碰撞攻击已被攻破，理论上存在恶意文件伪装成合法文件的风险。优化方案是两个场景分开处理：密码用 bcrypt，它自带随机盐、计算成本可调，暴力破解速度比 MD5 慢 30 万倍；文件哈希换 SHA-256，目前没有实用碰撞攻击，计算速度只慢 30-50%。改动量不大，核心就 50 行代码加两个库的引入。"
