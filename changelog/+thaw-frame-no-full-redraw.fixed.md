# R494 取消解冻帧强制全量重画（2026-12-09）

## 阿龙的质问

「真凶是首声一到就立刻全量重画——这个问题不是老问题了吗？我不是让你改了吗？把它全量重画全都给我取消了，不都是改成局部重画了吗？为什么还是全量重画呢？」

## 事实澄清

台账里 R375（12-07）「重绘做好一点、别全屏」、R473（12-08）「局部重画好好修改」，改的都是**稳态播放页**的重画（`netPlayLocalRedrawOk()` + 局刷门控）。

但 R188F（11-28）留下的另一条**「解冻那一帧强制全量重画」从来没被取消**：

```
ats-mini.ino:2097  if(wasFrozen && !freezeScreen) needRedraw = true;
```

台账 462 行明确记着：「本版未动……解冻帧全量重画延后……待用户实测花屏修复后再决定」——这条一直挂着没做。所以不是"改了又出来"，是**这条全量重画一直没改到**。我上一轮 R492 只把解冻时间往后推，仍没碰它，等于没治根。

## 为什么这一帧会卡

起播冻结期结束后 `needRedraw=true`，走 `ats-mini.ino:2160-2171` 的 else 分支 `drawScreen()`，整条链实测 **200~543ms**（中文测量 + fillSprite + pushSprite），正好抢首声后的 HE-AAC/SBR 解码 CPU——这就是开头几秒"卡卡卡"的老问题。

## 修改（ats-mini.ino）

- 取消强制全量：`if(wasFrozen && !freezeScreen) needRedraw = true;` → 只在 `netPlayLocalRedrawOk()` 成立（局刷可用）时才置局刷请求，让下面走 `canLocalFast` 局部路径，不再 `drawScreen()`。
- 依据：冻结期没画的那些元素现在**全部有局部直画覆盖**——进度/时间 `netPlayProgressFastTick()`、并发路数 `netPlayLaneFastTick()`、电平条/律动条/标题集数每轮 FastTick（2182~2188）。静态内容由真正需要的重画补，不再为"一次补齐"专门全量画一帧。

## 验证

- `git diff --check` 干净；改动仅 `ats-mini/ats-mini.ino`。
- 按规矩只同步源码，**未编译、未打包、未刷机、未发 Release**（等明确指令）。
