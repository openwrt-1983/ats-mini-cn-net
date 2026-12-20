#!/bin/sh
# ============================================================================
# ATS-Mini 网络电视 —— 单频道推流（OpenWrt / busybox ash 版）
# ============================================================================
# 在 OpenWrt 软路由上把一个 IPTV 源转成两路 HTTP 流给板子：
#   http://<软路由IP>:PORT/video   MJPEG（220x166 @ 25fps）
#   http://<软路由IP>:PORT+1/audio MP3（audio/mpeg）
# 视频/音频各一个 ffmpeg 进程、各占一个端口，断了 1 秒自动重来。
#
# 本脚本只用 POSIX sh 语法，busybox ash 直接跑（无 bash 数组/mapfile）。
# 用法: iptv-channel.sh <源URL> <基础端口>  例: iptv-channel.sh 'http://x/live.m3u8' 8080
# ============================================================================

SRC="$1"
PORT="${2:-8080}"
FPS=25
QUALITY=12
WIDTH=220
HEIGHT=166
ABR=128

[ -n "$SRC" ] || { echo "用法: $0 <源URL> <基础端口>" >&2; exit 1; }
command -v ffmpeg >/dev/null 2>&1 || { echo "缺少 ffmpeg，先 opkg install ffmpeg" >&2; exit 1; }
APORT=$((PORT + 1))
FILTER="[0:v]scale=${WIDTH}:${HEIGHT}:force_original_aspect_ratio=decrease,pad=${WIDTH}:${HEIGHT}:(ow-iw)/2:(oh-ih)/2,setsar=1,fps=${FPS},format=yuvj420p[v]"
IN_OPTS="-hide_banner -loglevel warning -re -reconnect 1 -reconnect_streamed 1 -reconnect_delay_max 5 -c:v h264 -i $SRC"

echo "[$(date +%H:%M:%S)] 频道启动 源=$SRC 视频:${PORT} 音频:${APORT}"

run_audio() {
  while true; do
    # content_type 必须是 audio/mpeg，否则板端当文本处理、无声。
    ffmpeg $IN_OPTS -vn -c:a libmp3lame -b:a "${ABR}k" -ac 2 -ar 44100 \
      -f mp3 -content_type audio/mpeg -listen 1 "http://0.0.0.0:${APORT}/audio"
    echo "[$(date +%H:%M:%S)] 音频中断，1s 后重启" >&2
    sleep 1
  done
}

run_video() {
  while true; do
    ffmpeg $IN_OPTS -filter_complex "$FILTER" -map '[v]' \
      -c:v mjpeg -q:v "$QUALITY" -f mpjpeg -listen 1 "http://0.0.0.0:${PORT}/video"
    echo "[$(date +%H:%M:%S)] 视频中断，1s 后重启" >&2
    sleep 1
  done
}

run_audio &
APID=$!
sleep 1
run_video &
VPID=$!

# 收到停止信号时把两个子进程一起带走（procd stop / kill 都会触发）。
cleanup() {
  kill "$VPID" "$APID" 2>/dev/null
  wait "$VPID" "$APID" 2>/dev/null
  exit 0
}
trap cleanup INT TERM
wait
