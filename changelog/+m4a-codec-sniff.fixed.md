# R476 播客 .m4a 被误判 MP3 导致「无法解码」——根治

## 现象
点播蜻蜓源播客《第一讲姚乃礼 01》等 .m4a 剧集，播放页空壳「未在播放」，
`lastFail=无法解码（HE-AAC0 非渐进0 时长0s）`。日志：`m4a range session 0-20479`（已按 M4A 走）
但 `web stream ready fill=19181 m4a=0`、`eof samples 0 codec 2`、`Syncword not found`。

## 根因（坐实，非猜测）
1. URL 后缀 `.m4a` → `m4aPath=true` → 走 M4A Range 会话，`m_expectedCodec=CODEC_M4A`、`m_f_m4aRangeSession=true`。
2. 但源站（蜻蜓 `vohwod-client-sign.qtfm.cn`）把该 .m4a 的 Content-Type 错报为 `audio/mpeg`（CT_MP3）。
3. `parseHttpResponseHeader()` 里 `case CT_MP3: m_codec = CODEC_MP3` 无条件覆盖，
   把已经判对的 M4A 打回 MP3 → `readAudioHeader()` 按 MP3 调 `read_ID3_Header()` → 同步字找不到 → 0 采样 → 判失败。
4. 属老毛病 R64/R182 一直没根治：靠 URL/Content-Type 猜格式，任一处错就误判。

## 修复（两处，根治）
1. **源头纠偏**（parseHttpResponseHeader）：CT_MP3/CT_AAC 分支若 `m_expectedCodec==CODEC_M4A`（明确 .m4a 后缀），
   保持 `CODEC_M4A`，不让乱报的 Content-Type 带偏。与既有 CT_TXT 分支「按后缀兜底」逻辑一致。
2. **内容级 magic 兜底**（readAudioHeader）：解析头之前按真实起始字节嗅探 codec——
   `ftyp@4`→M4A、`ID3`→MP3、MPEG Layer3 帧同步→MP3、`fLaC`→FLAC、`OggS`→OGG、`RIFF..WAVE`→WAV；
   认出来就覆盖 m_codec，嗅探出 M4A 时同步开启 Range 会话。只在 `m_controlCounter==0` 头解析开始时嗅探一次。
   这样即便后缀和 Content-Type 都错，也按文件真实格式解码。

## 防误伤（真值表 9 组全过）
- AAC ADTS 帧同步 `0xFFF1/0xFFF9` 不再误判 MP3：帧同步判定收紧为 `(d[1]&0xe6)==0xe2`（仅 MPEG Layer III）。
- 带 ID3 头的 M4A 不被降级成 MP3：ID3/帧同步嗅探排除 `m_codec==CODEC_M4A`。
- 电台流（CODEC_AAC 无文件头）不受影响：嗅探不出 magic 就不改 codec。

## 影响范围
仅改 `ats-mini/libraries/ESP32AudioI2S/src/Audio.cpp`，不动网络/重画/播客任务。
