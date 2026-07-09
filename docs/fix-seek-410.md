# 进度条拖动跳转失败修复方案

## 问题现象

拖动进度条后，视频无法跳转，进度条弹回原位，视频卡顿，大量错误输出：
```
HTTP error 410 Gone
partial file
```

## 根因分析

nginx `secure_link` 模块把 URL 参数 `ts` 当作 **token 过期时间戳**：

```
打开视频: ts = 当前时间(1000) → nginx: 1000 >= 1000 → 有效 ✓
拖动进度: ts = 1000           → nginx: 1050 > 1000   → 过期 → 410 Gone ✗
```

FFmpeg seek 时发起新 HTTP Range 请求，nginx 因 token 过期拒绝服务，导致无限重试。

## 解决方案

`ts` 改为未来时间戳，让 token 在播放期间始终有效。

**文件**：`NetDisk_Client/ckernel.cpp`

**修改**（1 行）：
```cpp
// 修改前：
int ts = (int)QDateTime::currentSecsSinceEpoch();

// 修改后：
int ts = (int)QDateTime::currentSecsSinceEpoch() + 86400;  // 24小时内有效
```

服务端 nginx 配置无需改动。
