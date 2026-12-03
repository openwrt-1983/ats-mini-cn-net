#!/usr/bin/env bash
#
# Build ats-mini-cn-net for both flash sizes and publish a GitHub release.
#
# The tag carries the iteration, the file names never do:
#
#   tools/release.sh          -> tag ats-mini-cn-net     (this reset)
#   tools/release.sh 1        -> tag ats-mini-cn-net-1   (first source change)
#   tools/release.sh 2        -> tag ats-mini-cn-net-2
#
# Every release ships the same attachments, always with the same names, so
# download links, tutorials and flashing scripts keep working across versions.
# Each zip carries the five flashable images for its variant, named with the
# address they belong to:
#
#   ats-mini-cn-net_8M.zip   8 MB boards:
#       ats-mini-cn-net_8M_bootloader_0x000000.bin   -> 0x0
#       ats-mini-cn-net_8M_partitions_0x008000.bin   -> 0x8000
#       ats-mini-cn-net_8M_boot_app0_0x00e000.bin    -> 0xe000
#       ats-mini-cn-net_8M_app_0x010000.bin          -> 0x10000
#       ats-mini-cn-net_8M_merged_0x000000.bin       -> 0x0 (whole 8 MB chip)
#   ats-mini-cn-net_16M.zip  16 MB boards: the same five files, 16 MB image
#   MD5SUMS.txt
#
# The firmware version shown on the device stays "ats-mini-cn-net" (VER_NAME);
# the iteration lives only in the tag and the release title.
#
# After publishing, every superseded tag is deleted: the repository keeps
# exactly one tag (the latest release), and each release's own tag always
# outlives the older ones it replaces.
#
# Environment:
#   GITHUB_TOKEN   required, token with repo scope
#   GITHUB_REPO    default openwrt-1983/ats-mini-cn-net
#
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="${GITHUB_REPO:-openwrt-1983/ats-mini-cn-net}"
BASE="ats-mini-cn-net"
API="https://api.github.com"

ITER=""
FORCE=0
SKIP_BUILD=0

PYTHON="${PYTHON:-python3}"

usage() {
  cat <<'USAGE'
usage: tools/release.sh [-f|--force] [-s|--skip-build] [iteration]

  iteration   omitted -> tag ats-mini-cn-net (reset)
              1       -> tag ats-mini-cn-net-1
              2       -> tag ats-mini-cn-net-2, and so on

  -f, --force       replace an existing tag and release
  -s, --skip-build  reuse out/ instead of rebuilding

Needs GITHUB_TOKEN (repo scope). GITHUB_REPO overrides the default owner/name.
USAGE
  exit "${1:-0}"
}

while [ $# -gt 0 ]; do
  case "$1" in
    -f|--force)      FORCE=1; shift ;;
    -s|--skip-build) SKIP_BUILD=1; shift ;;
    -h|--help)       usage 0 ;;
    --)              shift; break ;;
    -*)              echo "unknown option: $1" >&2; usage 1 ;;
    *)               ITER="$1"; shift ;;
  esac
done

if [ -n "$ITER" ] && ! [[ "$ITER" =~ ^[1-9][0-9]*$ ]]; then
  echo "iteration must be a positive integer, got: $ITER" >&2
  exit 1
fi

TAG="$BASE"
[ -n "$ITER" ] && TAG="$BASE-$ITER"

: "${GITHUB_TOKEN:?GITHUB_TOKEN is not set}"

api() {
  local method="$1" url="$2"; shift 2
  curl -sS --connect-timeout 15 --max-time 60 --retry 2 --retry-delay 2 -X "$method" \
    -H "Authorization: token $GITHUB_TOKEN" \
    -H "Accept: application/vnd.github+json" \
    "$@" "$url"
}

json() { "$PYTHON" -c "import sys,json;d=json.load(sys.stdin);print($1)"; }

# GitHub API 的临时响应放工作区缓存目录，不用 /tmp：
# 本机 /tmp 只有 10 MB，且部分环境对写 /tmp 有安全策略限制。
TMPAPI="$ROOT/../build-tmp/release-api"
mkdir -p "$TMPAPI"

echo "==> repository $REPO"
api GET "$API/repos/$REPO" > "$TMPAPI/rel_repo.json"
REPO_ID="$(json "d.get('id','')" < "$TMPAPI/rel_repo.json")"
if [ -z "$REPO_ID" ]; then
  echo "cannot read repository, check GITHUB_TOKEN" >&2
  cat "$TMPAPI/rel_repo.json" >&2
  exit 1
fi

# ---------------------------------------------------------------- build -----
if [ "$SKIP_BUILD" -eq 0 ]; then
  echo "==> build (8M + 16M: both zips are assembled below)"
  "$ROOT/build.sh" all
fi

DIST="$ROOT/dist/$TAG"
rm -rf "$DIST"
mkdir -p "$DIST"

# arduino-cli writes the same names every time; rename to the published ones.
# The names never carry the iteration, only the variant and the flash offset.
# build.sh may suffix artifacts with the build number (-b<N>.bin, rule of
# 2026-11-27) or leave them plain; accept both via find_art().
find_art() {
  local size="$1" kind="$2" f
  # kind "app": plain ats-mini_<size>.bin  /  ats-mini_<size>-b<N>.bin
  # otherwise:  ats-mini_<size>.<kind>.bin /  ats-mini_<size>.<kind>-b<N>.bin
  if [ "$kind" = "app" ]; then
    for f in "$ROOT/out/$size/ats-mini_${size}.bin" \
             "$ROOT/out/$size/ats-mini_${size}-b"*.bin; do
      [ -f "$f" ] && { printf '%s\n' "$f"; return 0; }
    done
  else
    for f in "$ROOT/out/$size/ats-mini_${size}.${kind}.bin" \
             "$ROOT/out/$size/ats-mini_${size}.${kind}-b"*.bin; do
      [ -f "$f" ] && { printf '%s\n' "$f"; return 0; }
    done
  fi
  return 1
}

copy() {
  local src="$1" dst="$2"
  [ -f "$src" ] || { echo "missing build artifact: $src" >&2; exit 1; }
  cp "$src" "$DIST/$dst"
}

pack() {
  local size="$1" expected="$2"
  local boot="$DIST/${BASE}_${size}_bootloader_0x000000.bin"
  local ptbl="$DIST/${BASE}_${size}_partitions_0x008000.bin"
  local app0="$DIST/${BASE}_${size}_boot_app0_0x00e000.bin"
  local app="$DIST/${BASE}_${size}_app_0x010000.bin"
  local merged="$DIST/${BASE}_${size}_merged_0x000000.bin"
  copy "$(find_art "$size" bootloader)"   "${BASE}_${size}_bootloader_0x000000.bin"
  copy "$(find_art "$size" partitions)"   "${BASE}_${size}_partitions_0x008000.bin"
  copy "$(find_art "$size" boot_app0)"    "${BASE}_${size}_boot_app0_0x00e000.bin"
  copy "$(find_art "$size" app)"          "${BASE}_${size}_app_0x010000.bin"
  copy "$(find_art "$size" merged)"       "${BASE}_${size}_merged_0x000000.bin"

  if [ "$(stat -c %s "$merged")" -ne "$expected" ]; then
    echo "$size merged image is not $expected bytes, refusing to publish" >&2
    exit 1
  fi

  # One zip per flash size, with stable member names and its own checksums.
  ( cd "$DIST" && md5sum "$(basename "$boot")" "$(basename "$ptbl")" "$(basename "$app0")" \
      "$(basename "$app")" "$(basename "$merged")" > "${BASE}_${size}_MD5SUMS.txt" )
  "$PYTHON" - "$DIST" "$BASE" "$size" <<'PY'
import os, sys, zipfile
dist, base, size = sys.argv[1], sys.argv[2], sys.argv[3]
name = f"{base}_{size}.zip"
members = [f"{base}_{size}_bootloader_0x000000.bin",
           f"{base}_{size}_partitions_0x008000.bin",
           f"{base}_{size}_boot_app0_0x00e000.bin",
           f"{base}_{size}_app_0x010000.bin",
           f"{base}_{size}_merged_0x000000.bin",
           f"{base}_{size}_MD5SUMS.txt"]
with zipfile.ZipFile(os.path.join(dist, name), "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for m in members:
        z.write(os.path.join(dist, m), m)
PY
  rm -f "$boot" "$ptbl" "$app0" "$app" "$merged" "$DIST/${BASE}_${size}_MD5SUMS.txt"
}

echo "==> assemble artifacts"
pack 8M  8388608
pack 16M 16777216

# The whole fujia/ tree travels with the release as fujia.zip: the PC-side
# 全网搜索·电台与博客 tool (net-search/, incl. the channel-list converter) and
# the OpenWrt streaming package (esp32-iptv-openwrt/). Zip the checkout itself,
# so the attachment is always identical to the repository content. Keep Unix
# permissions -- install-openwrt.sh and the scripts must stay executable.
echo "==> pack fujia.zip"
"$PYTHON" - "$ROOT" "$DIST" <<'PY'
import os, sys, zipfile
root, dist = sys.argv[1], sys.argv[2]
src = os.path.join(root, "fujia")
if not os.path.isdir(src):
    raise SystemExit("fujia/ missing in repository")
skip_dirs = {"__pycache__", ".git"}
skip_suffix = (".bak-old-format", ".pyc")
out = os.path.join(dist, "fujia.zip")
n = 0
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for base, dirs, files in os.walk(src):
        dirs[:] = sorted(d for d in dirs if d not in skip_dirs)
        for name in sorted(files):
            if ".bak-" in name or name.endswith(skip_suffix):
                continue
            full = os.path.join(base, name)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            zi = zipfile.ZipInfo(rel, date_time=(2026, 12, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = (os.stat(full).st_mode & 0xFFFF) << 16
            with open(full, "rb") as fh:
                z.writestr(zi, fh.read())
            n += 1
print(f"    fujia.zip: {n} files")
PY

echo "==> checksums"
( cd "$DIST" && md5sum "${BASE}_8M.zip" "${BASE}_16M.zip" fujia.zip > MD5SUMS.txt && cat MD5SUMS.txt )

# ---------------------------------------------------------------- tag -------
echo "==> tag $TAG"
if git -C "$ROOT" rev-parse -q --verify "refs/tags/$TAG" > /dev/null; then
  if [ "$FORCE" -eq 0 ]; then
    echo "tag $TAG already exists (use --force to move it)" >&2
    exit 1
  fi
  git -C "$ROOT" tag -d "$TAG" > /dev/null
fi
git -C "$ROOT" tag -a "$TAG" -m "$BASE $TAG"
git -C "$ROOT" push --force "https://x-access-token:$GITHUB_TOKEN@github.com/$REPO.git" "refs/tags/$TAG"

# ------------------------------------------------------------ release ------
echo "==> release"
EXISTING="$(api GET "$API/repos/$REPO/releases/tags/$TAG" | json "d.get('id','')")"
if [ -n "$EXISTING" ]; then
  if [ "$FORCE" -eq 0 ]; then
    echo "release $TAG already exists (use --force to replace it)" >&2
    exit 1
  fi
  echo "    replacing release $EXISTING"
  api DELETE "$API/repos/$REPO/releases/$EXISTING" > /dev/null
fi

COMMIT="$(git -C "$ROOT" rev-parse --short HEAD)"
DATE="$(date -u '+%Y-%m-%d %H:%M UTC')"
MD5_8M="$(md5sum "$DIST/${BASE}_8M.zip" | cut -d' ' -f1)"
MD5_16M="$(md5sum "$DIST/${BASE}_16M.zip" | cut -d' ' -f1)"
MD5_FUJIA="$(md5sum "$DIST/fujia.zip" | cut -d' ' -f1)"

BODY="$(cat <<EOF
### $TAG

ATS-Mini（ESP32-S3 + SI4732）简体中文网络播放版固件。**这是本仓库第 1 次上传**：
源码、7 个内置依赖库、8M/16M 两套固件、网络电视推流包一并提交，版本重置为 \`$BASE\`。

官方 v2.45 只有收音机。本分支在保留完整 FM/AM/SW/SSB 收音机的前提下，**从零新增了
一整套网络播放**：网络电台、蜻蜓FM、播客 RSS、Samba / WebDAV / Subsonic、最近播放、
拼音搜台、I2S 网络音频输出；本次又新增**网络电视**（局域网直播，图声同源单连接）。
两者与主菜单一键切换，不联网时仍是一台完整收音机。

> **本分支的所有修改、编译、打包、文档撰写和 Release 发布，全部由 AI 自动完成**，
> 不指明具体是哪一款 AI，也不主张任何 AI 署名。相对上游的中文界面、网络播放全链路、
> 网络电视、编解码修复、内存优化、编译与发布脚本以及这份说明，都是 AI 逐条实现、
> 逐条编译、逐条打包、逐条发布的。设备持有者只负责提需求、真机烧录、实测和验收。

- 源码提交：\`$COMMIT\`
- 构建时间：$DATE
- 固件版本：\`$BASE\`（\`VER_NAME\`，屏幕 / About 页 / \`/log\` 显示；**源码与固件名不带任何 \`-1\`/\`-2\` 后缀**，迭代号只出现在 Git 标签里）
- 内置库：SI4732（加固 2.1.8 分支）、ESP32AudioI2S、TinySMB、LovyanGFX、AsyncTCP、ESPAsyncWebServer、ArduinoJson —— 已全部随源码上传，克隆后无需另装库即可编译
- 本次新增 ①：**网络电视不再「收流超时」** —— 推流端 avmux 升 **v14 起播心跳**：真实帧到达前每秒发一帧 834B 合法静音 MP3 续命（最长 12 秒，真实帧到达即停；FIFO 改 O_NONBLOCK 打开），实测首帧 4.6~5.3 秒的源也能正常起播；同版推流脚本支持**自动探测本地代理**（静态 ffmpeg 自带 DNS 失效时走代理解析域名，探不到自动回退直连）
- 本次新增 ②：**全网搜索 · 电台与播客工具**（\`fujia/net-search/\`） —— Windows 双击 \`全网搜索-电台与博客.exe\` 即用，绿色自包含、内置 Python，无需安装；输入关键词（一行一个）即可搜**全球网络电台（Radio Browser 库）+ 播客（Apple Podcasts 官方 API，带 RSS 直链）**，生成带图的 HTML 报告，可分类筛选、电台在线试听；可选填代理（如 \`http://127.0.0.1:7890\`）。另有 Python 源码版（\`crawler.py\` 批量爬 / \`server.py\`+网页实时搜），详细用法见包内 \`Windows版-使用说明.txt\` 与 \`README.md\`。搜到的电台/播客 RSS 地址即可填进板子 \`/netradio\` / \`/podcast\` 使用
- 本次新增 ③：**频道清单转换工具** —— 一份 m3u/txt 清单一次生成四份文件（服务端 cfg + 板子两段式/四段式列表 + 检查报告），key 硬规则内置（最长 8 位、空格剔除不占位、汉字转拼音首字母、重名自动 _2/_3 不超 8、名称只取 group-title= 之前），四版本规则完全一致；Windows 双击 \`独立exe版/频道清单转换-Python版.exe\` 即用，另有网页版 / Python 版 / 易语言版
- 下次改源码：标签才用 \`${BASE}-1\`、\`${BASE}-2\`…，固件与源码里的版本号仍是 \`$BASE\`，不会刷到旧固件

### 一键上手

1. 按下面表格确认机器是 8 MB 还是 16 MB flash（不确定就选 8M）。
2. 下载对应 zip 并解压；首次从官方固件切过来建议刷 \`merged\`（整片，会清空配置）。
3. 用 USB 串口线进下载模式，按下面命令刷机；日常升级只刷 \`app\` 即可保留设置与存台。
4. 开机后进「网络播放」→ 配 Wi-Fi（网页 \`/\` 或设置面板）→ 选网络电台 / 播客 / 网盘，
   或按下面「网络电视」一节在 OP 路由器上装推流包后看电视。
5. 出问题先看 \`http://<板子IP>/log\`：第一行 \`fw=\` 是真实编译时间，可确认刷的是不是本次固件。

### 网络电视（本次新增）

- 板端：菜单「网络播放 → 网络电视 → 选分组 → 选频道」，画面与声音走同一条 \`/av\` 连接（AA55 帧流），音画同源。
- 网页 \`/nettv\` 频道表每行四段：\`分组|频道名|视频URL|音频URL\`，例如
  \`央视|央视一套|http://192.168.1.2:6666/cctv1/av|\`；声音已随 \`/av\` 同一条流过来，
  第四段音频 URL 留空（末尾的 \`|\` 保留）。旧的两段式 \`[分组]\` + \`频道名,URL\` 仍能读取，
  但页面回显一律写成四段；出厂默认地址也已对齐 6666。
- 播放窗左侧栏六项：音量 / 熄屏 / 亮度 / 返回 / 主页 / 换台。旋转编码器移动光标，短按进入编辑态
  （数值或频道代号变绿），再转调数值或切频道，再短按退出；长代号如 \`cctv11\` 自动压缩显示。
- 路由器：用 Release 附件 \`fujia.zip\`，解压后取其 \`fujia/esp32-iptv-openwrt/\` 目录，
  按包内 README 在 OP 路由上一键安装；静态 ffmpeg 从包内说明的链接下载（约 80 MB，
  因体积不随包附带）。详细部署与排障见 README。

### 频道清单转换工具（随推流包附带，加台必备）

\`fujia.zip\` 里的 \`fujia/esp32-iptv-openwrt/频道清单转换工具/\` 目录，四个版本任选其一：

- **独立 exe 版（Windows 推荐）**：\`频道清单转换-Python版.exe\`，双击即用，原生窗口，
  内嵌官方 Python，不联网、不开浏览器，有粘贴 / 复制按钮；
- **网页版**：双击 \`网页版/index.html\` 本地打开，纯静态离线，四份结果一键复制 / 下载；
- **Python 版**：\`Python版/builder.py 输入.txt 输出目录\`（另有 tkinter 图形版）；
- **易语言版**：完整源码文本，照包内《导入说明.txt》两步导入易语言 IDE 编译。

它把网上找来的 m3u / txt 频道清单**一次转成四份文件**（服务端 \`iptv-channels.cfg\`、
板端两段式 / 四段式 \`/nettv\` 列表、检查报告），key 硬规则内置，两边永远一致：
key 只用字母/数字/下划线/加减号且**最长 8 位**、空格剔除不占位（\`CCTV 5 体育 频道\` → \`CCTV5typ\`）、
汉字自动转**拼音首字母小写**（\`山东卫视\` → \`sdws\`，内置 GB2312 全表与固件搜台同源）、
重名自动 \`_2\`/\`_3\` 且总长不超 8、名称只保留 \`group-title=\` 之前（网页属性残渣自动去掉）。
注意：工具只生成配置、**不会自动改设备**——服务端 cfg 上传路由器重启服务、收音机列表粘贴板子保存，两边都要做。

### OP 推流包部署（OpenWrt 软路由，详细步骤）

Release 附件 \`fujia.zip\` 里的 \`fujia/esp32-iptv-openwrt/\` 是完整交付包（与仓库同源、由发布脚本当场打包）；包内文档一字不改，
静态 ffmpeg 下载链接写在包内 README 开头：<https://dl.shiping.date/ffmpeg/>（约 80 MB，需自行下载）。

1. 解压 zip，把目录上传到软路由，执行其中安装脚本；服务由 procd 托管：开机自启、崩溃重启、按需推流。
2. 确认服务目录 \`/opt/esp32-iptv/\`、端口 \`6666\`；旧版 8080 服务先停掉，避免端口冲突。
3. 编辑 \`/opt/esp32-iptv/iptv-channels.cfg\`，每行 \`key|频道名|源URL\`，key 只用字母/数字/下划线/短横线：
   \`\`\`
   cctv1|央视一套|https://example.com/channel001/1080p.m3u8
   sd|山东卫视|https://example.com/sd.m3u8
   \`\`\`
   源支持 m3u8 / ts / rtsp 等 ffmpeg 能拉的格式，由路由器侧统一转码，板端不解析这些协议。
4. \`/etc/init.d/esp32-iptv restart\` 重启服务。有人看才起 ffmpeg + avmux，断开即停。
5. 板端浏览器打开 \`http://<板子IP>/nettv\`，按四段格式填频道（key 要与频道表一致），保存即时生效。
6. 验证：\`curl -v http://192.168.1.2:6666/cctv1/av | head -c 64\` 应看到 AA55 帧头；
   若 0 字节，先用 \`curl -I <源URL>\` 确认源本身可用（某些源如 cctv5 会返回 0 字节，与固件无关）。
7. 画面按源比例自适应，上限 280×170；调 \`WIDTH/HEIGHT/FPS\` 只改运行副本
   \`/opt/esp32-iptv/iptv-http.sh\`，不要改仓库包内文件（规则 21b）。

### 各来源怎么配（全部在网页 \`http://<板子IP>/\` 完成，保存即时生效）

- **Wi-Fi**：首页「网络设置」填 SSID / 密码；未连上时板子会开临时热点。
- **网络电台**：\`/netradio\` 文本域，每行 \`名称,URL\`，单独一行 \`[分组名]\` 分组。
- **蜻蜓FM**：\`/qtfm\` 文本域，格式同上，URL 形如 \`http://lhttp.qingting.fm/live/<content_id>/64k.mp3\`。
- **播客 RSS**：\`/podcast\` 文本域，每行 \`组名,feed地址\`。
- **网络共享**：\`/netconn\` 按 Samba / WebDAV / Subsonic 分组填；点两下进入（先选连接再进目录）。
- **配置备份**：网页「配置备份」导出全部配置到 txt；三份预置配置 txt 也可直接导入，整体替换对应段。
- **日志排障**：\`/log\` 第一行 \`fw=\` 是固件真实编译时间，\`tv\` 标签是电视收流日志。

### 两个压缩包，按 flash 容量二选一，每个包内 5 个 bin

| 压缩包 | 适用机器 | 包内文件（文件名带写入地址） |
|---|---|---|
| \`${BASE}_8M.zip\` | 8 MB flash | \`${BASE}_8M_bootloader_0x000000.bin\` → \`0x0\`<br>\`${BASE}_8M_partitions_0x008000.bin\` → \`0x8000\`<br>\`${BASE}_8M_boot_app0_0x00e000.bin\` → \`0xe000\`<br>\`${BASE}_8M_app_0x010000.bin\` → \`0x10000\`<br>\`${BASE}_8M_merged_0x000000.bin\` → \`0x0\`（整片） |
| \`${BASE}_16M.zip\` | 16 MB flash | 同名规则，把 \`8M\` 换成 \`16M\`，整片镜像为 16 MB |

- \`app\`：仅应用程序。分区表不变时**保留**设置、存台和 LittleFS 内容（网络播放配置、补丁、已有开机图）。日常升级刷这个。
- \`bootloader\` + \`partitions\` + \`boot_app0\` + \`app\`：四个文件按地址分别刷写。**分区表为应用槽 3.625 MB（16M 为 7.625 MB）、LittleFS 512 KB**；与官方原版不同，首次从官方固件切过来时 LittleFS 会重新格式化。
- \`merged\`：整片镜像（8 MB / 16 MB），含本固件分区表，**会清空**设置、存台和 LittleFS 内容。救砖、换片或首次切换用，地址 \`0x0\`。

### 烧写

\`\`\`bash
# 8 MB 机器，只升级应用，保留所有数据
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 921600 write_flash 0x10000 ${BASE}_8M_app_0x010000.bin

# 8 MB 机器，四个文件分别写入（bootloader + 分区表 + boot_app0 + 应用）
# （下面是一条完整命令，可直接复制执行；想分行就在行尾加续行符后回车）
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 921600 write_flash 0x0 ${BASE}_8M_bootloader_0x000000.bin 0x8000 ${BASE}_8M_partitions_0x008000.bin 0xe000 ${BASE}_8M_boot_app0_0x00e000.bin 0x10000 ${BASE}_8M_app_0x010000.bin

# 8 MB 整片重刷
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 921600 write_flash 0x0 ${BASE}_8M_merged_0x000000.bin

# 16 MB 机器同理，把文件名里的 8M 换成 16M
\`\`\`

也有网页刷写（Chrome/Edge 打开 \`http://<板子IP>/\` 的 OTA 页上传 \`app\`）和 OTA 升级，
不用串口、保留全部设置；详细四种刷机方法见仓库 README「刷机」一节。

### 操作方法速查

- **收音机**：主菜单「收音机」，FM / AM / SW / SSB 调谐、存台、搜索、DSP 设置齐全；不联网也能用。
- **网络播放**：主菜单「网络播放」→ 来源列表（网络电台 / 蜻蜓FM / 播客 / Samba / WebDAV / Subsonic / 最近播放 / 网络电视）。
- **播放器**：播放页短按暂停 / 继续，旋转切上一首 / 下一首，长按打开设置面板（音量 / 亮度 / 休眠 / 主题等）。
- **搜台**：搜索页输入首字完整拼音即可过滤电台 / 播客。
- **网页管理**：浏览器打开 \`http://<板子IP>/\`，可改 Wi-Fi、I2S 引脚、音量、主题、上传配置、看日志与 OTA 升级。
- **配置导入导出**：三份预置配置 txt（含正规播客源 / 去掉失效源 / 官方播客源）可直接从网页导入。

### 源码编译（可选，克隆即可编译）

\`\`\`bash
cd ats-mini-cn-net
export TMPDIR=~/build-tmp   # /tmp 可能是小型 tmpfs，必须换到有空间的目录
./build.sh all       # 8M + 16M 两版都编（发布时用这条）
./build.sh           # 只编 16M（默认）
./build.sh 16M clean # 清缓存全量重编
\`\`\`

需要 Arduino CLI 与 ESP32 Arduino Core 3.3.12；7 个依赖库（SI4732、ESP32AudioI2S、
TinySMB、LovyanGFX、AsyncTCP、ESPAsyncWebServer、ArduinoJson）已随源码上传，克隆后无需另装。
固件内 \`fw=\` 固定显示 \`$BASE\`，源码注释里的 \`build-tag bN\` 只是构建缓存钥匙，不出现在固件里。

### 常见问题

- 黑屏：软路由没推流、\`/nettv\` URL 填错或端口不对；看 \`/log\` 的 \`tv\` 标签。
- 有画面没声音：\`/nettv\` 里音频 URL 应留空（声音随视频同一条流过来）。
- \`https://\` 连不上：确认域名可解析、443 可达，Nginx 反代要关 \`proxy_buffering\`。
- 画面卡：软解有上限，把推流脚本 \`FPS\` 降到 20/16（上限 280×170 不变）。
- 换台黑几秒：旧连接断开 + 新连接建立，属正常；音画不同步请确认 URL 以 \`/av\` 结尾。
- 更多排障、编译方法、目录结构见仓库 README 与 \`docs/网络电视-实施规划.md\`。

### 附件清单

Release 附件共 4 个：\`${BASE}_8M.zip\`、\`${BASE}_16M.zip\`（两套固件，各含 5 个带烧录地址的 bin）、
\`fujia.zip\`（附加工具包：全网电台/播客搜索 + 频道清单转换工具 + OpenWrt 网络电视推流包）、
\`MD5SUMS.txt\`（全部附件及包内固件的校验和）。

### 校验

\`\`\`
${BASE}_8M.zip   $MD5_8M
${BASE}_16M.zip  $MD5_16M
fujia.zip        $MD5_FUJIA
\`\`\`

压缩包内另有 \`${BASE}_<容量>_MD5SUMS.txt\`，附件 \`MD5SUMS.txt\` 是全部文件的清单。
EOF
)"

PAYLOAD="$(
  TAG="$TAG" BODY="$BODY" "$PYTHON" -c '
import json,os
print(json.dumps({"tag_name":os.environ["TAG"],"name":os.environ["TAG"],
                  "body":os.environ["BODY"],"draft":False,"prerelease":False}))
'
)"

RESP="$(api POST "$API/repos/$REPO/releases" -H "Content-Type: application/json" -d "$PAYLOAD")"
RELEASE_ID="$(printf '%s' "$RESP" | json "d.get('id','')")"
UPLOAD="$(printf '%s' "$RESP" | json "d.get('upload_url','').split('{')[0]")"
if [ -z "$RELEASE_ID" ] || [ -z "$UPLOAD" ]; then
  echo "release creation failed:" >&2
  printf '%s\n' "$RESP" >&2
  exit 1
fi

for f in "$DIST"/*.zip "$DIST"/MD5SUMS.txt; do
  name="$(basename "$f")"
  echo "    upload $name"
  code="$(curl -sS --connect-timeout 15 --max-time 180 --retry 2 --retry-delay 2 -o "$TMPAPI/rel_upload.json" -w '%{http_code}' -X POST \
    -H "Authorization: token $GITHUB_TOKEN" \
    -H "Content-Type: application/octet-stream" \
    --data-binary "@$f" "$UPLOAD?name=$name")"
  if [ "$code" != "201" ]; then
    echo "upload of $name failed (HTTP $code):" >&2
    cat "$TMPAPI/rel_upload.json" >&2
    exit 1
  fi
done

# Keep exactly one tag in the repository: the one this release is attached to.
# A release download URL stops working (404) as soon as its tag is deleted --
# deleting a tag that a release points at also demotes the release to the
# "untagged-..." URL -- so the previous tag can only go once the new one has
# taken over.
echo "==> drop superseded tags"
PUSH_URL="https://x-access-token:$GITHUB_TOKEN@github.com/$REPO.git"
OTHERS="$(
  git ls-remote --tags "$PUSH_URL" 2>/dev/null \
    | awk '{print $2}' | sed 's|refs/tags/||; s|\^{}$||' | sort -u \
    | grep -vx -- "$TAG" || true
)"
for t in $OTHERS; do
  git push "$PUSH_URL" ":refs/tags/$t" > /dev/null 2>&1 && echo "    deleted $t" || echo "    could not delete $t" >&2
done
git tag -l | grep -vx -- "$TAG" | xargs -r git tag -d > /dev/null || true

echo
echo "==> https://github.com/$REPO/releases/tag/$TAG"
