# ESP32-IPTV —— 从零到能用完整手册（v14）

静态ffmpeg下载
https://dl.shiping.date/ffmpeg/

> **这套东西是干嘛的**：把电视台直播源在 24 小时开着的 OpenWrt 软路由上转成 ESP32-S3 网络电视板能播的流，视频画面 + 声音走**一条连接**送过去。板子不依赖电脑，开机就能看。
>
> 服务端：软路由 `192.168.1.2`（iStoreOS 22.03.7），目录 `/opt/esp32-iptv/`，端口 **6666**，本手册对应 **v14**
> 板端：ESP32-S3，固件 **b278+**（b234~b272 也能播，但「到达即播」会音画漂移、卡顿；b273+ 起按 pts 到期播出；**b276 起修复「越播越卡」**：推流端 pts 与墙钟 1:1、板端基准漂移自动重校准；**b277 起换台不再卡住**：0 字节台约 10 秒显示「无信号 / 请换台」并停止重连；**b278 起换台/起播音频不再破音**：服务端跳过 ID3 标签、板端兜底丢弃；**服务端 v14 起播心跳**：真实帧到达前每秒发一帧静音 MP3 续命，根治电视「收流超时」反复断连）
> 适用人群：完全没接触过 Linux 的小白也能照着抄命令完成。遇到不懂的词翻第 15 节术语表。
> **急着用**：想从头照着做一遍 → **§0.1 完全小白从零开始**；只想设缓存 → **§12.2**；想知道改哪个文件 → **§17**；只想改个台 → **§7**。
> 配套文件：`SOURCES.md`（源码/二进制从哪来、缓存在哪设、怎么自己编译）、`tools/`（备份/回滚/验证/权限工具）、`频道清单转换工具/`（一份 m3u 清单一次生成服务端 cfg + 板子 /nettv 两份列表，key 规则内置永不写错，详见主仓库 README「频道清单转换工具」章节；Windows 推荐 `独立exe版/频道清单转换-Python版.exe` 双击即用）

---

## 目录

0. [三分钟上手（先看这里）](#0-三分钟上手)
0.1 [完全小白从零开始（一条主线照着敲）](#01-完全小白从零开始一条主线照着敲)
1. [设备与网络准备](#1-设备与网络准备)
2. [需要装什么软件/库](#2-需要装什么软件库)
3. [文件权限（拷贝后必做）](#3-文件权限拷贝后必做)
4. [安装 / 升级 / 从旧版迁移](#4-安装--升级--从旧版迁移)
5. [目录结构与文件清单](#5-目录结构与文件清单)
6. [板子（ESP32-S3）怎么填](#6-板子esp32-s3怎么填)
7. [频道表怎么改](#7-频道表怎么改)
8. [日常运维命令](#8-日常运维命令)
9. [验证与体检（怎么确认真的能用）](#9-验证与体检)
10. [备份与回滚（改坏了能救回来）](#10-备份与回滚)
11. [排错 FAQ](#11-排错-faq)
12. [参数调优 + 断网缓存完整说明](#12-参数调优)
13. [源码、二进制与编译](#13-源码二进制与编译)
14. [技术原理与踩坑记录](#14-技术原理与踩坑记录)
15. [术语表（小白必看）](#15-术语表)
16. [版本与兼容矩阵](#16-版本与兼容矩阵)
17. [怎么修改东西（一张表全说清）](#17-怎么修改东西一张表全说清)

---

## 0. 三分钟上手

如果你已经装好了（软路由上 `/opt/esp32-iptv/` 存在），每天只需要：

```sh
# 1. 看服务在不在
ssh root@192.168.1.2 '/etc/init.d/esp32-iptv status'

# 2. 体检一下（抓 9 秒流，数视频帧/音频块）
ssh root@192.168.1.2 'sh /opt/esp32-iptv/doctor.sh cctv1'

# 3. 加台/改源之后重启
ssh root@192.168.1.2 '/etc/init.d/esp32-iptv restart'

# 4. 板子网页填地址（浏览器打开板子 IP）
#    http://192.168.1.65/nettv
#    央视|央视一套|http://192.168.1.2:6666/cctv1/av|
#    注意：音频 URL 留空！
```

**ESP32-S3 实测流畅数据**（2026-11-30 端到端验证）：

| 指标 | 实测值 |
|---|---|
| 分辨率 | 220 × 166（4:3 补边，正好填满视频窗） |
| 帧率 | **25 fps**（板子实测流畅） |
| 视频 | MJPEG，质量 q12（TJpgDec 解码无压力） |
| 音频 | MP3，128 kbps / 44.1 kHz / 双声道 |
| 连接 | **1 条 TCP**（音视频复用，不再打架） |
| 验证结果 | 952 视频帧 + 145 音频块，坏帧 0，时间戳同源 |

---

## 0.1 完全小白从零开始（一条主线照着敲）

> 这一节写给**第一次摸 Linux、第一次用软路由**的人。从头到尾照着敲，不用理解原理也能跑通。
> 每一步都标了「在哪台机器上敲 / 敲什么 / 应该看到什么 / 看到别的怎么办」。
> 全程只要三样东西：一台 24 小时开着的 OpenWrt / iStoreOS 软路由、一块刷好 **b273+** 固件的 ESP32-S3 板子、一台和它们同一局域网的电脑。

### 0.1.1 先记住三个角色（别敲错机器）

| 角色 | 本项目 IP | 你要在它上面做什么 |
|---|---|---|
| 软路由（推流的，Linux） | `192.168.1.2` | 装服务、放频道表、开缓存 |
| ESP32-S3 板子（看电视的） | `192.168.1.65` | 只在浏览器里填一次网址，之后不用管 |
| 你的电脑（只是遥控器） | 随便 | 用 SSH 指挥软路由、用浏览器配置板子 |

> **最容易犯的错**：把该在【电脑】上敲的 `scp` 敲到软路由上，或把该在【软路由】上敲的 `opkg` 敲到电脑上。下面每步都标了机器。

### 0.1.2 【电脑】需要装什么

**Linux（Ubuntu / Debian 等）**：终端自带 `ssh` 和 `scp`，什么都不用装。万一没有：

```sh
sudo apt update && sudo apt install -y openssh-client
```

**macOS**：终端自带 `ssh` / `scp`，什么都不用装。

**Windows**：装一个 SSH 工具，推荐 **FinalShell**（图形化、能直接拖文件），或 PuTTY / Xshell。
新建连接：主机 `192.168.1.2`、端口 `22`、用户 `root`、密码是你自己的路由器管理密码（**不要写在这里**，记在仓库外的私人文件里）。

> 本项目**不要求你的电脑是 Linux**。电脑只是遥控器，真正干活的是软路由（它才是 Linux）。
> 只有在你想**自己编译 avmux 源码**时，电脑才需要 `gcc` / `python3`（见 §13 和 `SOURCES.md` 第 3 节）；日常使用、装服务、设缓存**完全不用编译任何东西**。

### 0.1.3 【软路由】需要装什么（「Linux 需要什么东西」的完整答案）

SSH 登录软路由后，先敲这一整行：

```sh
opkg update && opkg install socat wget xz ffmpeg
```

| 装的啥 | 干嘛用 | 不装会怎样 |
|---|---|---|
| `socat` | 监听 6666 端口，有人连就把活交给脚本 | 服务起不来，板子连不上 |
| `wget` | 体检脚本抓流用 | `doctor.sh` 跑不了 |
| `xz` | 解压静态 ffmpeg | 自动下载装不上 |
| `ffmpeg`（系统版） | 只做音频兜底 / 诊断 | 音频旧端点不可用 |

**还差一个 80MB 的静态 ffmpeg**（带 h264 解码，系统版没有），在第 0.1.6 步单独装。

> 一句话：软路由只要有 `socat` + `ffmpeg-static` + 本目录自带的 `avmux` 就能跑；`wget` / `xz` / 系统 `ffmpeg` 是体检和兜底用的。
> 检查装好没：`command -v socat && echo OK`；`command -v wget && echo OK`。

### 0.1.4 【电脑】把源码目录传上去

`esp32-iptv-openwrt/` 这个文件夹**就是源码、就是交付物**，不用解压、不用打包（本项目已不再生成任何压缩包，也请不要再打包）。

在**电脑**上，先 `cd` 到这个文件夹的**上一级目录**，再敲：

```sh
scp -r esp32-iptv-openwrt/ root@192.168.1.2:/tmp/esp32-iptv
```

- 第一次会问 `Are you sure you want to continue connecting (yes/no)?` → 输 `yes` 回车。
- 再输你的路由器管理密码（**输入时屏幕不动、不显示任何字符，这是正常的**，敲完直接回车）。
- **期望**：光标停几秒到几十秒（在传文件），最后回到命令行提示符、没有报错。
- 报 `No such file or directory` → 你没在文件夹的上一级目录，`cd` 到正确位置再敲。
- 报 `Permission denied` → 密码错了，或软路由没开 SSH。
- Windows 用 FinalShell：直接把整个文件夹拖进 `/tmp/`，改名 `esp32-iptv`，这一步可跳过。

### 0.1.5 【软路由】一键安装（这就是「怎么安装」）

```sh
ssh root@192.168.1.2
sh /tmp/esp32-iptv/install-openwrt.sh
```

脚本自动做完 5 件事，屏幕会打印 `==> 1/5` 到 `==> 5/5`：

1. 装依赖 → 2. 停掉新旧服务 → 3. 把文件复制到 `/opt/esp32-iptv/` 并加可执行权限 → 4. 注册开机自启服务 `/etc/init.d/esp32-iptv` 并启动 → 5. 打印端口、LAN IP、日志。

**期望看到**：最后出现 `完成。板子网页 /nettv 填...`，以及 `6666` 在监听。

- 报 `Permission denied` → `sh /opt/esp32-iptv/tools/chmod-fix.sh` 修权限后重跑。
- `6666` 没监听 → `logread | grep esp32-iptv | tail -20` 看报错，最常见是 `socat` 没装成功。
- 老用户升级也是跑这一条，脚本**会保留你现有的频道表**，不会冲掉自己加的台。

### 0.1.6 【软路由】装带 h264 的静态 ffmpeg

```sh
sh /opt/esp32-iptv/tools/get-ffmpeg-static.sh
```

要下载约 80MB，耐心等。装完验证：

```sh
/opt/esp32-iptv/ffmpeg-static -hide_banner -decoders 2>/dev/null | grep h264
```

**期望**：看到一行含 `h264`。什么都没输出 = 没装好，画面会「只有声音没画面」，重跑一次下载脚本。

> 静态 ffmpeg 下载地址：<https://dl.shiping.date/ffmpeg/>（脚本已内置，不用手敲）。

### 0.1.7 【软路由】体检，确认真的能出流

```sh
sh /opt/esp32-iptv/doctor.sh cctv1
```

**期望**：约 9 秒后打印，`视频帧(JPEG FFD8):` 和 `音频块头(AA55 41):` 后面的数字**都大于 0**。

- 视频帧 = 0 → 静态 ffmpeg 没装好，回 0.1.6。
- 音频块 = 0 → 频道源没声音，或 `iptv-channels.cfg` 里的源地址失效。
- 命令卡住不动 → `Ctrl+C` 中断，确认 `wget` 装了。

### 0.1.8 【软路由】怎么「运行」/ 怎么知道它在跑

其实第 0.1.5 步装完**就已经在跑了**，而且设了开机自启，断电重启也不用管。日常只会用到这四条：

```sh
/etc/init.d/esp32-iptv status     # 看状态，显示 running 就是活的
/etc/init.d/esp32-iptv start      # 启动
/etc/init.d/esp32-iptv stop       # 停止
/etc/init.d/esp32-iptv restart    # 改完任何配置后必敲这一条
```

**按需推流是正常的**：没人看电视时 `ps` 里看不到 ffmpeg，只有 socat 在 6666 守着；板子一连上才出现 `ffmpeg-static` 和 `avmux`，断开自动退出。这不是服务挂了。

### 0.1.9 【软路由】怎么添加一个台

```sh
vi /opt/esp32-iptv/iptv-channels.cfg
```

每行一个台，格式 `key|频道名|源URL`（三段两个 `|` 一个都不能少）：

```sh
cctv1|央视一套|https://example.com/channel001/1080p.m3u8
sd|山东卫视|https://example.com/sd.m3u8
```

- `key` 只能用**字母 / 数字 / 下划线 / 短横线**，别用中文和空格，短一点好记。
- `源URL` 就是直播源地址（m3u8 最常见）；IPv6 地址必须带方括号：`http://[2409:...]:6410/path/index.m3u8`。
- `vi` 用法：按 `i` 进入编辑 → 改完按 `Esc` → 输 `:wq` 回车保存。记不住就用 FinalShell 直接双击文件编辑。
- 想先验证某个源能不能用：浏览器/软路由访问 `http://127.0.0.1:6666/cctv1/debug` 看解析和试转码结果（把 key 换成你的）。

改完**必须重启**，否则还是旧表：

```sh
/etc/init.d/esp32-iptv restart
```

### 0.1.10 【电脑浏览器】板子怎么填

浏览器打开 `http://192.168.1.65/nettv`，每行四段，最后一个竖线后面**留空**：

```sh
央视|央视一套|http://192.168.1.2:6666/cctv1/av|
卫视|山东卫视|http://192.168.1.2:6666/sd/av|
```

| 段 | 填什么 | 常见错误 |
|---|---|---|
| 分组 | 自己起名，如 `央视` | 太长挤爆界面 |
| 频道名 | 自己起名，如 `央视一套` | — |
| 视频 URL | `http://软路由IP:6666/<key>/av` | 写成 `/video`、端口写成 8080 |
| 音频 URL | **留空**（什么都不填，但末尾 `\|` 要保留） | 填了独立音频地址 → 两条连接、音画不同步 |

- URL 里的 `cctv1` 必须和频道表第一列 key **一模一样**。
- 保存即时生效，不用重启板子。
- 板子上操作：主菜单 → 网络播放 → 「网络电视」→ 选分组 → 选频道 → 播放窗出画面；播放窗里旋转换台，短按返回列表。
- 固件必须 **b273+**；老固件能播但音画会漂移。之前存过 8080 地址的，只需把端口改成 6666 再保存，不用重刷固件。

### 0.1.11 【软路由】怎么添加 / 设置缓存（v13.2 重点）

**好消息：缓存默认就开着，你什么都不用做，装好 v13.2 就已经有 1 分钟断网续播。**
`CACHE_SEC` 默认 `60`（秒）。想改才继续看，完整说明在 **§12.2 ~ §12.7**。

只改一个文件 —— `/opt/esp32-iptv/iptv-channels.sh` 顶部【用户设置区】：

```sh
vi /opt/esp32-iptv/iptv-channels.sh
```

把这四行改成你要的值（示例：续播 2 分钟、缓存 32MB、上游静默 2 秒判定断流）：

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

确认生效（板子连上电视后才有这行日志）：

```sh
logread | grep 'avmux: 缓存'
# 期望：avmux: 缓存 120 秒 / 32 MB / 内存   （填了 CACHE_FILE 会显示「文件」）
```

- 想彻底关掉：把 `CACHE_SEC` 改成 `0` 再 restart。
- 内存不够想放 U 盘、该给多大、怎么实测断网，全在 §12.2 ~ §12.7。
- **不要**去改 `avmux.c` 或 `iptv-http.sh` 来「开缓存」——已经写好了，改设置区就够了。

### 0.1.12 改坏了怎么办（先别慌）

```sh
sh /opt/esp32-iptv/tools/backup.sh          # 改之前先备份，养成习惯
sh /opt/esp32-iptv/tools/rollback.sh        # 列出已有备份
sh /opt/esp32-iptv/tools/rollback.sh /opt/esp32-iptv-backups/xxx.tar.gz   # 恢复（要输大写 YES）
```

所有配置都是**纯文本**，改错了把原值填回去再 `restart` 就行，不会把设备弄坏。

### 0.1.13 这一节的速查卡

| 我想…… | 改哪个文件 | 改完敲什么 |
|---|---|---|
| 加台 / 换源 | `/opt/esp32-iptv/iptv-channels.cfg` | `restart` |
| 设缓存（开 / 关 / 调大小） | `/opt/esp32-iptv/iptv-channels.sh` 顶部【用户设置区】 | `restart` |
| 调画质 / 帧率 / 分辨率 | `/opt/esp32-iptv/iptv-http.sh` 顶部 | `restart` |
| 改端口 | `/etc/init.d/esp32-iptv` 的 `PORT=6666` | 同步改板子 URL + `restart` |
| 看在不在跑 | — | `/etc/init.d/esp32-iptv status` |
| 验证出流 | — | `sh /opt/esp32-iptv/doctor.sh cctv1` |
| 改坏了救回来 | — | `sh /opt/esp32-iptv/tools/rollback.sh` |

> 更完整的「改哪个文件 → 怎么生效 → 怎么验证 → 怎么回滚」对照表在 **§17**。

---

## 1. 设备与网络准备

### 1.1 你需要这些东西

| 东西 | 本项目实际值 | 说明 |
|---|---|---|
| OpenWrt / iStoreOS 软路由 | `192.168.1.2` | 24 小时开着，负责推流 |
| ESP32-S3 网络电视板 | `192.168.1.65` | 刷了 **b273+** 固件，负责显示和播放 |
| 一台电脑 | 和上面设备同一局域网 | 用来 SSH 到软路由、浏览器配置板子 |
| 直播源 | m3u8 地址 | 写在频道表里，本项目用 IPv6 央视源 |

### 1.2 网络要求

- 软路由、板子、电脑都在同一个局域网（能互相 ping 通）。
- 软路由 LAN IP 固定（本项目 `192.168.1.2`）；DHCP 变动会导致板子里保存的 URL 失效。
- 端口 **6666** 不能被别的服务占用。
- 板子要能访问软路由的 6666（如果有访客网络隔离，要放行）。

### 1.3 怎么查 IP（小白常用）

```sh
# 在软路由上查自己的 LAN IP
ip -4 addr show br-lan | grep inet

# 从电脑 ping 板子（Windows/Linux/macOS 都可以）
ping 192.168.1.65

# 板子网页地址
http://192.168.1.65/nettv
```

### 1.4 怎么连上软路由（SSH 是什么）

- Windows：用 **FinalShell / Xshell / PuTTY** 新建 SSH 连接，主机 `192.168.1.2`，端口 22，用户 `root`，密码是你自己的路由器管理密码（记在仓库外的私人文件里，不写入本文件）。
- Linux/macOS：打开终端直接敲：

```sh
ssh root@192.168.1.2
# 提示 yes/no 时输 yes，然后输路由器管理密码（输入时不显示，正常）
```

- 不想每次输密码：用 `ssh-keygen` + `ssh-copy-id root@192.168.1.2`（可选，纯省事）。
- 传文件用 `scp`（在**电脑**上执行，不是软路由上）：

```sh
scp -r esp32-iptv/ root@192.168.1.2:/tmp/esp32-iptv
```

---

## 2. 需要装什么软件/库

### 2.1 软路由上必须有的

| 软件 | 作用 | 没有会怎样 | 安装命令 |
|---|---|---|---|
| `socat` | 监听 6666 端口，把连接转给脚本 | 服务起不来 | `opkg update && opkg install socat` |
| `wget` | 体检脚本抓流用 | doctor.sh 不能用 | `opkg install wget` |
| `xz` | 解压静态 ffmpeg 下载包 | `doctor.sh fix` 不能自动装 | `opkg install xz` |
| `ffmpeg`（系统版） | 只做音频兜底/诊断 | 音频旧端点不可用 | `opkg install ffmpeg` |
| **ffmpeg-static** | 真正干活的视频解码器（带 h264） | **只有声音没画面** | `sh /opt/esp32-iptv/tools/get-ffmpeg-static.sh` |
| `avmux` | 把音视频合成一条复用流 | 板子收不到流 | 交付包里已带静态二进制 |

一键装依赖：

```sh
ssh root@192.168.1.2
opkg update
opkg install socat wget xz ffmpeg
```

检查装好没有：

```sh
command -v socat && echo "socat OK"
command -v wget  && echo "wget OK"
command -v xz    && echo "xz OK"
/opt/esp32-iptv/ffmpeg-static -hide_banner -decoders 2>/dev/null | grep h264
```

> **重点坑**：iStoreOS 自带的 `/usr/bin/ffmpeg` **没有原生 h264 解码**（只有 `h264_v4l2m2m`，x86 软路由用不了）。视频必须走 `/opt/esp32-iptv/ffmpeg-static`。脚本已经自动优先用它，你不用改；但如果这个文件丢了，就只有声音没画面。

### 2.2 开发机（编译 avmux 时才需要）

| 软件 | 作用 | 安装 |
|---|---|---|
| `gcc` | 把 `avmux.c` 编译成静态二进制 | Ubuntu/Debian：`sudo apt install build-essential` |
| `python3` | 跑 `test-avmux.sh` 校验帧格式 | 一般系统自带 |
| `xxd` | 看二进制帧头 | `sudo apt install vim-common` |

**软路由上不需要 gcc**——编译在开发机做，编好 scp 过去即可。

---

## 3. 文件权限（拷贝后必做）

从 Windows 用 U 盘/解压拷贝的文件经常**丢失可执行权限**，表现是：服务起不来、`Permission denied`。

一键修复（在软路由上）：

```sh
sh /opt/esp32-iptv/tools/chmod-fix.sh
```

等价于手工执行：

```sh
chmod +x /opt/esp32-iptv/*.sh \
         /opt/esp32-iptv/esp32-iptv \
         /opt/esp32-iptv/avmux \
         /opt/esp32-iptv/ffmpeg-static \
         /etc/init.d/esp32-iptv \
         /opt/esp32-iptv/tools/*.sh
chmod 644 /opt/esp32-iptv/iptv-channels.cfg
```

核对权限（应该都能看到 `-rwxr-xr-x`）：

```sh
ls -l /opt/esp32-iptv/ /etc/init.d/esp32-iptv
```

如果是从交付包重新解压安装，`install-openwrt.sh` 已经自动 `chmod +x`，一般不用手工做这步。

---

## 4. 安装 / 升级 / 从旧版迁移

### 4.1 全新安装

```sh
# 【电脑】上传交付包解压后的目录
scp -r esp32-iptv/ root@192.168.1.2:/tmp/esp32-iptv

# 【软路由】安装
ssh root@192.168.1.2
sh /tmp/esp32-iptv/install-openwrt.sh

# 【软路由】装带 h264 的静态 ffmpeg（80MB，包里没带）
sh /opt/esp32-iptv/tools/get-ffmpeg-static.sh

# 【软路由】体检
sh /opt/esp32-iptv/doctor.sh cctv1
```

一键脚本会自动做：装依赖 → 停新旧服务 → 装文件到 `/opt/esp32-iptv/` → 安装工具脚本和 avmux 源码 → 迁移老式频道表 → 注册 procd 服务 → 开机自启 → 立即启动 → 打印端口和 LAN IP。

### 4.2 从 v12（ats-mini-iptv / 8080）升级

```sh
ssh root@192.168.1.2
/etc/init.d/ats-mini-iptv stop 2>/dev/null
/etc/init.d/ats-mini-iptv disable 2>/dev/null
mv /opt/ats-mini-iptv /opt/esp32-iptv
mv /etc/init.d/ats-mini-iptv /etc/init.d/esp32-iptv
```

然后按 4.1 上传新包跑 `install-openwrt.sh`（会保留现有频道表）。最后把板子 `/nettv` 里每条 URL 的端口从 8080 改成 **6666**。

> **千万不要**直接把包里的示例 `iptv-channels.cfg` 覆盖到软路由——那会冲掉你自己的频道列表。脚本只会在老格式时自动迁移，不会覆盖新格式。

### 4.3 卸载 / 彻底清理（想换成别的方案时）

```sh
/etc/init.d/esp32-iptv stop
/etc/init.d/esp32-iptv disable
rm -rf /opt/esp32-iptv
rm -f /etc/init.d/esp32-iptv
```

建议先执行 `sh /opt/esp32-iptv/tools/backup.sh` 留后路。

---

## 5. 目录结构与文件清单

软路由上最终应该长这样：

```
/opt/esp32-iptv/
├── README.md              # 本手册（完整版）
├── SOURCES.md             # 源码/二进制清单、编译与获取说明
├── esp32-iptv             # procd 服务脚本（同时复制到 /etc/init.d/esp32-iptv）
├── iptv-channels.sh       # 监听器：socat 单端口 6666
├── iptv-http.sh           # 核心：单 ffmpeg 双输出 + avmux
├── iptv-channels.cfg      # 频道表（你的频道都在这里）
├── doctor.sh              # 一键体检 + 修复
├── install-openwrt.sh     # 一键安装/更新
├── ffmpeg-static          # 静态 ffmpeg（80MB，带 h264）
├── avmux                  # 音视频复用小程序（二进制）
├── avmux-src/             # avmux 源码副本，方便直接在软路由上查看
│   ├── avmux.c
│   └── test-avmux.sh
└── tools/
    ├── verify-av.sh       # 端到端抓流验证（数帧）
    ├── backup.sh          # 一键备份
    ├── rollback.sh        # 从备份恢复（需输入 YES 确认）
    ├── get-ffmpeg-static.sh  # 下载静态 ffmpeg
    └── chmod-fix.sh       # 一键修权限
```

| 文件 | 能改吗 | 改完要做什么 |
|---|---|---|
| `iptv-channels.cfg` | ✅ 随便改 | `restart` |
| `iptv-http.sh` 顶部参数 | ✅ | `restart` |
| `esp32-iptv` 的 `PORT=` | ✅ | 同步改板子 URL + `restart` |
| `avmux` / `ffmpeg-static` | 二进制，见 `SOURCES.md` | 替换后 `chmod +x` + `restart` |
| `/etc/init.d/esp32-iptv` | 从 `esp32-iptv` 复制过去的副本 | 改完要再复制一次 |

---

## 6. 板子（ESP32-S3）怎么填

浏览器打开 `http://192.168.1.65/nettv`，每行四段：

```
分组|频道名|视频URL|音频URL
央视|央视一套|http://192.168.1.2:6666/cctv1/av|
卫视|山东卫视|http://192.168.1.2:6666/sd/av|
```

逐段解释：

| 段 | 填什么 | 常见错误 |
|---|---|---|
| 分组 | 自己起名，如 `央视`、`卫视` | 用太长名字挤爆 UI |
| 频道名 | 自己起名，如 `央视一套` | — |
| 视频 URL | `http://软路由IP:6666/<key>/av` | 写成 `/video`、端口写 8080 |
| 音频 URL | **留空**（什么都不填，但竖线 `\|` 要保留） | 填了独立音频地址 → 两条连接、不同步 |

- URL 中间 `cctv1` 是频道 key，必须和 `iptv-channels.cfg` 第一列一致。
- 保存即时生效，不用重启板子。
- 板子上操作：主菜单 → 网络播放 → 「网络电视」→ 选分组 → 选频道 → 播放窗变视频窗；播放窗里旋转换台，短按返回列表。
- 固件**推荐 b273+**：b234~b272 也认 AA55 单连接流，但是「到达即播」、会音画漂移和卡顿；低于 b234 的老固件才只认旧的 `/video` + `/audio` 双连接。服务端 v13.2 的相对 pts 时间轴要 b273+ 才真正生效。
- 如果之前在网页保存过 8080 的地址，**只需把端口改成 6666 再保存，不用重刷固件**。

---

## 7. 频道表怎么改

```sh
vi /opt/esp32-iptv/iptv-channels.cfg
/etc/init.d/esp32-iptv restart
```

格式：

```
key|频道名|源URL
cctv1|央视一套|https://example.com/channel001/1080p.m3u8
sd|山东卫视|https://example.com/sd.m3u8
```

规则：

- key 允许字母/数字/下划线/短横线/**加号**（`cctv5+` 这类台名 v13.4 起已可用），**别用中文和空格**；短一点好记（`cctv1`、`sd`）。其余字符（`/`、`.`、`..`、空格）一律拒绝，防路径穿越。
- 源支持 HLS(m3u8)、IPv6、rtmp 等 ffmpeg 能读的协议。
- IPv6 源必须带方括号：`http://[2409:...]:6410/path/index.m3u8?...`，少了会解析失败。
- 加新台之后，板子 `/nettv` 也要加一行，URL 用新 key。
- 想临时验证某个源能不能用，浏览器/软路由访问 `http://127.0.0.1:6666/cctv1/debug`（把 key 换掉）看解析和试转码结果。

### 7.1 频道清单转换工具（批量加台用它，别手工抄）

手工往两边写频道容易把 key 写错（非法字符 / 两边对不上 / 404）。本包内置了
**频道清单转换工具**（`频道清单转换工具/` 目录，四个版本任选其一）：

- 从一份 m3u/txt 清单**一次生成四份文件**：① 服务端 `iptv-channels.cfg`、
  ② 板子 `/nettv` 两段式列表、③ 四段式列表、④ 检查报告；
- key 规则内置并两边强制一致：只允许字母/数字/下划线/加号/减号、**最长 8 位**、
  空格剔除不占位、汉字自动转拼音首字母小写（`山东卫视`→`sdws`）、
  重名自动 `_2/_3` 且不超 8 位、名称只保留 `group-title=` 之前；
- 四个版本：**独立 exe**（Windows 双击即用，推荐）、网页版（离线静态页）、
  Python 版（命令行/图形窗口）、易语言版（源码文本，照《导入说明.txt》导入编译）；
- 详细用法见本包 `频道清单转换工具/README.md`，或主仓库 README 的
  「频道清单转换工具」章节。

转换完记得两步都要做：① 的内容上传到路由器并 `/etc/init.d/esp32-iptv restart`，
② 的内容粘到板子 `/nettv` 保存——只改一边仍是 404 / 无信号。

---

## 8. 日常运维命令

```sh
/etc/init.d/esp32-iptv start        # 启动
/etc/init.d/esp32-iptv stop         # 停止
/etc/init.d/esp32-iptv restart      # 重启（改完配置必做）
/etc/init.d/esp32-iptv status       # 状态：running 就是活的
netstat -ltn | grep 6666            # 看端口
logread | grep esp32-iptv           # 看日志
ps w | grep -E 'ffmpeg|avmux|socat' # 看推流进程
```

**按需推流是正常的**：没人看的时候只有 socat 监听，没有 ffmpeg 进程；板子一连上才会出现 `ffmpeg-static` 和 `avmux`，断开自动退出。这不是服务挂了。

---

## 9. 验证与体检

### 9.1 一键体检（首选）

```sh
sh /opt/esp32-iptv/doctor.sh cctv1
sh /opt/esp32-iptv/doctor.sh fix cctv1   # 缺 h264 时自动下载静态 ffmpeg
```

看这几行：

- `视频帧(JPEG FFD8): 223` —— 大于 0 才说明软路由侧出图正常；
- `音频块头(AA55 41): 35` —— 大于 0 说明声音也进流了；
- 端口 `:6666` 在监听；
- 解码器列表里有 `h264`、`mjpeg`、`libmp3lame`。

> doctor.sh 已修过一个坑：抓流用 `wget -T 8` 对无限流不会自己退出。现在改成后台 + `sleep 9` + `kill` 硬限时，**9 秒左右必定跑完**，不会卡死终端。

### 9.2 更详细的端到端验证

```sh
sh /opt/esp32-iptv/tools/verify-av.sh cctv1 8
```

会打印视频帧头数、音频块头数、JPEG 开始/结束标记数，并给出结论。抓到的原始流留在 `/tmp/esp32-verify-cctv1.bin`，可以 `xxd -l 64` 看帧头。

### 9.3 手动诊断（高级）

```sh
# 纯文本诊断：源解析、解码器、试转码
printf 'GET /cctv1/debug HTTP/1.1\r\nHost: 127.0.0.1:6666\r\n\r\n' | socat - TCP:127.0.0.1:6666

# 抓 10 秒复用流
( printf 'GET /cctv1/av HTTP/1.1\r\nHost: 127.0.0.1:6666\r\n\r\n'; sleep 10 ) | \
  socat - TCP:127.0.0.1:6666 > /tmp/av-test.bin
xxd -l 96 /tmp/av-test.bin    # HTTP 头之后应看到 AA 55 56（视频）或 AA 55 41（音频）
```

---

## 10. 备份与回滚

### 10.1 备份

```sh
sh /opt/esp32-iptv/tools/backup.sh
```

结果在 `/opt/esp32-iptv-backups/esp32-iptv-年月日_时分秒.tar.gz`，包含整个 `/opt/esp32-iptv/` 和服务脚本。建议：改频道表大批量操作前、升级前各备份一次。

手工备份也行：

```sh
tar czf /opt/esp32-iptv-backups/manual.tar.gz -C / opt/esp32-iptv etc/init.d/esp32-iptv
```

### 10.2 回滚（改坏了）

```sh
# 先看看有哪些备份
sh /opt/esp32-iptv/tools/rollback.sh

# 确认后恢复（会要求手工输入大写 YES）
sh /opt/esp32-iptv/tools/rollback.sh /opt/esp32-iptv-backups/esp32-iptv-20261130_234500.tar.gz
```

脚本会先自动备份**当前状态**再覆盖，所以恢复错了也还有救。

### 10.3 只恢复频道表（最常见）

```sh
# 从备份里挑出频道表
tar xzf /opt/esp32-iptv-backups/esp32-iptv-xxx.tar.gz -C /tmp opt/esp32-iptv/iptv-channels.cfg
cp /tmp/opt/esp32-iptv/iptv-channels.cfg /opt/esp32-iptv/iptv-channels.cfg
/etc/init.d/esp32-iptv restart
```

---

## 11. 排错 FAQ

### 11.1 按顺序排查（先看软路由，再看板子）

1. `/etc/init.d/esp32-iptv status` 是不是 `running`？
2. `netstat -ltn | grep 6666` 有没有监听？
3. `sh /opt/esp32-iptv/doctor.sh cctv1` 视频帧/音频块是不是都大于 0？
4. 上面都 OK 才轮到板子：URL 端口对不对、音频 URL 是不是空的、固件是不是 **b273+**（b234~b272 能播但会音画漂移、卡顿）。

### 11.2 现象表

| 现象 | 原因 / 处理 |
|---|---|
| 板子连上没画面 | 固件太老（需 **b273+**）；URL 填成 `/video`；音频 URL 没留空；key 拼错 |
| 有画面没声音 | 音频 URL 填了内容；doctor 看音频块是否为 0；检查 I2S 音量/接线 |
| 只有声音没画面 | **静态 ffmpeg 缺失或无 h264**：`ls -l /opt/esp32-iptv/ffmpeg-static`，跑 `doctor.sh fix` |
| 404 | key 不在 `iptv-channels.cfg`，或 key 含中文/空格 |
| IPv6 源不出图 | 地址必须 `http://[2409:...]:port/path`，方括号不能省；跑 `debug` 端点看解析 |
| 6666 被占 | `netstat -ltnp \| grep 6666` 找 PID；旧 8080/6611 残留直接 kill |
| 画面卡 / 声音断续 | 先确认板子 `/log` 的 `fw=` 是 b273+ 编译时间（老固件音频缓冲失控）；再降 `FPS=25`→20/16、`QUALITY=12`→16；b273 已带 220ms 抖动缓冲 |
| 换台黑屏几秒 | 正常：断连 + 重连 + 首帧解码约 1~3 秒 |
| 画面打闪 | b234 起已修（双缓冲 + 播放期禁止整屏重画）；仍出现先确认固件编译时间 |
| WiFi 被关 | b234 起已修（电视音频断流不再触发重启 WiFi） |
| 音视频不同步 | **必须 b273+**（pts 统一时间轴）；b234~b272 是「到达即播」会漂移。另确认没填独立音频 URL |
| 断网后立刻黑屏 | ①断的是板子↔路由器 Wi-Fi（缓存救不了）；②`CACHE_SEC=0`；③改了没 restart。见 §12.7 |
| 缓存回放画面在重复 | 正常，直播缓存就是循环重播最近 1~2 分钟 |
| 改了缓存没生效 | 九成忘了 `/etc/init.d/esp32-iptv restart`；`logread \| grep 'avmux: 缓存'` 确认 |
| `Permission denied` | 跑 `sh /opt/esp32-iptv/tools/chmod-fix.sh` |
| 服务反复重启 | `logread \| grep esp32-iptv` 看崩溃原因；频道源不可达最常见 |
| 板子离线抓不到日志 | 检查板子电源/网线/WiFi；`ping 192.168.1.65` |

---

## 12. 参数调优 + 断网缓存完整说明

**改哪个文件，先分清**：

| 想改的东西 | 改这个文件 | 改完 |
|---|---|---|
| 画质 / 帧率 / 分辨率 / 码率（`FPS` `QUALITY` `WIDTH` `HEIGHT` `ABR`） | `/opt/esp32-iptv/iptv-http.sh` 顶部 | `restart` |
| **断网缓存 4 个开关**（推荐） | `/opt/esp32-iptv/iptv-channels.sh` 顶部【用户设置区】 | `restart` |
| 端口 `PORT` | `/etc/init.d/esp32-iptv` 与 `iptv-channels.sh`（两处要一致） | 同步改板子 URL + `restart` |

`iptv-http.sh` 顶部完整变量表（改完 restart）：

| 变量 | 默认 | 说明 |
|---|---|---|
| `FPS` | 25 | 输出帧率；ESP32-S3 实测 25 流畅，弱网降 20/16 |
| `QUALITY` | 12 | MJPEG 质量：数值越小越清晰、越大越省带宽 |
| `WIDTH` / `HEIGHT` | 220 / 166 | 输出分辨率，和屏幕匹配 |
| `ABR` | 128 | MP3 码率 kbps |
| `CACHE_SEC` | 60 | **断网缓存**：保留最近多少秒音视频；`0`=关闭，上限 120 |
| `CACHE_MB` | 24 | 环形缓存大小（MB）。实测 125KB/s → 1 分钟约 7.3MB、2 分钟约 14.7MB |
| `CACHE_FILE` | 空 | 留空用内存环；填路径（如 `/mnt/sda1/avcache.bin`）则落盘，适合内存小的路由 |
| `SRC_TIMEOUT_MS` | 1500 | 上游静默多久判定「断流」并开始回放缓存 |

> `iptv-http.sh` 里的缓存值是**兜底默认值**。只要 `iptv-channels.sh` 设置区 export 了同名变量，就以设置区的为准。两处别改成不一样的值，否则自己会搞混。

### 12.1 缓存到底是个什么东西（先懂再用）

上游直播源断网、**但板子到路由器的 Wi-Fi 还连着**时，`avmux` 会把刚才存下来的最近一段音视频按原节奏**循环回放**给板子，画面和声音不会立刻黑掉，能续 1~2 分钟；源一恢复，自动退出回放、接着播实时流。

- 缓存做在 `avmux` 里（ffmpeg 与 socket 之间的唯一通路），正常播放时只是顺手把每个包复制一份存起来，**不改变发送节奏、不会让正常播放变卡**，也不用再起一个 ffmpeg。
- 回放时 `avmux` 把每个包的 `pts` **重写成连续递增**，否则板端 b273+ 按 pts 判「迟到」会把回放帧全丢掉、反而黑屏。这一条是 v13.2 能和板端音画同步配合的关键，**别改**。
- 回放的是刚才那 1~2 分钟内容在**循环重播**，不是新的直播节目 —— 直播缓存只能做到这样，不可能「断网还能看新内容」。
- **两种断网要分清**：

| 断在哪 | 缓存能不能救 |
|---|---|
| 路由器 ↔ 上游直播源 断了（板子 Wi-Fi 还在） | ✅ 能，这正是缓存的用途 |
| 板子 ↔ 路由器 Wi-Fi 断了 | ❌ 不能。TCP 已断、收端都不在，路由器侧救不了，只能等 Wi-Fi 恢复重连 |

### 12.2 手把手：怎么添加 / 设置缓存

**先说结论：v13.2 装好就默认开着 `CACHE_SEC=60`（1 分钟），你什么都不用做就已经有缓存了。**
所谓「添加缓存」不是新装一个软件，只是**调它的四个数字**。

#### 第 1 步：打开设置文件

```sh
ssh root@192.168.1.2
vi /opt/esp32-iptv/iptv-channels.sh
```

往下翻到顶部那段【用户设置区】，长这样：

```sh
CACHE_SEC="${CACHE_SEC:-60}"
CACHE_MB="${CACHE_MB:-24}"
CACHE_FILE="${CACHE_FILE:-}"
SRC_TIMEOUT_MS="${SRC_TIMEOUT_MS:-1500}"
```

#### 第 2 步：改成你要的值

只想「断网多撑一会儿」，改第一行就够了。例如续播 2 分钟：

```sh
CACHE_SEC="${CACHE_SEC:-120}"
```

四个一起调的完整例子（续播 2 分钟、缓存 32MB、静默 2 秒判断流）：

```sh
CACHE_SEC="${CACHE_SEC:-120}"
CACHE_MB="${CACHE_MB:-32}"
CACHE_FILE="${CACHE_FILE:-}"
SRC_TIMEOUT_MS="${SRC_TIMEOUT_MS:-2000}"
```

> `vi` 操作：按 `i` 进入编辑 → 改数字 → 按 `Esc` → 输 `:wq` 回车保存。用 FinalShell 的话直接双击文件改，更省事。

#### 第 3 步：必须重启

```sh
/etc/init.d/esp32-iptv restart
```

**不重启就还是旧值在跑**，这是最常见的「我改了怎么没用」。

#### 第 4 步：确认生效

```sh
logread | grep 'avmux: 缓存'
# 期望：avmux: 缓存 120 秒 / 32 MB / 内存
```

> 这行日志要**板子连上电视之后**才有（服务是按需推流的，没人看时 avmux 没启动）。

#### 另一种改法（也能用）

直接改 `/opt/esp32-iptv/iptv-http.sh` 顶部同名的 `CACHE_SEC=60` 等行，效果一样。
但**推荐改 `iptv-channels.sh` 设置区**：那是专门留给用户的地方，核心推流脚本一个字不用碰，改坏了也好找。两种方式**二选一**，别两边都改成不同的值。

#### 想彻底关掉

把 `CACHE_SEC` 设成 `0`，重启即可。关掉后断网立即黑屏，但省内存。

### 12.3 四个开关分别管什么

| 变量 | 默认 | 大白话 | 什么时候调 |
|---|---|---|---|
| `CACHE_SEC` | `60` | 断网后能续播多少秒 | 想撑 2 分钟写 `120`（最大 120）；写 `0` = 关闭 |
| `CACHE_MB` | `24` | 拿多少 MB 内存 / 磁盘存画面声音 | 内存小降 `16`；续播更久就加大；见 §12.4 |
| `CACHE_FILE` | 空 | 留空=存内存（最快）；填路径=存 U 盘 | 内存小于 256MB、或想存更久，见 §12.5 |
| `SRC_TIMEOUT_MS` | `1500` | 上游多少毫秒没数据算「断流」、开始回放 | 网络卡顿容易误触发 → 调大 `3000`；想断网后更快接上 → 调小 `800` |

### 12.4 缓存该给多大？怎么算

实测本项目码率约 **125 KB/s**（视频 109.5 + 音频 15.6 KB/s，220×166 q12 / 25fps / 128kbps）：

| 想续播 | 大约要存 | 建议 `CACHE_MB` |
|---|---|---|
| 30 秒 | ≈ 3.7 MB | 8 |
| **1 分钟（默认）** | ≈ 7.3 MB | **24**（默认，留足余量） |
| 2 分钟 | ≈ 14.7 MB | 24 ~ 32 |
| 想更久 | 上限 `CACHE_SEC=120`，≈ 14.7 MB | 32 |

**换算公式**：`CACHE_MB ≥ 续播秒数 × 125 KB/s ÷ 1024 × 1.5（留余量）`

- `CACHE_MB` 不够时会**自动丢最老的包**，实际能续播的时间比 `CACHE_SEC` 短，不会撑爆内存。
- `CACHE_SEC` 最大 120 秒（源码里已钳位），`CACHE_MB` 允许 4 ~ 256 MB。
- 画质调高（`QUALITY` 调小 / `FPS` 调大）码率会涨，按实测再放大 `CACHE_MB`。

### 12.5 内存不够：用 U 盘当缓存

```sh
# 1. 插上 U 盘，看认成哪个路径（一般 /mnt/sda1）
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

`avmux` 会按 `CACHE_MB` 预分配这个文件（mmap 落盘），每次服务启动重建，不用担心残留旧数据。
确认生效：`logread | grep 'avmux: 缓存'` 末尾应显示 **「文件」** 而不是「内存」。

> U 盘别拔：服务运行期间文件一直在用，拔了会导致推流异常。要拔先 `stop` 服务。

### 12.6 怎么确认缓存真的在工作（三种办法）

**办法一：看启动日志**（最快）

```sh
logread | grep 'avmux: 缓存'
# avmux: 缓存 60 秒 / 24 MB / 内存
```

没有这行 → 检查 `CACHE_SEC` 是不是 `0`、有没有 `restart`、板子有没有连上电视。

**办法二：实测断网**（最直观）

1. 板子正常看电视，画面声音都正常；
2. 把软路由的**外网 / 上游直播源**断掉（**千万别断板子的 Wi-Fi**）；
3. **期望**：画面继续播刚才那 1~2 分钟的内容（会循环），不是立刻黑屏；
4. 恢复上游 → 自动退出回放，接回实时流。

**办法三：抓流看 pts**

```sh
( printf 'GET /cctv1/av HTTP/1.1\r\nHost: 127.0.0.1:6666\r\n\r\n'; sleep 10 ) | \
  socat - TCP:127.0.0.1:6666 > /tmp/av-test.bin
```

正常或回放期间，视频/音频包头的 `pts` 都应该是**只增不减**的；若发现回退，说明跑的不是 v13.4 的 `avmux`。

### 12.7 缓存 FAQ

| 疑问 | 回答 |
|---|---|
| 装完还要「添加」缓存吗？ | 不用，默认 `CACHE_SEC=60` 已开。要改的只是数字 |
| 改完没生效？ | 九成是忘了 `/etc/init.d/esp32-iptv restart` |
| 断网还是立刻黑屏？ | ①断的是板子 Wi-Fi（缓存救不了）；②`CACHE_SEC=0`；③上游不是「静默」而是直接把 ffmpeg 打挂了，看 `logread` |
| 回放画面在重复？ | 正常，直播缓存就是循环重播最近一段 |
| 缓存会不会拖慢正常播放？ | 不会，正常时只多一次内存拷贝 |
| 内存小的路由能开吗？ | 能：把 `CACHE_MB` 降到 `8`、或填 `CACHE_FILE` 放 U 盘 |
| 源恢复后能自动接回去吗？ | 能，`replay()` 检测到 FIFO 有新数据就退出回放续播（代码已实现，待上机实测确认） |
| 想关掉？ | `CACHE_SEC=0` + `restart` |

端口在 `/etc/init.d/esp32-iptv` 的 `PORT=6666` 和 `iptv-channels.sh` 的 `PORT="${PORT:-6666}"`，两处要一致；改了必须同步改板子 URL。

---

## 13. 源码、二进制与编译

完整说明见同目录 **`SOURCES.md`**，这里只列要点：

- **avmux**：有源码 `avmux/avmux.c`（也复制到软路由 `/opt/esp32-iptv/avmux-src/`）。在开发机跑 `bash avmux/test-avmux.sh` 可自动 `gcc -O2 -static` 编译并校验帧格式；编好 scp 到 `/opt/esp32-iptv/avmux`。
- **ffmpeg-static**：第三方静态构建，80MB 不随包附带；用 `tools/get-ffmpeg-static.sh` 或 `doctor.sh fix` 下载。
- **板端固件**：不在这个包里，日常只改 `/nettv` 网页即可；只有改帧协议/默认 URL 才需要重编板端固件。
- **所有 `.sh` 都是纯文本**，用 vi/nano 直接改，改完 `chmod +x` + `restart`。

---

## 14. 技术原理与踩坑记录

### 14.1 一条连接怎么来的

```
IPTV 源(m3u8) → 1 个 ffmpeg 解一次码
                 ├─ 视频 → MJPEG → FIFO ─┐
                 └─ 音频 → MP3   → FIFO ─┴─ avmux 合成 AA55 帧 → TCP 6666 → 板子
```

帧格式：`AA 55 | type(0x56视频/0x41音频) | seq | len(4B大端) | pts(4B大端) | payload`。`pts` 是**流内相对毫秒**（从 1000 起按真实墙钟 1:1 单调递增，回放缓存时同样只增不减），音视频同源同一时间轴；**板端固件 b273+ 才真正按 pts 到期播出**，画面与声音对齐。老固件把 pts 只当日志、收到即播，网络抖动或主循环繁忙时会漂移。

### 14.2 历史踩坑（都修好了，留档防再犯）

1. 系统 ffmpeg 无原生 h264 → 用静态版。
2. 静态 ffmpeg DNS 失效 → 先解析域名成 IP，带 `Host:` 头直连。
3. IPv6 被冒号截断 → `[IPv6]:port` 原样保留。
4. 两个 ffmpeg 各拉一路 → 不同步；改单 ffmpeg + avmux。
5. 两条 TCP 挤爆 LWIP → 板端只要 1 条连接。
6. 黑屏 0 帧 → 板端 `rxDeadline` 无符号下溢，改 `millis()`。
7. 无声 → Content-Type 被当文本；固定 `application/octet-stream`。
8. 打闪 → 半帧提交 + 700ms 整屏重画；双缓冲 + 播放期禁止重画。
9. WiFi 被关 → 电视音频断流误触发 NetRadio 重启 WiFi；跳过。
10. 主循环卡死 → 板端 25 秒 FreeRTOS 看门狗。
11. 端口混乱 → 8080/6611 双监听；统一 6666 并清残留。
12. busybox ash 管道抓流卡死 → doctor 改 `wget` 后台硬限时。

---

## 15. 术语表

| 词 | 大白话解释 |
|---|---|
| SSH | 远程登录软路由的命令行方式，相当于"用键盘操纵另一台电脑" |
| scp | 通过 SSH 传文件的命令 |
| root | 软路由的最高权限账号 |
| LAN IP | 软路由在局域网里的地址，本项目 `192.168.1.2` |
| init.d / procd | OpenWrt 的服务管理机制，负责开机自启和崩溃重启 |
| socat | 把网络连接转给脚本执行的小工具 |
| ffmpeg | 音视频转码工具；"静态版"指把所有库打包进去的独立可执行文件 |
| h264 | 常见视频压缩格式，解码它需要专门的编码器 |
| MJPEG | 一帧一张 JPEG 图片串起来的视频流，板子最好解 |
| MP3 | 音频压缩格式 |
| m3u8 | 网络直播的播放列表文件（HLS） |
| FIFO | 管道文件，ffmpeg 写进去、avmux 读出来 |
| AA55 / 帧头 | 自定义数据包的开头标记，用来区分视频/音频 |
| PTS | 音视频共用的时间戳，用来对齐画面和声音 |
| `chmod +x` | 给文件加"可执行"权限 |
| `restart` | 停掉再启动服务，让新配置生效 |
| b273 | 板子固件版本号；**b273+ 才真正按 pts 播出**（音画同步），b234~b272 能播但会漂移 |
| AA55 / 帧头 | 自定义数据包的开头标记，用来区分视频/音频 |
| pts | 音视频共用的时间戳；从 1000 起、与真实墙钟 1:1 的流内相对毫秒（v13.3 起，v13.4 未变），板端用它对齐画面和声音 |
| 断网缓存 | 上游源断了以后，把刚才 1~2 分钟的内容循环回放给板子 |
| 环形缓存 | 固定大小、写满了就覆盖最老内容的一块存储 |
| 【用户设置区】 | `iptv-channels.sh` 顶部专门留给用户改的 4 行缓存开关 |
| `opkg` | OpenWrt 装软件的命令（相当于 Ubuntu 的 `apt`） |
| `logread` | 看 OpenWrt 系统日志的命令 |

---

## 16. 版本与兼容矩阵

| 组件 | 要求 | 说明 |
|---|---|---|
| 软路由 | OpenWrt / iStoreOS（本项目 `192.168.1.2`） | 需 socat；ffmpeg 做音频兜底 |
| 服务端 | esp32-iptv **v14**（本手册对应版本） | 目录 `/opt/esp32-iptv`，端口 6666 |
| 板子固件 | **b273+** | 认 AA55 单连接复用流，且按 pts 统一时间轴播出 |
| 板子 URL | `http://192.168.1.2:6666/<key>/av` | 音频 URL 留空 |
| 源 | HLS / IPv6 / rtmp | ffmpeg 能读即可 |

| 版本 | 变化 |
|---|---|
| v11 | 双连接 `/video`+`/audio`，两个 ffmpeg 各拉一次流，不同步 |
| v12 | 单 ffmpeg 双输出 + avmux，`/av` 单连接；目录 `/opt/ats-mini-iptv`、端口 8080 |
| v13 | 改名 `esp32-iptv`、端口 6666、doctor 硬限时、统一文档 |
| v13.1 | 补齐 avmux 源码/自测脚本、备份/回滚/验证/权限/下载工具、`SOURCES.md`、小白手册 |
| **v14** | **起播心跳 + 代理自动探测**：`avmux.c` 升 v14——真实视频/音频帧到达前每 1000ms 发一帧 834B 合法静音 MP3（0x41），板端 4 秒收流死线内持续续命，最长 12 秒窗口，真实帧到达即停；关键修复：FIFO 改 `O_NONBLOCK` 打开（阻塞 open 会卡到 ffmpeg 就绪、心跳没机会跑）+ POLLIN-only 读取。同版 `iptv-http.sh` 新增 R192c 代理探测：静态 ffmpeg 自带 DNS 失效时用 socat 探测本机代理端口（7890/7892/7893/9999/1080），探到自动加 `-http_proxy` 走代理解析域名，探不到回退直连；`PROXY_URL=off` 可关。修复电视反复「收流超时」黑屏 |
| **v13.5** | **换台/起播音频不再破音（R191bn）**：`avmux.c` 升 v13.5，音频 FIFO 读到 `ID3` 开头的标签块按 syncsafe size 跳过（不 emit、不进缓存；若同一块里标签后还跟着真实音频则只发后半段）；配合板端 **b278** 的 `netRadioFeedExternalMP3()` 兜底丢弃 ID3 块。根治换台/起播瞬间 `MP3 invalid Huffman code words` / `overran end of bitstream`。视频分支、pts 墙钟、缓存回放、空闲退出、`iptv-http.sh` 参数一项未动；README / SOURCES 升 v13.5；**不再生成任何压缩包** |
| **v13.4** | **换台不再「卡住好久」+ 清残留 + 无信号提示（R191bk）**：①`iptv-http.sh` 频道 key 白名单放行 `+`（`cctv5+` 实测已有码流），`cleanup()` 加 kill avmux、avmux 改后台 + `wait`；②`avmux.c` 升 v13.4：上游 0 数据且缓存空超过 **30 秒自动退出**、回放写 socket 失败立即退出，根治换台后僵尸 avmux 堆积（实测清理前 39 个）；③配合板端 **b277**：连上后连续 2 次「4 秒 0 数据」约 10 秒判无信号，视频区显示「无信号 / 请换台」并停止重连，换台自动恢复；④pts 时间轴与缓存逻辑**一项未动**；README / SOURCES 升 v13.4；**不再生成任何压缩包** |
| **v13.3** | **修复「越播越卡」（R191bj）**：`avmux.c` 的 pts 改按真实墙钟 1:1 生成（去掉 200ms 钳位造成的累积欠账），断源回放同步改墙钟 pts；配合板端 **b276** 的 `avPtsDue()` 漂移自动重校准，不再全量判迟到丢帧；README / SOURCES 升 v13.3；**不再生成任何压缩包** |
| **v13.2** | **配合板端 b273**：`avmux.c` 改流内相对 pts（1000 起）、`/av` 补 `-reconnect` / `-rw_timeout`；**新增断网缓存**（`CACHE_SEC` / `CACHE_MB` / `CACHE_FILE` / `SRC_TIMEOUT_MS`）与回放 pts 重写；`iptv-channels.sh` 顶部新增【用户设置区】；README / SOURCES 重写为小白完整手册；**不再生成任何压缩包** |

> 板端 b273 与服务端 v13.2 是**配套**的：v13.2 发的相对 pts 要 b273+ 才真正用于调度；老固件能播，但享受不到音画同步与抖动缓冲。**v13.3 / b276 起修复「越播越卡」**：推流端 pts 与真实墙钟 1:1（不再按包间隔累加、不再钳到 200ms）、板端基准漂移自动重校准，长时间播放不再全量丢帧。**v13.4 / b277 起换台不再「卡住好久」**：上游源 404 或频道名非法时服务端 0 码流，板端约 10 秒在视频区显示「无信号 / 请换台」并停止反复重连，换台自动恢复；服务端同时放行带 `+` 的 key、并给 avmux 加 30 秒空闲退出避免僵尸进程堆积。**v13.5 / b278 起换台/起播音频不再破音**：mp3 流开头的 ID3v2 标签不是音频帧，服务端已跳过、板端再兜底丢弃，起播瞬间的 Huffman 错误消失。**v14 / b279+ 起电视不再「收流超时」**：上游首帧普遍要 4~6 秒、板端 4 秒就判死——v14 起播心跳在真实帧到达前每秒发一帧静音 MP3 续命（最长 12 秒），真实帧到达即停；实测心跳 1 秒起、首帧 4.6~5.3 秒的源也能正常起播。同版静态 ffmpeg 拉流支持自动走本地代理（探测 7890 等端口）。

---

## 17. 怎么修改东西（一张表全说清）

> 这一节回答：「我想改点东西，到底该动哪个文件、改完怎么让它生效、怎么知道改对了、改坏了怎么救」。
> 所有配置都是**纯文本**，用 `vi` / `nano` / FinalShell 直接编辑；**日常改动不需要编译任何东西、更不用重刷板子固件**。

### 17.1 改动总表

| 我想改什么 | 改哪个文件（软路由上） | 具体改哪 | 改完必做 | 怎么验证 | 改坏了怎么办 |
|---|---|---|---|---|---|
| 加台 / 删台 / 换直播源 | `/opt/esp32-iptv/iptv-channels.cfg` | 每行 `key\|名称\|源URL` | `restart` | `sh doctor.sh <key>` 有视频帧 | 从备份恢复 cfg |
| **断网缓存开 / 关 / 大小** | `/opt/esp32-iptv/iptv-channels.sh` | 顶部【用户设置区】4 行 | `restart` | `logread \| grep 'avmux: 缓存'` | 填回 `60 / 24 / 空 / 1500` |
| 画质 / 帧率 / 分辨率 / 码率 | `/opt/esp32-iptv/iptv-http.sh` | 顶部 `FPS` `QUALITY` `WIDTH` `HEIGHT` `ABR` | `restart` | `doctor.sh` 看帧数、板子看画面 | 填回 `25 / 12 / 220 / 166 / 128` |
| 端口 6666 | `/etc/init.d/esp32-iptv` **和** `iptv-channels.sh` | 两处 `PORT=` 要一致 | 同步改板子 URL + `restart` | `netstat -ltn \| grep 新端口` | 改回 6666 |
| 开机自启 / 崩溃重生 | `/etc/init.d/esp32-iptv` | `START` / `respawn` | `restart` | `status` 显示 running | 备份恢复服务脚本 |
| 复用器逻辑 / 帧格式 | 开发机的 `avmux/avmux.c` | C 源码 | `gcc -O2 -static` 重编 → scp 覆盖 `avmux` → `chmod +x` → `restart` | `test-avmux.sh` | 用备份的 `avmux` 覆盖回去 |
| 板子上显示的频道名 / URL | 浏览器 `http://192.168.1.65/nettv` | 网页里改，保存即生效 | 不用重启 | 板子选台能播 | 重新填一遍 |

### 17.2 万能四步法（改什么都照这个来）

```sh
# ① 改之前先备份（养成习惯，一次就行）
sh /opt/esp32-iptv/tools/backup.sh

# ② 编辑（这里以频道表为例，换成上表里任一文件都可以）
vi /opt/esp32-iptv/iptv-channels.cfg

# ③ 重启 —— 最容易漏的一步！不敲就是旧配置在跑
/etc/init.d/esp32-iptv restart

# ④ 验证
/etc/init.d/esp32-iptv status
sh /opt/esp32-iptv/doctor.sh cctv1
```

### 17.3 改了没生效？按顺序查这 5 条

1. **有没有 `restart`？** —— 九成问题出在这里。
2. **改的是 `/opt/esp32-iptv/` 里的文件吗？** 改到 `/tmp/esp32-iptv/`（当初上传的临时目录）是没用的，服务只认 `/opt/esp32-iptv/`。
3. **两处是不是不一致？** 端口在 init.d 和 iptv-channels.sh 两处；缓存值在 iptv-channels.sh 和 iptv-http.sh 两处（二选一即可，别填成不同值）。
4. `logread | grep esp32-iptv | tail -20` 看服务有没有报错。
5. 权限丢了？`sh /opt/esp32-iptv/tools/chmod-fix.sh`。

### 17.4 哪些改动**不用**重刷板子固件

加台、改源、调画质、设缓存、改端口（同步改板子 URL 即可）、改服务参数 —— **全都不用重编固件、不用重烧**。
只有「改 AA55 帧头 / 改板端 UI / 改板子默认 URL」才需要动 `ats-mini/` 工程并跑 `./build.sh 16M`。

### 17.5 「怎么运行」一句话总结

装完 `install-openwrt.sh` 就**已经在跑且开机自启**了；日常只有四条命令：`status` / `start` / `stop` / `restart`（见 §0.1.8、§8）。
没人看电视时 `ps` 里看不到 ffmpeg 是**正常的**（按需推流），板子一连上自动开推，断开自动退出。

### 17.6 完整学习路径（不知道从哪看起就照这个走）

1. 第一次装 → **§0.1**（一条主线，12 步）
2. 加台 → **§7** ／ 板子填地址 → **§6**
3. 设缓存 → **§12.2**（手把手）＋ **§12.4**（给多大）＋ **§12.6**（怎么验证）
4. 卡了 / 黑屏 → **§11.2 现象表**
5. 想自己编译 avmux → **§13** ＋ `SOURCES.md` 第 3 节
6. 不懂的词 → **§15 术语表**
