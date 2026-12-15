### 修复：HE-AAC 播客（如《序言》）整段无声

- 启用已在源码中闲置的 `forceAacLcCore`：HE-AAC（SBR/PS）流改为只解 AAC-LC 核心层，丢弃 helix 解不出的 SBR/PS 扩展。此前保留带扩展的原始 ASC，解码器零采样输出，导致播客播放失败。
- 效果：HE-AAC 播客可出声，代价是采样率减半、高频略闷。
- esds 的 `DecoderSpecificInfo` 诊断日志由 DEBUG 升为 WARN，`/log` 可直接读到 ASC 前两字节与 AOT（5=SBR/v1，29=PS/v2）。
- 普通 AAC-LC / MP3 / 电台不受影响。
