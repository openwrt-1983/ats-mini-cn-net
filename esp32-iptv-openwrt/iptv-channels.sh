#!/bin/sh
# ============================================================================
# ESP32-IPTV 网络电视 —— 单端口 URL 键名服务（OpenWrt / busybox ash 版）
# ============================================================================
# 不再「一个频道一对端口」。全部频道共用一个端口（默认 6666），用 URL 路径
# 里的短键名区分频道：
#
#   http://<软路由IP>:6666/cctv1/video
#   http://<软路由IP>:6666/cctv1/audio
#
# 频道表： key|频道名|源URL
# 只有客户端真连上来时才启动 ffmpeg；断开即停。N 个频道只占 1 个端口。
# ============================================================================

DIR="$(cd "$(dirname "$0")" && pwd)"
CFG="${IPTV_CFG:-$DIR/iptv-channels.cfg}"
PORT="${PORT:-6666}"
HTTP="$DIR/iptv-http.sh"

# ---------------------------------------------------------------------------
# 【用户设置区】断网缓存 —— 只改这里就能调，不用碰 iptv-http.sh 核心脚本
#   CACHE_SEC       断网后能续播多少秒；0=关闭，默认 60，最大 120
#   CACHE_MB        环形缓存大小（MB）；默认 24。实测 1 分钟约 7.3MB、2 分钟约 14.7MB
#   CACHE_FILE      留空=用内存（快）；填路径=落盘到 U 盘，如 /mnt/sda1/avcache.bin
#   SRC_TIMEOUT_MS  上游静默多久判定「断流」并开始回放，默认 1500 毫秒
# 改完必须执行：/etc/init.d/esp32-iptv restart
# 这些变量经 socat EXEC 继承给 iptv-http.sh，再由它 export 给 avmux。
# 想改 FPS/QUALITY/WIDTH/HEIGHT/ABR 请改 iptv-http.sh 顶部（见 README §12）。
# ---------------------------------------------------------------------------
CACHE_SEC="${CACHE_SEC:-60}"
CACHE_MB="${CACHE_MB:-24}"
CACHE_FILE="${CACHE_FILE:-}"
SRC_TIMEOUT_MS="${SRC_TIMEOUT_MS:-1500}"
export CACHE_SEC CACHE_MB CACHE_FILE SRC_TIMEOUT_MS

log() { echo "[$(date +%H:%M:%S)] $*" >&2; }

[ -x "$HTTP" ] || { log "缺少 $HTTP"; exit 1; }
[ -f "$CFG" ] || { log "找不到频道表: $CFG"; exit 1; }

detect_backend() {
  if command -v socat >/dev/null 2>&1; then
    echo socat
    return 0
  fi
  if nc -h 2>&1 | grep -q -- '-e'; then
    echo nc
    return 0
  fi
  return 1
}
BACKEND="$(detect_backend)" || {
  log "缺少 socat，且 nc 不支持 -e。请先执行: opkg update && opkg install socat"
  exit 1
}
log "URL 键名模式，单端口 :$PORT，后端: $BACKEND"

LPID=""
cleanup() {
  log "停止网络电视监听器"
  [ -n "$LPID" ] && kill "$LPID" 2>/dev/null
  wait "$LPID" 2>/dev/null
  exit 0
}
trap cleanup INT TERM

while true; do
  if [ "$BACKEND" = "socat" ]; then
    socat TCP-LISTEN:"$PORT",reuseaddr,fork EXEC:"$HTTP" &
  else
    nc -l -p "$PORT" -e "$HTTP" &
  fi
  LPID=$!
  wait "$LPID"
  log "端口 :$PORT 监听退出，1s 后重来"
  sleep 1
done
