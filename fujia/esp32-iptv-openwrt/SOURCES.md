# SOURCES.md —— 源码、二进制与「改完之后怎么办」（v13.5）

这份文件回答四个问题：**哪些东西能改、缓存在哪儿设、二进制从哪来、改完要做什么**。
配合 `README.md`（小白完整手册）看。本文所有命令都可以直接复制粘贴。

> **本目录 `esp32-iptv-openwrt/` 本身就是源码、就是交付物**。
> 用户 2026-12-01 明确：已删除的 `esp32-iptv-openwrt.zip` **不要重新生成**，也不要再打包。
> 部署方式就是把这个目录整个 scp / 复制到路由器，再跑 `install-openwrt.sh`。

---

## 1. 哪些文件能改、改完要做什么

| 文件 | 改什么 | 改完**必做** |
|---|---|---|
| `iptv-channels.cfg` | 加 / 删 / 改频道：`key\|频道名\|源URL` | `/etc/init.d/esp32-iptv restart`；板子 `/nettv` 用新 key |
| **`iptv-channels.sh` 顶部【用户设置区】** | **断网缓存 4 个开关**（见第 2 节） | `/etc/init.d/esp32-iptv restart` |
| `iptv-http.sh` 顶部 | `FPS / QUALITY / WIDTH / HEIGHT / ABR`、ffmpeg 参数、帧协议 | `/etc/init.d/esp32-iptv restart`；若改帧头必须同步改板端解析并重编固件 |
| `esp32-iptv`（init.d） | 端口 `PORT=6666`、开机顺序 `START=95`、崩溃重生 `respawn` | 复制到 `/etc/init.d/esp32-iptv` + `chmod +x` + `restart`；改端口还要同步改板子 URL |
| `avmux/avmux.c` | 复用器 C 源码（帧格式、缓存逻辑） | 重新编译 → 替换二进制（见第 3 节） |
| `doctor.sh` / `tools/*.sh` | 体检、备份、回滚、验证逻辑 | `chmod +x`（脚本放软路由上时） |
| `README.md` / `SOURCES.md` | 文档本身 | 无 |

**一条通用规矩**：只要改了上面任何文件，最后一定要执行

```sh
/etc/init.d/esp32-iptv restart
```

不改就还是旧配置在跑。改完想确认生效，看第 7 节。

一键修复权限（从 Windows / U 盘拷贝后经常需要）：

```sh
sh /opt/esp32-iptv/tools/chmod-fix.sh
# 等价于：
chmod +x /opt/esp32-iptv/*.sh /opt/esp32-iptv/esp32-iptv \
         /opt/esp32-iptv/avmux /opt/esp32-iptv/ffmpeg-static \
         /etc/init.d/esp32-iptv /opt/esp32-iptv/tools/*.sh
```

---

## 2. 【v13.2 新增】断网缓存在哪儿设、怎么设

### 2.1 先搞清楚缓存是干什么的

上游直播源断网、**但板子到路由器的 Wi-Fi 还连着**的时候，`avmux` 会把刚才存下来的最近一段音视频按原节奏**循环回放**给板子，画面和声音不会立刻黑掉，能续 1~2 分钟；源一恢复，自动退出回放接着播实时流。

两种「断网」要分清：

| 断在哪 | 缓存能不能救 |
|---|---|
| 路由器 ↔ 上游直播源 断了（板子 Wi-Fi 还在） | ✅ 能，这正是缓存的用途 |
| 板子 ↔ 路由器 Wi-Fi 断了 | ❌ 不能。TCP 已经断、收端都不在了，路由器侧救不了，只能等 Wi-Fi 恢复重连 |

### 2.2 默认就是开着的，不用改也能用

`CACHE_SEC` 默认 **60 秒**。也就是说你什么都不用做，装好 v13.2 就已经有 1 分钟断网续播能力。想改才往下看。

### 2.3 四个开关分别管什么

| 变量 | 默认 | 大白话 | 怎么调 |
|---|---|---|---|
| `CACHE_SEC` | `60` | 断网后能续播多少秒 | 想续 2 分钟就写 `120`（最大 120）；写 `0` = 彻底关闭缓存 |
| `CACHE_MB` | `24` | 拿多少内存来存这些画面声音 | 实测 125KB/s：**1 分钟约 7.3MB、2 分钟约 14.7MB**；24MB 留了余量。内存小的路由可降到 `16`，要续更久就加大 |
| `CACHE_FILE` | 空 | 留空 = 存在内存里（最快）；填路径 = 存到 U 盘 / 硬盘 | 例：`/mnt/sda1/avcache.bin`。内存小于 256MB 或想存更久时用它 |
| `SRC_TIMEOUT_MS` | `1500` | 上游多少毫秒没数据就算「断流」、开始回放 | 网络容易卡顿误触发就调大到 `3000`；想断网后更快接上就调小到 `800` |

### 2.4 推荐改法（只改一个文件，不碰核心源码）

编辑**软路由上**的 `/opt/esp32-iptv/iptv-channels.sh`，找到顶部【用户设置区】：

```sh
vi /opt/esp32-iptv/iptv-channels.sh
```

改这几行（示例：续播 2 分钟、缓存 32MB、判定 2 秒）：

```sh
CACHE_SEC="${CACHE_SEC:-120}"
CACHE_MB="${CACHE_MB:-32}"
CACHE_FILE="${CACHE_FILE:-}"
SRC_TIMEOUT_MS="${SRC_TIMEOUT_MS:-2000}"
```

然后**必须重启**：

```sh
/etc/init.d/esp32-iptv restart
```

> 为什么改这里而不是 `iptv-http.sh`？因为 `iptv-channels.sh` 是服务的总入口，它 `export` 的变量会经 `socat EXEC` 一路传给 `iptv-http.sh` → `avmux`。这样你只动一个「设置区」，核心推流脚本一个字都不用碰，改坏了也容易改回来。
>
> 当然，直接改 `iptv-http.sh` 顶部同名的 `CACHE_SEC=...` 等默认值**也能生效**（前提是没有别处传环境变量覆盖它）。两种方式二选一，别两边改成不一样的值。

### 2.5 用 U 盘当缓存（内存小的路由器）

```sh
# 1. 插上 U 盘，看它被认成哪个路径（一般是 /mnt/sda1）
ls /mnt

# 2. 确认可写、空间够（2 分钟约 15MB，留 50MB 以上很宽裕）
df -h /mnt/sda1
touch /mnt/sda1/testfile && rm /mnt/sda1/testfile && echo "可写"

# 3. 填路径
vi /opt/esp32-iptv/iptv-channels.sh
#   CACHE_FILE="${CACHE_FILE:-/mnt/sda1/avcache.bin}"

# 4. 重启
/etc/init.d/esp32-iptv restart
```

文件会自动按 `CACHE_MB` 大小预分配；服务每次启动会重建它，不用担心残留旧数据。

### 2.6 怎么确认缓存真的开了

```sh
# 看 avmux 启动时打的缓存信息（板子连上电视后才有）
logread | grep 'avmux: 缓存'
# 期望看到类似：avmux: 缓存 120 秒 / 32 MB / 文件   （或「内存」）
```

看不到这行 → 检查 `CACHE_SEC` 是不是被设成 `0`、或者服务没 restart。

**实测方法（最直观）**：板子正常看电视时，把软路由的**外网 / 上游源**断掉（别断 Wi-Fi），画面应该继续播刚才那 1~2 分钟的内容而不是立刻黑屏；恢复上游后会自动接回实时流。

### 2.7 彻底关掉缓存

把 `CACHE_SEC` 设成 `0`，重启即可。关掉后断网立即黑屏，但省内存。

### 2.8 缓存的常见误会

- 回放的是**刚才那 1~2 分钟的内容在循环重播**，不是新的直播节目 —— 直播缓存只能这样，做不到「断网还能看新内容」。
- 缓存**不会让正常播放变卡**：正常时它是顺手把每个包复制一份存起来，不改变发送节奏。
- 回放时 `avmux` 会把每个包的 `pts` **重写成连续递增**，否则板端 b273+ 按 pts 判断「迟到」会把回放帧全丢掉、反而黑屏。这一条是 v13.2 能和板端 pts 同步配合的关键，别改。

---

## 3. 二进制 avmux（有源码，可自己重编译）

- **源码**：`avmux/avmux.c`（纯 C，**不依赖任何第三方库**，只要 `gcc`）
- **本目录二进制**：`avmux/avmux`，用 `gcc -O2 -static -o avmux avmux.c` 静态编译（v13.5 版静态编译，x86-64），已用 `avmux/test-avmux.sh` 验证帧格式与 pts 单调递增。
- **帧格式**（12 字节头，v13.2 未变）：

```
AA 55 | type(1B) | seq(1B) | len(4B 大端) | pts(4B 大端) | payload
  type: 0x56 = 视频(MJPEG)，0x41 = 音频(MP3)
  pts : 流内相对毫秒，从 1000 起，按真实墙钟 1:1 单调递增（v13.3 起、v13.4 未变，
        不再按包到达间隔累加、不再钳到 200ms）；回放缓存时同样只增不减（见 2.8）。
        板端 b276+ 用 (pts - 首包pts) 建时间轴，并在漂移时自动重校准。
```

- **在 Linux 开发机上编译 + 自测**（注意：**不在软路由上编译**，路由器没 gcc）：

```sh
# Ubuntu / Debian 先装编译环境（只装一次）
sudo apt update && sudo apt install -y build-essential python3 vim-common

cd esp32-iptv-openwrt/avmux
gcc -O2 -Wall -Wextra -o avmux.test avmux.c      # 动态版，先验证能编过
gcc -O2 -static -o avmux avmux.c                 # 正式静态版
bash test-avmux.sh                               # 自动喂 FIFO + 校验帧头
```

- **替换到软路由**：

```sh
scp avmux/avmux root@192.168.1.2:/opt/esp32-iptv/avmux
ssh root@192.168.1.2 'chmod +x /opt/esp32-iptv/avmux && /etc/init.d/esp32-iptv restart'
```

- **重要**：如果改了帧头（加字段 / 改 type / 改 pts 语义），板端 `ats-mini/NetTV.cpp` 的解复用状态机也要同步改并**重新编译固件**，否则板子认不出来。只调 ffmpeg 参数、只调缓存大小，**不用**动板端、不用重编固件。

---

## 4. 二进制 ffmpeg-static（第三方，不随目录附带）

- **为什么需要**：iStoreOS / OpenWrt 自带 ffmpeg 没有原生 h264 解码（只有 `h264_v4l2m2m`，x86 软路由用不了），视频必须用带 h264 的静态版。它同时带 `mjpeg` + `libmp3lame` 编码器。
- **来源**：<https://dl.shiping.date/ffmpeg/>（备用 <https://johnvansickle.com/ffmpeg/releases/>）
- **获取（软路由上一条命令）**：

```sh
sh /opt/esp32-iptv/tools/get-ffmpeg-static.sh
# 或：sh /opt/esp32-iptv/doctor.sh fix cctv1（体检 + 缺则自动下载）
```

- **验证**：

```sh
/opt/esp32-iptv/ffmpeg-static -hide_banner -decoders 2>/dev/null | grep h264
/opt/esp32-iptv/ffmpeg-static -hide_banner -encoders 2>/dev/null | grep -E 'mjpeg|libmp3lame'
```

- **为什么 80MB 不塞进源码目录**：传输慢，而且老用户路由器上这个文件已经在了，直接沿用即可；全新安装跑上面的下载脚本。
- **不要做的事**：不要用软路由自带的 `/usr/bin/ffmpeg` 去解 h264 视频，会只有声音没画面。

---

## 5. ESP32-S3 板端固件（另一个工程）

- 本目录只管**软路由服务端**。板端固件源码在 `ats-mini/NetTV.cpp` 等文件里，不在这里。
- **板端固件 b273+ 才真正按 pts 到期播出**（音画同步）；b234~b272 能播 AA55 单连接流，但「到达即播」、网络抖动或主循环繁忙时会漂移、卡顿。
- 日常**不需要重刷固件**：频道地址存在板子 NVS 里，浏览器开 `http://<板子IP>/nettv` 改 URL 保存即生效。
- 只有「改帧协议 / 改默认 URL / 改 UI」才需要重新编译板端固件（用仓库根的 `./build.sh 16M`）。

---

## 6. 完整性核对 & 部署

**在开发机 / 放源码的机器上核对目录**（不生成任何压缩包）：

```sh
cd esp32-iptv-openwrt
md5sum avmux/avmux avmux/avmux.c iptv-http.sh iptv-channels.sh esp32-iptv
sh -n iptv-http.sh iptv-channels.sh install-openwrt.sh esp32-iptv   # 语法检查，无输出=通过
```

**部署到路由器**（整个目录传过去，不是打包）：

```sh
scp -r esp32-iptv-openwrt/ root@192.168.1.2:/tmp/esp32-iptv
ssh root@192.168.1.2 'sh /tmp/esp32-iptv/install-openwrt.sh'
```

**在软路由上核对**：

```sh
md5sum /opt/esp32-iptv/*.sh /opt/esp32-iptv/avmux /opt/esp32-iptv/ffmpeg-static
ls -l /opt/esp32-iptv/ /opt/esp32-iptv/tools/
/etc/init.d/esp32-iptv status
netstat -ltn | grep 6666
logread | grep esp32-iptv | tail -20
```

---

## 7. 版本沿革

| 版本 | 变化 |
|---|---|
| v11 | 双连接 `/video` + `/audio`，两个 ffmpeg 各拉一次流，音画不同步 |
| v12 | 单 ffmpeg 双输出 + avmux，`/av` 单连接；目录 `/opt/ats-mini-iptv`、端口 8080 |
| v13 | 全量改名 `esp32-iptv`、端口 6666、doctor 硬限时、补齐源码与运维工具、手册重写为小白版 |
| v13.1 | 补齐 avmux 源码 / 自测脚本、备份 / 回滚 / 验证 / 权限 / 下载工具、`SOURCES.md`、小白手册 |
| **v13.5** | **换台/起播音频不再破音（R191bn）**：`avmux.c` 升 v13.5，音频 FIFO 读到 `ID3` 开头的标签块按 syncsafe size 跳过（不 emit、不进缓存；标签后若还有真实音频只发后半段）；配合板端 **b278** 的 `netRadioFeedExternalMP3()` 兜底丢弃 ID3 块，根治起播 `MP3 invalid Huffman code words`。自测三种情形（整块标签 / 标签+音频合并块 / 正常块）全 PASS，真实流全流 ID3 魔数 0 次、首包为 `FF FB` 真实 MP3 帧；README / SOURCES 升 v13.5 |
| **v13.4** | **换台不再「卡住好久」+ 清残留 + 无信号提示（R191bk）**：①`iptv-http.sh` 频道 key 白名单放行 `+`（`cctv5+` 实测已有码流），`cleanup()` 加 kill avmux、avmux 改后台 + `wait`；②`avmux.c` 升 v13.4：上游 0 数据且缓存空超过 **30 秒自动退出**、回放写 socket 失败立即退出，根治换台后僵尸 avmux 堆积（实测清理前 39 个）；③配合板端 **b277**：连上后连续 2 次「4 秒 0 数据」约 10 秒判无信号，视频区显示「无信号 / 请换台」并停止重连，换台自动恢复；④pts 时间轴与缓存逻辑**一项未动**；README / SOURCES 升 v13.4；**不再生成任何压缩包** |
| **v13.3** | **修复「越播越卡」（R191bj）**：`avmux.c` 的 pts 改按真实墙钟 1:1（去掉 200ms 钳位的累积欠账）、回放同步改墙钟 pts；配合板端 **b276** 的漂移重校准兜底；README / SOURCES 升 v13.3 |
| **v13.2** | 配合板端 b273 pts 同步：`avmux.c` 改流内相对 pts（1000 起）、`/av` 补 `-reconnect` / `-rw_timeout`；**新增断网缓存**（`CACHE_SEC` / `CACHE_MB` / `CACHE_FILE` / `SRC_TIMEOUT_MS`）与回放 pts 重写；`iptv-channels.sh` 顶部新增【用户设置区】；README / SOURCES 重写为 v13.2 小白完整手册；**不再生成任何压缩包** |
