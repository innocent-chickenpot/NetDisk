# 进度条拖动跳转修复方案

## 问题 1：HTTP 410 Gone（token 过期）

### 现象
拖动进度条后 FFmpeg 报 `HTTP error 410 Gone`，无法获取数据。

### 根因
`ts`（timestamp）设为当前时间，nginx `secure_link` 将其当作过期时间。拖动进度条时 ts 已过期。

### 解决方案
`ckernel.cpp`: `ts = currentSecsSinceEpoch() + 86400`（24小时有效）

---

## 问题 2：Seek 后视频卡顿/画面冻结（二次诊断）

> **初版修复**：将 seek 操作移至解码线程（`seek_req`/`seek_pos` 标志位驱动）
> **残留问题**：拖动进度条向前后，视频画面冻结不动，音频正常播放

### 初版修复（架构变更）

将 seek 操作从 UI 线程移到解码线程，通过 `seek_req` 标志位驱动。

**文件修改**：

| 文件 | 修改 |
|------|------|
| `videoplayer.h` VideoState | 添加 `seek_req`, `seek_pos` |
| `videoplayer.h` VideoPlayer | 添加 `void seekTo(int64_t pos)` |
| `videoplayer.cpp` | 添加 `seekTo()` 实现（设标志位） |
| `videoplayer.cpp` run() 主循环 | 添加 seek 处理块（flush + av_seek_frame + 时钟更新） |
| `playerdialog.cpp` | `slot_sliderReleased` 简化为 `m_player->seekTo(targetUs)` |

### 二次诊断：av_seek_frame 时间戳修复但时钟单位错误

初版实现代码：
```cpp
if (m_videoState.seek_req) {
    // flush queues ...
    av_seek_frame(pFormatCtx, -1, seek_pos / AV_TIME_BASE, AVSEEK_FLAG_BACKWARD);
    m_videoState.video_clock = (double)seek_pos / AV_TIME_BASE;  // ← 秒（错误！）
    m_videoState.audio_clock = (double)seek_pos / AV_TIME_BASE;  // ← 秒（错误！）
    m_videoState.seek_req = 0;
}
```

**第一次修复**：`av_seek_frame` 的 timestamp 去掉了 `/ AV_TIME_BASE`（已修复 ✓）
```cpp
av_seek_frame(pFormatCtx, -1, m_videoState.seek_pos, AVSEEK_FLAG_BACKWARD);  // 微秒 ✓
```

**残留 Bug**：`video_clock` 和 `audio_clock` 仍然除以 `AV_TIME_BASE`，被设为**秒**而非**微秒**。

### 根因：时钟单位不一致

**数据流**：
1. slider 单位是**毫秒**：`slider_videoProcess->setRange(0, duration / 1000)`
2. `seekTo(targetUs)` 接收**微秒**：`targetUs = targetMs * 1000`
3. `seek_pos = targetUs`（微秒）
4. `av_seek_frame(ctx, -1, seek_pos, ...)` → 正确（微秒）✓
5. `video_clock = seek_pos / AV_TIME_BASE` → **秒** ✗（其他代码期望微秒）

**其他代码中的时钟单位**：

| 位置 | 代码 | 单位 |
|------|------|------|
| `synchronize_video` | `is->video_clock = video_pts` (其中 `video_pts *= 1000000`) | **微秒** |
| `audio_decode_frame` | `is->audio_clock = pkt.pts * ... * 1000000` | **微秒** |
| `getCurrentPos()` | `return audio_clock` | 被 UI `formatTime(us/1000000)` 使用 → 期望**微秒** |
| `getDuration()` | `return pFormatCtx->duration` | **微秒**（AV_TIME_BASE） |
| seek 后初始化 | `seek_pos / AV_TIME_BASE` | **秒** ← BUG！ |

**后果**：
1. seek 后 `getCurrentPos()` 返回秒数（如 30），但 `formatTime()` 当作微秒处理 → `30 / 1000000 = 0` → **时间显示 00:00:00**
2. 视频同步循环中 `video_pts`（微秒，如 28,000,000）与 `audio_pts`（秒，如 30）比较 → `28,000,000 <= 30` = **false** → **video_thread 陷入等待，视频冻结**
3. 直到第一个音频帧解码后 `audio_clock` 被覆写为微秒值（28,000,000），同步才恢复。但存在竞态条件

### 最终修复

```cpp
// videoplayer.cpp run() 主循环，seek 处理块：
if (m_videoState.seek_req)
{
    if (m_videoState.videoStream != -1)
        packet_queue_flush(m_videoState.videoq);
    if (m_videoState.audioStream != -1)
        packet_queue_flush(m_videoState.audioq);
    av_seek_frame(pFormatCtx, -1,
                  m_videoState.seek_pos, AVSEEK_FLAG_BACKWARD);
    if (m_videoState.videoStream != -1)
        avcodec_flush_buffers(m_videoState.pCodecCtx);
    if (m_videoState.audioStream != -1)
        avcodec_flush_buffers(m_videoState.pAudioCodecCtx);
    m_videoState.video_clock = (double)m_videoState.seek_pos;       // 微秒（去掉了 / AV_TIME_BASE）
    m_videoState.audio_clock = (double)m_videoState.seek_pos;       // 微秒（去掉了 / AV_TIME_BASE）
    m_videoState.seek_req = 0;
    m_videoState.seek_reset = 1;  // 通知 video_thread 重置同步状态
}
```

| 改动范围 | 影响 |
|---------|------|
| videoplayer.cpp 2 行（去掉 `/ AV_TIME_BASE`）+ 1 行（seek_reset） | 仅影响 seek 后时钟初始化 |

---

## 问题 3：向后拖动进度条视频仍卡住（第三次诊断）

> **诊断日期**：2026-06-12（三次深度诊断）
> **状态**：问题 2 的时钟单位修复后，向后拖动（往回拉）仍卡住

### 现象

向前拖动视频可以正常跳转，但**向后拖动**（拖到更早的时间点）时视频帧卡在当前帧不动，音频正常从新位置播放。

### 根因：video_thread 中使用上一帧的 PTS 做同步判断

`video_thread` 循环的处理顺序是**获取包 → 同步检查 → 解码 → 更新 PTS**：

```cpp
double video_pts = 0;  // 局部变量，跨迭代保持
while(1) {
    if(packet_queue_get(is->videoq, packet, 1) <= 0) break;

    // ★ 同步检查使用 video_pts，但这是上一帧解码后的值！
    if (is->audioStream != -1) {
        while(1) {
            audio_pts = is->audio_clock;
            if (video_pts <= audio_pts) break;  // 旧 PTS vs 新 audio_clock
            SDL_Delay(5);
        }
    }

    // 解码当前帧后才更新 video_pts
    video_pts = /* 当前帧的 PTS */;
}
```

向后拖动时的具体时序：

| 步骤 | 主循环 run() | video_thread | video_pts | audio_clock |
|------|-------------|--------------|-----------|-------------|
| seek 前 | 正常读包 | 刚显示 30s 帧，去取下一包 | 30,000,000 | 30,050,000 |
| seek | flush 队列 + avcodec_flush_buffers | 阻塞在 packet_queue_get | 30,000,000 | → 设 10,000,000 |
| seek 后 | 读新包(10s)→put videoq | 被唤醒，取到新包 | **30,000,000** | 10,000,000 |
| sync | — | `30,000,000 <= 10,000,000` → **FALSE** | **30,000,000** | 10,000,000 |

`video_pts` 保留了 seek 前最后一帧的 PTS（30,000,000），而 `audio_clock` 已被 seek 处理设为目标位置（10,000,000）。sync 循环判定 `30,000,000 <= 10,000,000` 为 false，**需要等待音频从 10 秒播放到 30 秒——约 20 秒**，期间 video_thread 每 5ms 检查一次，一直卡在 sync 循环中。

这也解释了**向前拖动不卡**：向前拖时 `video_pts(30,000,000) > seek_pos(50,000,000)` 但 seek 后 `audio_clock(50,000,000) > video_pts(30,000,000)` → 条件成立，立即退出 sync。

### 参考：ffplay 的 flush_pkt 机制

ffplay seek 后向 packet queue 插入一个 `flush_pkt`（data=NULL 的特殊包）。video_thread 收到后：
1. 调用 `avcodec_flush_buffers`
2. 重置 `frame_timer`、`frame_last_pts`、`frame_last_delay` 等同步状态
3. 然后再取下一包

关键是**重置所有跨迭代的同步状态变量**。

### 修复方案

采用简化版的 flush_pkt 机制，通过 `seek_reset` 标志位通知 video_thread 重置 `video_pts`。

**Step 1：VideoState 添加 seek_reset 字段**（videoplayer.h）

```cpp
int seek_req;
int64_t seek_pos;
int seek_reset;  // video_thread 检测此标志重置 video_pts
```

**Step 2：run() seek 处理中设置标志**（videoplayer.cpp）

```cpp
m_videoState.seek_req = 0;
m_videoState.seek_reset = 1;  // 通知 video_thread
```

**Step 3：video_thread 中检测并重置**（videoplayer.cpp）

```cpp
if (packet_queue_get(is->videoq, packet, 1) <= 0) break;
if (is->seek_reset) {
    video_pts = 0;       // 重置为 0，确保 0 <= audio_clock 始终成立
    is->seek_reset = 0;
}
// 然后进入 sync 循环...
```

| 改动范围 | 影响 |
|---------|------|
| videoplayer.h +1 字段 +1 初始化 | 否 |
| videoplayer.cpp run() +1 行 | 否 |
| videoplayer.cpp video_thread() +4 行 | 否 |

---

## 问题 4：seek 后 video_thread 用旧帧残留 PTS 污染同步状态（第四次诊断）

> **诊断日期**：2026-06-13
> **状态**：问题 3 的 seek_reset 修复后，向前拖动（往回拉，如 30s→10s）视频仍卡住

### 现象

向前拖动进度条（拖到更早时间点，如 30s→10s）时，视频帧卡在当前帧不动，音频从新位置正常播放。向后拖动（30s→50s）正常。

### 根因：`got_picture=0` 时使用 pFrame 残留旧 PTS 更新同步状态

**关键发现**：`avcodec_flush_buffers` 只重置解码器**内部**状态，不清零我们分配的 `AVFrame` 结构体。当 `got_picture=0` 时，解码器没有写入 `pFrame`，其 `best_effort_timestamp` 仍保留上一帧的旧时间戳。

`video_thread` 中 PTS 更新在 `if(got_picture)` **之前**无条件执行：

```cpp
ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
// ...
video_pts = pFrame->pts = pFrame->best_effort_timestamp;  // 无条件！got_picture=0 时是旧值
video_pts *= 1000000 * av_q2d(is->video_st->time_base);   // 无条件！
video_pts = synchronize_video(is, pFrame, video_pts);      // 无条件！污染 video_clock
if (got_picture) {
    // 显示帧...
}
```

**完整数据流追踪**（向前拖动 30s→10s）：

```
seek 前:   video_pts = 30,000,000（上一帧的有效 PTS，微秒）

seek:      run() 执行:
           ├─ flush queues
           ├─ av_seek_frame(→ ~8s 关键帧)
           ├─ avcodec_flush_buffers      ← 解码器内部重置，pFrame 结构体未清零！
           ├─ video_clock = 10,000,000
           ├─ audio_clock = 10,000,000
           └─ seek_reset = 1

迭代 1:
   packet_queue_get → 拿到 seek 后第一个包（IDR 关键帧，~8s）
   seek_reset=1 → video_pts = 0          ← seek_reset 保护了本次同步
   同步检查: 0 <= 10,000,000 ✓ 通过
   avcodec_decode_video2 → got_picture = 0  ← ★ 解码器还没产出帧！
       pFrame 未被修改，best_effort_timestamp 仍是旧值
   video_pts = pFrame->best_effort_timestamp   // = 30,000,000  ← ★ 旧值污染！
   synchronize_video → video_clock = 30,000,000 + 垃圾_delay  ← ★ video_clock 被污染！

迭代 2:
   packet_queue_get → 拿到真正视频帧 (~8.03s)
   seek_reset=0, 跳过
   同步检查: video_pts(30,000,000) <= audio_clock(?)
   ├─ 音频尚未解码: audio_clock = 10,000,000(run() 设的)
   │    30,000,000 <= 10,000,000 → FALSE → ★ 死循环！
   └─ 音频已解码:   audio_clock ≈ 8,xxx,xxx
        30,000,000 <= 8,xxx,xxx   → FALSE → ★ 死循环！
   
   ★ 无论哪种情况，音频永远播不到 30s，video_thread 永远卡在同步循环 ★
```

### 为什么不向后拖动（30s→50s）不卡

向后拖时旧帧 PTS(30,000,000) **小于**新位置 audio_clock(50,000,000)，同步检查 `30M <= 50M` 通过，污染值恰好不影响结果。这是巧合而非正确行为。

### 为什么 `seek_reset` 修复不够

`seek_reset` 只在迭代 1 开始时把 `video_pts` 清零，保护了第一次同步检查。但**同一迭代内**，第 83-85 行无条件执行，又用 `pFrame` 中残留的旧 PTS 把 `video_pts` 和 `video_clock` 重新污染了。迭代 2 的同步检查拿到的是被污染的值。

### 修复方案

将 PTS 计算和 `synchronize_video` 调用移入 `if(got_picture)` 块内，确保只有真正解码出有效帧时才更新同步状态。

**涉及位置**（两处，相同模式）：

| 函数 | 行号 | 说明 |
|------|------|------|
| `video_thread()` | 83-95 | 有音频时的视频解码线程 |
| `timer_callback()` | 609-621 | 无音频时的视频解码回调（SDL Timer） |

**修改前（video_thread，第 78-95 行）：**

```cpp
ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
if (ret < 0) {
    av_log(NULL, AV_LOG_ERROR, "Error decoding video frame\n");
    break;
}
video_pts = pFrame->pts = pFrame->best_effort_timestamp;
video_pts *= 1000000 * av_q2d(is->video_st->time_base);
video_pts = synchronize_video(is, pFrame, video_pts);
if (got_picture) {
    sws_scale(img_convert_ctx,
              (uint8_t const * const *) pFrame->data,
              pFrame->linesize, 0, pCodecCtx->height, pFrameRGB->data,
              pFrameRGB->linesize);
    QImage tmpImg((uchar *)out_buffer_rgb, pCodecCtx->width,
                  pCodecCtx->height, QImage::Format_RGB32);
    QImage image = tmpImg.copy();
    is->m_player->SendGetOneImage(image);
}
```

**修改后：**

```cpp
ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
if (ret < 0) {
    av_log(NULL, AV_LOG_ERROR, "Error decoding video frame\n");
    break;
}
if (got_picture) {
    video_pts = pFrame->pts = pFrame->best_effort_timestamp;
    video_pts *= 1000000 * av_q2d(is->video_st->time_base);
    video_pts = synchronize_video(is, pFrame, video_pts);

    sws_scale(img_convert_ctx,
              (uint8_t const * const *) pFrame->data,
              pFrame->linesize, 0, pCodecCtx->height, pFrameRGB->data,
              pFrameRGB->linesize);
    QImage tmpImg((uchar *)out_buffer_rgb, pCodecCtx->width,
                  pCodecCtx->height, QImage::Format_RGB32);
    QImage image = tmpImg.copy();
    is->m_player->SendGetOneImage(image);
}
```

**timer_callback 同样修改**：将 `video_pts` 三行移入 `if(got_picture)` 块内。

| 改动范围 | 影响 |
|---------|------|
| videoplayer.cpp video_thread() 移动 3 行 | 否 |
| videoplayer.cpp timer_callback() 移动 3 行 | 否（仅影响无音频视频） |

### 为什么不需要 `seek_reset` 了

如果 PTS 更新在 `if(got_picture)` 内，seek 后的流程变为：

```
迭代 1:
   seek_reset → video_pts = 0
   同步: 0 <= audio_clock ✓
   解码: got_picture=0 → 跳过 PTS 更新
   video_pts 保持为 0  ← 不被污染！

迭代 2:
   同步: 0 <= audio_clock ✓  ← 仍然正确！
   解码: got_picture=1 → 更新 video_pts = 新帧的真实 PTS
   video_pts 被正确赋值为新帧的时间戳
```

不过 `seek_reset` 可以保留作为双重保险，不产生副作用。

---

## 问题 5：同步循环内未检测 seek，导致死锁（第五次诊断）

> **诊断日期**：2026-06-13
> **状态**：问题 4 的 got_picture 修复后，向前拖动（30s→10s）视频仍永久卡住

### 现象

向前拖动进度条（30s→10s），视频帧永久冻结，音频从新位置正常播放。问题 4 的修复（PTS 移入 got_picture）只解决了 `got_picture=0` 导致的 stale PTS 污染，但未能解决同步循环内的竞态死锁。

### 根因：同步循环没有检测 `seek_reset`，音频时钟骤降后永久卡死

`video_thread` 的同步循环是一个忙等待内层 while：

```cpp
while(1)
{
    if (is->quit) break;
    audio_pts = is->audio_clock;
    if (video_pts <= audio_pts) break;  // 唯一出口
    SDL_Delay(5);
}
```

当 `video_thread` 正在此循环中等待（video 领先于 audio）时，如果发生 seek：

```
video_thread 在同步循环中:
   video_pts = 30,066,666 (旧帧 PTS)
   audio_clock ≈ 30,050,000
   30M <= 30.05M → FALSE → SDL_Delay(5) → 继续等待

                                ← 用户拖动 30s→10s

run() 执行 seek:
   flush queues → av_seek_frame → avcodec_flush_buffers
   audio_clock = 10,000,000    ← ★ 从 30M 骤降到 10M
   seek_reset = 1              ← ★ 设标志

video_thread 仍在同步循环:
   audio_pts = audio_clock = 10,000,000
   video_pts(30,066,666) <= 10,000,000 → FALSE → 死循环！
   ★ 音频永远播不到 30s（它正从 10s 开始播放）
```

`seek_reset=1` 已设置，但同步循环不检查它。循环顶部的检查（第 64 行）已经执行过了，不会再回头检查。

### 为什么反方向（30s→50s）不卡

audio_clock 从 30M **升高**到 50M，`30M <= 50M` 立即满足，循环退出。纯属巧合。

### 全部竞态场景覆盖

`video_thread` 主循环有 4 个阶段，seek 可能在任一阶段发生：

| 场景 | 发生时机 | 问题 | 修复状态 |
|------|---------|------|---------|
| A | packet_queue_get 阻塞中 | 无 | seek_reset 在顶部处理 ✅ |
| B | 同步循环等待中 | **死锁** | 同步循环内加 seek_reset 检测 |
| C | 同步退出后、解码前 | 旧包污染 PTS | 同步循环后加 seek_reset 检测 |
| D | 解码进行中 | 展示一帧旧画面 | 无法中断，下一轮纠正，可接受 |

### 修复方案

在 `video_thread` 同步循环区域添加两处 `seek_reset` 检查：

**修改前（第 68-86 行）：**

```cpp
if (is->audioStream != -1) {
    while(1)
    {
        if (is->quit) break;
        audio_pts = is->audio_clock;
        if (video_pts <= audio_pts) break;
        SDL_Delay(5);
    }
    if (is->quit) break;
}
ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
```

**修改后：**

```cpp
if (is->audioStream != -1) {
    while(1)
    {
        if (is->quit) break;
        if (is->seek_reset) {       // 场景 B: 检测死锁
            video_pts = 0;
            break;
        }
        audio_pts = is->audio_clock;
        if (video_pts <= audio_pts) break;
        SDL_Delay(5);
    }
    if (is->quit) break;
}
if (is->seek_reset) {               // 场景 C: 丢弃旧包
    av_free_packet(packet);
    continue;
}
ret = avcodec_decode_video2(pCodecCtx, pFrame, &got_picture, packet);
```

**三层防御机制：**

```
循环顶部 (第64行):
  检测 seek_reset → video_pts=0, seek_reset=0
  处理: 场景 A（seek 发生在取包阻塞时）

同步循环内 (第72行):
  检测 seek_reset → video_pts=0, break (不消耗标志)
  处理: 场景 B（seek 发生在同步等待时）

同步循环后 (第82行):
  检测 seek_reset → av_free_packet, continue
  处理: 场景 C（seek 发生在同步退出后的极窄窗口）
```

| 改动范围 | 影响 |
|---------|------|
| videoplayer.cpp video_thread() 同步循环内 +2 行 | 否 |
| videoplayer.cpp video_thread() 同步循环后 +3 行 | 否 |

### 对正常播放的影响

正常播放时 `seek_reset` 始终为 0，所有新增检查直接跳过，行为完全不变。
