# 视频播放 "Immediate exit requested" 修复方案

日期：2026-07-03 | 状态：待审批

## 问题现象

点击视频播放 → 黑屏无声 → 错误日志：

```
slot_playVideo URL: "http://..."
VideoPlayer: opening "http://..."
cleanupPlayDialog: stopping player, thread running: true   ← 播放初始化期间被中断
VideoPlayer::stop() called, thread running: true
interrupt_cb: returning 1 (interrupt!)
can't open url: "..." error: Immediate exit requested
```

## 根因分析

### 直接原因

`avformat_open_input` 正在打开 HTTP 连接时，FFmpeg 调用 `interrupt_cb` 回调，发现 `interrupted=1`，返回 1 中断操作。

### 根本原因

`interrupted` 是在 `VideoPlayer::stop()` 中设为 1 的，而 `stop()` 是 `cleanupPlayDialog()` 调用的。

`cleanupPlayDialog()` 只由 `PlayerDialog::closeEvent` 通过信号触发。

**关键问题：为什么播放初始化期间 `closeEvent` 被触发？**

经过审查，发现 `PlayerDialog::closeEvent` 中存在 **use-after-free** bug：

```cpp
// playerdialog.cpp:33-37
void PlayerDialog::closeEvent(QCloseEvent *event)
{
    emit SIG_closePlay();   // ① 发射信号（DirectConnection，同步执行）
                            //    → cleanupPlayDialog()
                            //    → delete dialog  // ← this 被释放！
                            //    → m_playerDialog = nullptr
    event->accept();        // ② USE AFTER FREE！this 已释放
}
```

**时序详解：**

```
closeEvent (在 PlayerDialog 上)
  │
  ├─ emit SIG_closePlay()                    ← 同步信号
  │   └─ lambda: cleanupPlayDialog()
  │       ├─ player->stop(true)              ← 设 interrupted=1
  │       ├─ delete player                   ← 释放 VideoPlayer
  │       ├─ delete dialog                   ← 释放 PlayerDialog (= this!)
  │       └─ m_playerDialog = nullptr
  │
  └─ event->accept()                         ← this 已被释放，未定义行为
```

Qt 的 `QWidget::close()` 在 `closeEvent` 返回后会继续执行内部清理（如 `hide()`）。`this` 在 `closeEvent` 返回前被释放，导致 Qt 窗口管理内部状态被破坏。

**损坏累积效应：**

1. 第一次播放 → 关闭窗口 → use-after-free 破坏 Qt 内部状态
2. 第二次播放 → `dialog->show()` → Qt 内部状态异常 → **虚假 `closeEvent`** 被触发
3. 虚假 `closeEvent` → `cleanupPlayDialog()` → `stop()` → `interrupted=1` → 正在初始化的视频被中断

这就是"以前成功过、代码没变、现在不好使"的原因。

## 修改方案（最小化）

### 只改 1 个文件，1 个函数

**文件：** `NetDisk_Client/ckernel.cpp`

**函数：** `CKernel::cleanupPlayDialog()`（约第 1395 行）

**修改前：**

```cpp
void CKernel::cleanupPlayDialog()
{
    if (!m_playerDialog) return;

    PlayerDialog* dialog = m_playerDialog;
    VideoPlayer* player = dialog->getVideoPlayer();
    qDebug() << "cleanupPlayDialog: stopping player, thread running:" << player->isRunning();
    player->stop(true);
    qDebug() << "cleanupPlayDialog: after stop(), thread running:" << player->isRunning();

    delete player;                              // ← 直接 delete
    qDebug() << "cleanupPlayDialog: player deleted";
    delete dialog;                              // ← 直接 delete（在 closeEvent 中就是 delete this）
    qDebug() << "cleanupPlayDialog: dialog deleted";
    m_playerDialog = nullptr;
}
```

**修改后：**

```cpp
void CKernel::cleanupPlayDialog()
{
    if (!m_playerDialog) return;

    PlayerDialog* dialog = m_playerDialog;
    VideoPlayer* player = dialog->getVideoPlayer();
    qDebug() << "cleanupPlayDialog: stopping player, thread running:" << player->isRunning();
    player->stop(true);
    qDebug() << "cleanupPlayDialog: after stop(), thread running:" << player->isRunning();

    m_playerDialog = nullptr;                   // ← 先置空，防止复用
    player->deleteLater();                      // ← 延迟删除：等事件循环安全时再删
    qDebug() << "cleanupPlayDialog: player scheduled for deletion";
    dialog->deleteLater();                      // ← 延迟删除：不再在 closeEvent 中 delete this
    qDebug() << "cleanupPlayDialog: dialog scheduled for deletion";
}
```

### 修改要点

| 修改 | 说明 |
|------|------|
| `m_playerDialog = nullptr` 提前 | 防止 `deleteLater` 延迟期间被复用 |
| `delete player` → `player->deleteLater()` | 延迟删除，不会在 closeEvent 调用栈中释放 |
| `delete dialog` → `dialog->deleteLater()` | 延迟删除，`this` 在 closeEvent 返回前保持有效 |

### `deleteLater()` 工作原理

`QObject::deleteLater()` 向事件循环投递一个延迟删除事件。对象不会立即释放，而是在当前事件处理完毕后、事件循环下一次迭代时安全释放。

```
closeEvent
  emit SIG_closePlay()
    cleanupPlayDialog()
      dialog->deleteLater()    ← 只是投递事件，不释放
  event->accept()              ← this 仍然有效！安全！
Qt 内部 hide() 等清理          ← this 仍然有效！安全！
事件循环处理延迟删除            ← 此时才真正 delete
```

## 影响范围分析

| 影响项 | 结论 |
|--------|------|
| 其他功能 | **无影响**。只改动 `cleanupPlayDialog` 内部实现，外部接口不变 |
| `slot_playVideo` | **无影响**。`m_playerDialog` 已置为 `nullptr`，下次播放走新建路径 |
| 内存泄漏 | **无**。`deleteLater()` 保证对象最终被释放 |
| 播放/暂停/停止/进度条 | **无影响**。这些逻辑在 VideoPlayer 内部，不涉及此路径 |
| 文件列表/上传/下载 | **无影响**。完全不相关的代码路径 |

## 不改的部分

- `playerdialog.cpp` — 不动
- `videoplayer.cpp` — 不动
- `maindialog.cpp` — 不动
- 其他所有文件 — 不动
