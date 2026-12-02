#!/bin/sh
# ============================================================================
# ESP32-IPTV 网络电视 —— 单端口 URL 键名分发（按需推流核心）
# ============================================================================
# 由 socat / nc -e 在客户端连上 6666 时执行。stdin/stdout 就是客户端 socket。
#
# 读第一行 HTTP 请求，例如：
#   GET /cctv1/video HTTP/1.1     -> 频道键 cctv1，视频
#   GET /cctv1/audio HTTP/1.1     -> 频道键 cctv1，音频
#   GET /cctv1/debug HTTP/1.1     -> 诊断（纯文本）
#
# 频道表格式： key|频道名|源URL
#   cctv1|央视一套|https://xxx/channel001.m3u8
# key 允许字母/数字/下划线/短横线/加号（cctv5+ 这类台名需要 +），
# 直接写进板子 /nettv 的 URL 路径；其余字符一律拒绝（防路径穿越）。
#
# 兼容旧表：频道名|源URL|数字端口。此时 URL 路径用数字端口当 key：
#   GET /6666/video -> 旧表第 1 行的源。
#
# 关键坑（2026-11-30 实测）：
#   iStoreOS 的系统 ffmpeg 没原生 h264（只有 v4l2m2m，x86 用不了）；
#   静态 ffmpeg 有 h264，但它的 DNS resolver 失效（Failed to resolve hostname）。
#   解法：视频统一用静态 ffmpeg，先把域名解析成 IP 再喂给它，同时带 Host 头，
#         CDN 靠 Host 路由，实测能拉流+解码出帧。
# ============================================================================

DIR="$(cd "$(dirname "$0")" && pwd)"
CFG="${IPTV_CFG:-$DIR/iptv-channels.cfg}"

FPS="${FPS:-25}"
QUALITY="${QUALITY:-12}"
WIDTH="${WIDTH:-220}"
HEIGHT="${HEIGHT:-166}"
ABR="${ABR:-128}"

# ---------------------------------------------------------------------------
# R191bd: 断网缓存（avmux 环形缓存 + 上游断流后回放最近一段）
# 实测 220x166 q12 / 25fps / 128kbps ≈ 125 KB/s：
#   1 分钟约 7.3 MB，2 分钟约 14.7 MB，默认 24 MB 环形缓存留足余量。
# 上游源断网但板子 Wi-Fi 还在时，avmux 会按原节奏循环回放缓存，
# 画面/声音能续 1~2 分钟；源恢复后自动退出回放、接着实时流播。
# ---------------------------------------------------------------------------
CACHE_SEC="${CACHE_SEC:-60}"            # 0=关闭，默认 60 秒，上限 120 秒
CACHE_MB="${CACHE_MB:-24}"              # 环形缓存大小（MB）
CACHE_FILE="${CACHE_FILE:-}"            # 留空=用内存环；填路径可放 U 盘，如 /mnt/sda1/avcache.bin
SRC_TIMEOUT_MS="${SRC_TIMEOUT_MS:-1500}" # 上游静默多久判定为断流（毫秒）
export AVMUX_CACHE_SEC="$CACHE_SEC"
export AVMUX_CACHE_MB="$CACHE_MB"
export AVMUX_CACHE_FILE="$CACHE_FILE"
export AVMUX_SRC_TIMEOUT_MS="$SRC_TIMEOUT_MS"

SYS_FFMPEG="$(command -v ffmpeg)"
FFMPEG_AUDIO="$SYS_FFMPEG"
DECODER="$SYS_FFMPEG"
[ -x "$DIR/ffmpeg-static" ] && DECODER="$DIR/ffmpeg-static"

# ---------------------------------------------------------------------------
# R192c: 静态 ffmpeg 的 DNS resolver 失效，拉流时 m3u8 内嵌的分片域名会报
#   "Failed to resolve hostname media.fastcdnnet.com: System error" → 无码流。
#   解法：本机代理软件（ShellCrash/Clash 等）若监听 HTTP 代理端口，让 ffmpeg
#   用原域名走 -http_proxy，DNS/连接交给代理，静态 ffmpeg 不再自己解析域名。
#   自动探测端口，探测不到则不加参数（回退原有 IP+Host 直连），不影响 IPv6/DNS/hosts。
#   PROXY_URL=off 可关闭；PROXY_URL=http://host:port 可手动指定。
# ---------------------------------------------------------------------------
PROXY_OPT=""
if [ "${PROXY_URL:-auto}" = "off" ]; then
  PROXY_OPT=""
elif [ -n "${PROXY_URL:-}" ] && [ "${PROXY_URL}" != "auto" ]; then
  PROXY_OPT="-http_proxy ${PROXY_URL}"
elif [ "$DECODER" = "$DIR/ffmpeg-static" ]; then
  for _port in 7890 7892 7893 9999 1080; do
    if socat -u /dev/null "TCP:127.0.0.1:$_port" >/dev/null 2>&1; then
      PROXY_OPT="-http_proxy http://127.0.0.1:$_port"
      echo "[$(date +%H:%M:%S)] 检测到本地代理端口 $_port，静态 ffmpeg 走代理拉流" >&2
      break
    fi
  done
fi

log() { echo "[$(date +%H:%M:%S)] $*" >&2; }

# 把 URL 里的域名解析成 IP，返回 "IP|原域名"，供静态 ffmpeg 用 IP 直连 + Host 头。
resolve_url_host() {
  _url="$1"
  _host="$(printf '%s' "$_url" | awk -F/ '{print $3}')"
  # IPv6 字面量 [::1]:port —— 不能按冒号切，原样返回，不需要 DNS 解析
  case "$_host" in
    '['*)
      printf '%s|%s' "$_host" "$_host"; return
      ;;
  esac
  # IPv4:port 或纯 IPv4 —— 原样返回
  _bare="${_host%%:*}"
  case "$_bare" in
    ''|[0-9]*)
      printf '%s|%s' "$_host" "$_host"; return
      ;;
  esac
  _ip="$(nslookup "$_bare" 2>/dev/null | grep -oE '([0-9]{1,3}\.){3}[0-9]{1,3}' | grep -v '^127\.' | head -1)"
  [ -z "$_ip" ] && _ip="$(ping -c 1 -W 1 "$_bare" 2>/dev/null | sed -n 's/.*(\([0-9.]*\)).*/\1/p' | head -1)"
  [ -z "$_ip" ] && _ip="$_host"
  printf '%s|%s' "$_ip" "$_bare"
}

# 只读请求行；其余 HTTP 头留在 stdin，不影响 ffmpeg 向 stdout 写流。
REQ=""
read -r REQ || {
  printf 'HTTP/1.0 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n'
  exit 0
}

# 取路径。兼容绝对 URI：GET http://ip:6666/cctv1/video HTTP/1.1
PATH_PART="$(printf '%s' "$REQ" | awk '{print $2}')"
case "$PATH_PART" in
  http://*|https://*)
    _rest="${PATH_PART#*://}"
    PATH_PART="/${_rest#*/}"
    ;;
esac

REL="${PATH_PART#/}"
KEY="${REL%%/*}"
KIND="${REL#*/}"
KIND="${KIND%%/*}"
KEY="${KEY%%\?*}"
KIND="${KIND%%\?*}"

case "$KEY" in
  ''|*[!A-Za-z0-9_+-]*)
    log "非法频道 key: [$KEY] 请求=[$REQ]"
    printf 'HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n'
    exit 0
    ;;
esac
case "$KIND" in
  video|audio|av|debug) ;;
  *)
    log "非法流类型: [$KIND] 请求=[$REQ]"
    printf 'HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n'
    exit 0
    ;;
esac

# 新表：key|频道名|源URL
SRC="$(awk -F'|' -v k="$KEY" '
  /^[ \t]*#/ { next }
  NF >= 3 {
    key=$1; gsub(/^[ \t]+|[ \t]+$/, "", key);
    if (key == k) {
      src=$3; gsub(/^[ \t]+|[ \t]+$/, "", src);
      print src; exit
    }
  }
' "$CFG" 2>/dev/null)"

# 兼容旧表：频道名|源URL|数字端口 -> /数字端口/video
if [ -z "$SRC" ]; then
  SRC="$(awk -F'|' -v k="$KEY" '
    /^[ \t]*#/ { next }
    NF >= 3 {
      p=$3; gsub(/^[ \t]+|[ \t]+$/, "", p);
      if (p == k) {
        src=$2; gsub(/^[ \t]+|[ \t]+$/, "", src);
        print src; exit
      }
    }
  ' "$CFG" 2>/dev/null)"
fi

if [ -z "$SRC" ]; then
  log "未找到频道 key=[$KEY]（$CFG）"
  printf 'HTTP/1.0 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 0\r\nConnection: close\r\n\r\n'
  exit 0
fi

# 诊断端点
if [ "$KIND" = "debug" ]; then
  printf 'HTTP/1.0 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n'
  echo "时间: $(date)"
  echo "配置: $CFG"
  echo "源 URL: $SRC"
  echo "SYS_FFMPEG(音频): $SYS_FFMPEG"
  echo "DECODER(视频): $DECODER"
  echo
  echo "=== 系统 ffmpeg 关键编解码器 ==="
  if [ -x "$SYS_FFMPEG" ]; then
    "$SYS_FFMPEG" -hide_banner -decoders 2>/dev/null | awk '$2=="h264" || $2=="hevc" || $2=="aac" {print "  D " $0}'
    "$SYS_FFMPEG" -hide_banner -encoders 2>/dev/null | awk '$2=="mjpeg" || $2=="libmp3lame" {print "  E " $0}'
  else
    echo "  (系统 ffmpeg 不存在)"
  fi
  echo
  echo "=== 静态 ffmpeg 文件 ==="
  ls -l "$DIR/ffmpeg-static" 2>/dev/null || echo "  (不存在: $DIR/ffmpeg-static)"
  if [ -x "$DIR/ffmpeg-static" ]; then
    "$DIR/ffmpeg-static" -hide_banner -decoders 2>/dev/null | awk '$2=="h264" || $2=="hevc" || $2=="aac" {print "  D " $0}'
    "$DIR/ffmpeg-static" -hide_banner -encoders 2>/dev/null | awk '$2=="mjpeg" || $2=="libmp3lame" {print "  E " $0}'
  fi
  echo
  RESOLVED="$(resolve_url_host "$SRC")"
  IP="${RESOLVED%%|*}"; HOST="${RESOLVED##*|}"
  if [ "$HOST" = "$IP" ]; then
    SRC_IP="$SRC"
  else
    SRC_IP="$(printf '%s' "$SRC" | sed "s|$HOST|$IP|")"
  fi
  echo "=== IP 直连信息 ==="
  echo "域名: $HOST  IP: $IP"
  echo "直连 URL: $SRC_IP"
  echo
  echo "=== 实际跑 3 秒视频转码（下面就是报错）==="
  "$DECODER" -nostdin $PROXY_OPT -hide_banner -loglevel info -re -t 3 \
    -headers "Host: $HOST" -i "$SRC_IP" \
    -vf "scale=${WIDTH}:${HEIGHT}:force_original_aspect_ratio=decrease,pad=${WIDTH}:${HEIGHT}:(ow-iw)/2:(oh-ih)/2,setsar=1,fps=${FPS},format=yuvj420p" \
    -c:v mjpeg -q:v "$QUALITY" -f mpjpeg -boundary_tag ffmpeg - >/dev/null 2>&1
  echo "转码 exit=$?"
  echo "=== 诊断结束 ==="
  exit 0
fi

log "频道 [$KEY] $KIND 接入，启动 ffmpeg"

# R191p: /av 单连接复用端点 —— 一个 ffmpeg 进程一次拉流，同时输出
# MJPEG 视频 + MP3 音频到两个 FIFO，avmux 合并成带时间戳的复用帧流写到 stdout。
# 板端只需一条 TCP 连接，音视频源头时刻天然对齐。
if [ "$KIND" = "av" ]; then
  printf 'HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n'
  RESOLVED="$(resolve_url_host "$SRC")"
  IP="${RESOLVED%%|*}"; HOST="${RESOLVED##*|}"
  if [ "$HOST" = "$IP" ]; then
    SRC_IP="$SRC"
  else
    SRC_IP="$(printf '%s' "$SRC" | sed "s|$HOST|$IP|")"
  fi
  TAG="${KEY}_$$"
  VFIFO="/tmp/av_v_$TAG"; AFIFO="/tmp/av_a_$TAG"
  rm -f "$VFIFO" "$AFIFO"; mkfifo "$VFIFO" "$AFIFO"
  # R191bk: 退出时确保杀掉 ffmpeg + avmux 并删除 FIFO。
  # 旧版只在 avmux 自行退出后清 ffmpeg；上游 404 时 avmux 会一直卡在 poll
  #（0 数据 + 缓存空），发现不了客户端断开，整条链路变僵尸进程。
  cleanup() {
    [ -n "$FFPID" ] && kill "$FFPID" 2>/dev/null
    [ -n "$AVPID" ] && kill "$AVPID" 2>/dev/null
    rm -f "$VFIFO" "$AFIFO"
  }
  trap cleanup EXIT INT TERM
  log "av $KEY: $HOST -> $IP (单进程双输出)"
  # 一个 ffmpeg：视频 -> mjpeg FIFO，音频 -> mp3 FIFO。
  # 静态 ffmpeg 同时具备 h264 解码 + mjpeg/mp3 编码（已实测）。
  # R191bc: /av 分支补上游断线自动重连（原来只有 /audio、/video 有）。
  # -rw_timeout 5s 让单卡住的 HTTP 读超时后能触发 reconnect，不再整个 ffmpeg 停死。
  "$DECODER" -nostdin $PROXY_OPT -y -hide_banner -loglevel warning -re \
    -reconnect 1 -reconnect_streamed 1 -reconnect_delay_max 5 -rw_timeout 5000000 \
    -analyzeduration 3000000 -probesize 8000000 \
    -headers "Host: $HOST" -i "$SRC_IP" \
    -map 0:v:0 -vf "scale=${WIDTH}:${HEIGHT}:force_original_aspect_ratio=decrease,pad=${WIDTH}:${HEIGHT}:(ow-iw)/2:(oh-ih)/2,setsar=1,fps=${FPS},format=yuvj420p" \
    -c:v mjpeg -q:v "$QUALITY" -f mjpeg "$VFIFO" \
    -map 0:a:0 -c:a libmp3lame -b:a "${ABR}k" -ac 2 -ar 44100 -f mp3 "$AFIFO" &
  FFPID=$!
  AVPID=""
  # R191bk: avmux 后台运行 + wait，脚本收到 TERM 时 cleanup 能一并杀掉它。
  # 正常路径仍由 avmux 自己检测 socket 断开 / 空闲超时后退出（v13.4）。
  "$DIR/avmux" "$VFIFO" "$AFIFO" &
  AVPID=$!
  wait "$AVPID" 2>/dev/null
  exit 0
fi

if [ "$KIND" = "video" ]; then
  printf 'HTTP/1.0 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=ffmpeg\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n'
  RESOLVED="$(resolve_url_host "$SRC")"
  IP="${RESOLVED%%|*}"; HOST="${RESOLVED##*|}"
  if [ "$HOST" = "$IP" ]; then
    SRC_IP="$SRC"
  else
    SRC_IP="$(printf '%s' "$SRC" | sed "s|$HOST|$IP|")"
  fi
  log "视频 $KEY: $HOST -> $IP (stream_loop 无缝循环)"
  # -stream_loop -1: 静态快照 m3u8 播完列表后内部无缝循环，不重新解析域名/列表，
  #                   避免分片间隙导致的收流超时和画面闪屏。
  exec "$DECODER" -nostdin $PROXY_OPT -hide_banner -loglevel warning -re -stream_loop -1 \
    -headers "Host: $HOST" -i "$SRC_IP" \
    -vf "scale=${WIDTH}:${HEIGHT}:force_original_aspect_ratio=decrease,pad=${WIDTH}:${HEIGHT}:(ow-iw)/2:(oh-ih)/2,setsar=1,fps=${FPS},format=yuvj420p" \
    -c:v mjpeg -q:v "$QUALITY" -f mpjpeg -boundary_tag ffmpeg -
else
  printf 'HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n'
  exec "$FFMPEG_AUDIO" -nostdin -hide_banner -loglevel warning -re -reconnect 1 -reconnect_streamed 1 -reconnect_delay_max 5 -i "$SRC" \
    -vn -c:a libmp3lame -b:a "${ABR}k" -ac 2 -ar 44100 -f mp3 -
fi
