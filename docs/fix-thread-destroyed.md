# QThread Destroyed 崩溃修复方案

## 问题现象

点击播放窗口 X 关闭时，程序异常结束，进程无响应。
- 第一个错误：`QThread: Destroyed while thread is still running`
- 修复后第二个错误：窗口正常关闭，线程正常退出，但程序仍异常退出（SDL 未清理）

## 根因分析

通过诊断日志定位到两层原因：

### 第一层：video_thread 死锁导致线程无法退出

```
run() main loop: quit=true, breaking     ← 主循环正常退出
stop() wait(3000) returned: false        ← 但线程还活着！
```

**卡住位置**：`run()` 清理阶段等待 `videoThreadFinished`，但 SDL 的 `video_thread` 卡在音频同步循环：

```cpp
// video_thread 内层循环 — 没有 quit 检查
if (is->audioStream != -1) {
    while(1) {
        audio_pts = is->audio_clock;
        if (video_pts <= audio_pts) break;
        SDL_Delay(5);  // quit=true 也检测不到，死循环
    }
}
```

### 第二层：SDL 未关闭导致 delete 时野指针

线程退出后，SDL 音频设备仍开着，内部音频线程持有 `m_videoState` 指针。`delete player` 销毁 `m_videoState` → SDL 音频线程访问野指针 → 崩溃。

## 解决方案（3 处修改，2 个文件）

### 修改 1：AVIOInterruptCB 中断回调（`videoplayer.h` + `videoplayer.cpp`）

预防网络阻塞时 `av_read_frame` 无法中断。在 `AVFormatContext` 上注册中断回调，`stop()` 时设标志，FFmpeg 阻塞 I/O 立即返回。

### 修改 2：video_thread 加 quit 检查（`videoplayer.cpp`）

```cpp
if (is->audioStream != -1) {
    while(1)
    {
        if (is->quit) break;        // ← 新增
        audio_pts = is->audio_clock;
        if (video_pts <= audio_pts) break;
        SDL_Delay(5);
    }
    if (is->quit) break;            // ← 新增
}
```

### 修改 3：run() 退出前清理 SDL（`videoplayer.cpp`）

```cpp
avformat_close_input(&pFormatCtx);

if (m_videoState.audioStream != -1 && m_videoState.audioID != 0)
    SDL_CloseAudioDevice(m_videoState.audioID);
SDL_Quit();
```

## 修改清单

| # | 文件 | 修改内容 |
|---|------|---------|
| 1 | `videoplayer.h:59` | 添加 `volatile bool interrupted` |
| 2 | `videoplayer.h:83` | 构造函数加 `interrupted = false` |
| 3 | `videoplayer.cpp:13-16` | 添加 `interrupt_cb()` 回调函数 |
| 4 | `videoplayer.cpp:190-191` | `run()` 中注册 `interrupt_callback` |
| 5 | `videoplayer.cpp:140` | `stop()` 中设 `interrupted = true` |
| 6 | `videoplayer.cpp:66,70` | video_thread 内层循环加 quit 检查 |
| 7 | `videoplayer.cpp:393-395` | `run()` 退出前 `SDL_CloseAudioDevice` + `SDL_Quit` |

## 不改的部分

- cleanupPlayDialog — 不动
- closeEvent — 不动
- UI 相关代码 — 不动
- 网络协议、解码逻辑 — 不动
