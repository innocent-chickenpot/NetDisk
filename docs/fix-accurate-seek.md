# 精准 Seek — 预解码跳过方案

日期：2026-07-03 | 状态：待审批

## 问题

`av_seek_frame` 只能跳到最近的关键帧（I帧），对于 P 帧和 B 帧无法直接定位。拖进度条跳转不精确。

## 方案

方案 A：预解码跳过。Seek 到目标位置之前的 I 帧，解码但不显示，直到 PTS ≥ 目标位置。

```
用户拖到 8.5 秒
  → av_seek_frame 跳到 8.0 秒的 I 帧
  → 逐帧解码：8.0, 8.1, 8.2, 8.3, 8.4
     ↑ 这些帧被丢弃（不显示、不发声）
  → 8.5 秒帧 PTS ≥ target → 开始正常显示和播放
```

## 原理

| 组件 | 行为 |
|------|------|
| `av_seek_frame` | 不变，仍用 `AVSEEK_FLAG_BACKWARD` 跳到目标前最近的 I 帧 |
| video_thread | 解码后检查 PTS，< target 则丢弃不送 UI |
| audio_decode_frame | 解码后检查 PTS，< target 则丢弃返回静音 |
| run() seek 处理 | 设置 `seeking=1` + `seek_target_pts` |

## 修改清单

### 文件 1：`videoplayer.h`

VideoState 新增两个字段：

| 字段 | 类型 | 说明 |
|------|------|------|
| `seeking` | `int` | 0=正常播放, 1=正在预解码跳过 |
| `seek_target_pts` | `int64_t` | 目标跳转位置（微秒） |

构造函数初始化：`seeking = 0; seek_target_pts = 0;`

### 文件 2：`videoplayer.cpp`

**改动 1 — `run()` seek 处理**（约第 448 行）

在 `av_seek_frame` + `avcodec_flush_buffers` 之后，设置 seeking 模式：

```cpp
// 新增：预解码跳过模式
m_videoState.seek_target_pts = m_videoState.seek_pos;
m_videoState.seeking = 1;
```

**改动 2 — `video_thread()`**（约第 144 行）

在 `got_picture` 块中，PTS 计算后、YUV→RGB 前：

```cpp
// 预解码跳过：PTS 未达到目标则丢弃
if (is->seeking && video_pts < is->seek_target_pts) {
    av_free_packet(packet);
    continue;
}
is->seeking = 0;  // 到达目标，退出跳过模式
```

**改动 3 — `timer_callback()`**（约第 774 行）

同 video_thread，在 `got_picture` 块中。

**改动 4 — `audio_decode_frame()`**（约第 605 行）

在 `got_picture` 块中，重采样之后：

```cpp
// 预解码跳过：丢弃目标之前的音频
if (is->seeking && is->audio_clock < is->seek_target_pts) {
    av_free_packet(&pkt);
    swr_free(&swr_ctx);
    return -1;  // 返回静音
}
// 音频到达目标时也清除 seeking（处理无视频流场景）
if (is->seeking) {
    is->seeking = 0;
}
```

**改动 5 — `run()` EOF 处理**（约第 479 行）

文件结束时清除 seeking，防止所有帧 PTS 都 < target 时死等：

```cpp
if (DelayCount >= 300) {
    m_videoState.readFinished = true;
    m_videoState.seeking = 0;   // EOF，停止跳过
    DelayCount = 0;
}
```

## 边界情况

| 场景 | 行为 |
|------|------|
| Seek 到文件末尾附近 | EOF 触发 `seeking=0`，剩余帧正常显示 |
| 连续快速拖拽 | 新 seek 覆盖 `seek_target_pts`，重新开始跳过 |
| 无视频流（纯音频） | audio_decode_frame 中也清除 seeking |
| 无音频流（纯视频） | video_thread 中清除 seeking |
| Stop/关闭窗口 | `quit=1` 中断所有循环，正常退出 |

## 不变

- `av_seek_frame` 参数不变
- 音视频同步逻辑不变
- 解码/渲染管线不变
- 队列管理不变
