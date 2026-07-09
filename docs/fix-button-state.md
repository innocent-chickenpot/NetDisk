# 播放/暂停按钮状态修复方案

## 问题现象

点击网盘视频后，视频开始播放，但按钮仍显示"播放/恢复"，预期应显示"暂停"按钮。

## 根因分析

`slot_PlayerStateChanged` 是 Dialog 中管理按钮显示状态的唯一入口，但它只在构造函数中被调用 1 次：

```
New PlayerDialog → 构造函数: slot_PlayerStateChanged(Stop)
                   → pb_pause->hide(), pb_resume->show()

slot_playVideo() → player->setUrl(urlStr)
                 → m_playerState = Playing (VideoPlayer 内部状态已变)
                 
                 ❌ 无人调用 slot_PlayerStateChanged(Playing)
                 ❌ 按钮永远停留在 Stop 状态的显示
```

VideoPlayer 的状态变化（setUrl/play/pause/stop）与 Dialog 按钮显示完全脱节。

## 解决方案

`slot_playVideo` 中 `setUrl` 之后，通知 Dialog 状态变为 Playing。

**文件**：`NetDisk_Client/ckernel.cpp`

**修改**（1 行）：
```cpp
player->setUrl(urlStr);
dialog->slot_PlayerStateChanged(PlayerState::Playing);  // 新增
```

## 效果

- 点击视频 → `setUrl` 设 state=Playing → 通知 dialog → pb_pause 显示、pb_resume 隐藏、进度定时器启动
- 点击暂停 → `on_pb_pause_clicked` → `player->pause()` → pb_resume 显示、pb_pause 隐藏
- 点击恢复 → `on_pb_resume_clicked` → `player->play()` → pb_pause 显示、pb_resume 隐藏
