# 网络电视推流 —— OpenWrt 版（音视频单连接 /av）

> **这是历史副本（v12 / 8080），只作留档，不要照它部署。**
> 现行推流包是源码根目录的 **`esp32-iptv-openwrt/`**（v13.1，目录 `/opt/esp32-iptv/`、端口 **6666**），
> 完整手册见 `esp32-iptv-openwrt/README.md`，板端配置与架构总览见源码根目录 `README.md` 的「网络电视」章节，
> 实施过程见 `docs/网络电视-实施规划.md`。本目录残留的脚本是同源早期版本，仅供追溯。

把推流放到 24 小时开着的 OpenWrt 软路由（本项目是 **192.168.1.100**，iStoreOS 22.03.7），板子随时能看，不依赖电脑。推流由 procd 托管：开机自启、崩溃自动重启。按需推流——板子连哪个频道才启动那一路，断开即停。

> 静态 ffmpeg 下载：<https://dl.shiping.date/ffmpeg/>
> 本方案用 `/opt/ats-mini-iptv/ffmpeg-static`（h264/hevc 解码 + mjpeg/mp3 编码齐全）；iStoreOS 自带系统 ffmpeg 没有原生 h264，不能直接用于视频。

## 一、单连接是怎么回事（v12 / b234起）

v11 及以前是一个频道两条连接：`/video` 出 MJPEG、`/audio` 出 MP3，各自一个 ffmpeg 进程拉同一个源，**源头时刻就对不齐**，加上两边缓冲深度不同，画面和声音不同步。

v12 改成**一条连接**：

```
软路由：一个 ffmpeg 进程一次拉源
          ├─ 视频 -> MJPEG -> FIFO ─┐
          └─ 音频 -> MP3   -> FIFO ─┴─> avmux 合成带时间戳的复用流 -> TCP 8080
板子：  一条 WiFiClient 收流 -> 按帧头拆开 -> 视频画屏 / 音频喂 I2S
```

- 音视频**同源同时刻**，从根上解决不同步；
- 板子只要 **1 条 TCP 连接**（原来是 2 条），少踩 LWIP 并发的坑；
- 帧头格式：`AA 55 | type(0x56视频/0x41音频) | seq | len(4字节大端) | pts(4字节大端) | payload`，pts 是音视频共同时间基准。

**板子固件必须是 b234 或更新**；老固件不认 `/av` 流。`/video`、`/audio` 两个旧端点脚本仍保留（调试用），但 b234 正常使用只读 `/av`。

## 二、板子网页配置（/nettv）

浏览器打开 `http://<板子IP>/nettv`，每行四段 `分组|频道名|视频URL|音频URL`：

```
央视|央视一套|http://192.168.1.100:6666/cctv1/av|
央视|央视二套|http://192.168.1.100:6666/cctv2/av|
卫视|山东卫视|http://192.168.1.100:6666/sd/av|
```

- **第四段音频 URL 留空**（末尾的 `|` 保留）——声音已随 `/av` 一条流过来；
- URL 结尾是 `/av`，不是 `/video`；
- `192.168.1.100:6666` 按你的软路由 LAN IP 和推流端口改；
- 保存即时生效。旧的两段式（`[分组]` + `频道名,URL`）和四段式都能读取，保存时原样存入；配置页回显一律按旧两段式显示。

板子上操作：网络播放 →「网络电视」→ 分组 → 频道 → 点一下弹出视频窗；播放窗里旋转换台，短按返回频道列表。

## 三、频道表（软路由上）

```sh
vi /opt/ats-mini-iptv/iptv-channels.cfg
/etc/init.d/ats-mini-iptv restart
```

格式：`key|频道名|源URL`

```
cctv1|央视一套|https://example.com/channel001/1080p.m3u8
sd|山东卫视|https://example.com/sd.m3u8
```

- key 只用字母/数字/下划线/短横线，会直接出现在板子 URL 路径里；短一点好记。
- 源支持 HLS(m3u8)、IPv6（`[2409:...]:port`，方括号不能省）、rtmp 等 ffmpeg 能读的协议。
- 老格式 `频道名|源URL|数字端口` 仍兼容，URL 用数字当 key（如 `/8080/av`），但推荐字母 key。

## 四、安装 / 升级

```sh
scp -r openwrt/ root@192.168.1.100:/tmp/ow
ssh root@192.168.1.100
sh /tmp/ow/install-openwrt.sh
```

一键脚本装依赖（ffmpeg + lame + socat）、装文件到 `/opt/ats-mini-iptv`、注册 procd 服务、开机自启、立即启动。

从 v11 升级到 v12（单连接）只需替换两个文件，频道表不用动：

```sh
# 本地执行，把交付包解开后传这两个文件
scp iptv-http.sh avmux root@192.168.1.100:/opt/ats-mini-iptv/
ssh root@192.168.1.100 'chmod +x /opt/ats-mini-iptv/iptv-http.sh /opt/ats-mini-iptv/avmux
/etc/init.d/ats-mini-iptv restart'
```

注意：**不要**把交付包里的示例 `iptv-channels.cfg` 直接覆盖到软路由，那会把你现有的频道表冲掉。

## 五、看状态 / 排错

**一键体检**（最常用，抓 `/av` 流数帧、查解码器、看日志）：

```sh
sh /opt/ats-mini-iptv/doctor.sh cctv1
sh /opt/ats-mini-iptv/doctor.sh fix cctv1    # 缺 h264 时自动下载静态 ffmpeg 再体检
```

手动看状态：

```sh
/etc/init.d/ats-mini-iptv status
netstat -ltn | grep 8080
logread -f | grep ats-mini-iptv
```

诊断某个频道（软路由本地执行，纯文本输出 ffmpeg 探测器信息）：

```sh
printf 'GET /cctv1/debug HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n\r\n' | socat - TCP:127.0.0.1:8080
```

直接抓 `/av` 流排错（Ctrl-C 停）：

```sh
( printf 'GET /cctv1/av HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n\r\n'; sleep 10 ) | socat - TCP:127.0.0.1:8080 > /tmp/av-test.bin
```

正常应看到大量数据；用 `xxd -l 64 /tmp/av-test.bin` 看 HTTP 头之后是否出现 `AA 55 56`（视频帧头）或 `AA 55 41`（音频帧头）。

常见坑：

| 现象 | 原因 / 处理 |
|---|---|
| 板子连上没画面 | 板子固件不是 b234+，或 `/nettv` 填的是 `/video` 不是 `/av`；音频URL 没留空 |
| 404 | URL 的 key 在 `iptv-channels.cfg` 里找不到，或 key 含中文/空格 |
| 只有声音没画面 | 静态 ffmpeg 用错；确认 `/opt/ats-mini-iptv/ffmpeg-static` 存在且可执行（脚本会优先用它），系统 ffmpeg 没有原生 h264 |
| 无声 | 静态 ffmpeg 的 mp3 编码器；`ffmpeg-static -encoders \| grep mp3` |
| IPv6 源不出图 | 地址必须写成 `http://[2409:...]:port/path`，方括号不能省 |
| 8080 被占 | 编辑 `/etc/init.d/ats-mini-iptv` 的 `PORT=8080` 改端口，板子 `/nettv` 同步改，再 restart |
| 卡 | 改 `iptv-http.sh` 顶部 `FPS=25` 为 20/16/12，restart 生效 |
| 换台黑屏几秒 | 正常，旧连接断开 + 新连接建立约 1~3 秒 |

## 六、文件清单（已精简，8 个）

目录里只保留这 8 个文件，旧的 `iptv-channel.sh`、`check-video.sh`、
`fix-decoder.sh`、`fix-video.sh` 全部删掉（功能已并入 `doctor.sh`）。

| 文件 | 作用 |
|---|---|
| `ats-mini-iptv` | procd init.d 服务脚本（开机自启 + 崩溃重启）|
| `iptv-channels.sh` | 监听器（socat 单端口前台托管）|
| `iptv-http.sh` | **核心**：读 HTTP 路径键名，按需起单 ffmpeg 双输出 + avmux |
| `iptv-channels.cfg` | 频道表：`key\|频道名\|源URL` |
| `doctor.sh` | **一键体检+修复**：抓 `/av` 数帧、查解码器、缺 h264 时自动下载静态 ffmpeg |
| `install-openwrt.sh` | 一键安装/更新（依赖 + 迁移旧表 + procd + 验证）|
| `ffmpeg-static` | 带原生 h264/hevc 解码的静态 ffmpeg（系统版没有；随包附带）|
| `avmux` | **v12 新增**：把 MJPEG+MP3 合成带时间戳复用流的静态小程序（源码在 `avmux/avmux.c`，x86_64 静态编译 `gcc -O2 -static -o avmux avmux.c`）|

工具用法：

```sh
sh /opt/ats-mini-iptv/doctor.sh cctv1        # 体检：抓 /av 10 秒，数视频帧/音频块
sh /opt/ats-mini-iptv/doctor.sh fix cctv1    # 修复模式：先确保原生 h264，再体检
```
