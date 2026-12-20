#!/usr/bin/env bash
#
# 【历史脚本：双端口 /video + /audio 方案，仅留档】
# 现行方案请用源码根目录 esp32-iptv-openwrt/（v13.1，OpenWrt 路由器 + procd，
# 单连接 /av，端口 6666）。本脚本只在还跑旧方案的机器上保留。
#
# IPTV -> MJPEG + MP3 HTTP stream for the ATS-Mini ESP32-S3 receiver.
#
# The board has no hardware video decoder. This script uses ffmpeg to turn any
# IPTV source (m3u8 / ts / rtsp / http) into a tiny MJPEG stream the board can
# software-decode frame by frame with TJpgDec, plus a separate audio stream fed
# to the board's ESP32AudioI2S player. Two HTTP endpoints are exposed:
#
#   http://<this-host>:<PORT>/video     multipart/x-mixed-replace MJPEG, 320x170
#   http://<this-host>:<PORT+1>/audio   audio/mpeg (MP3), mono/stereo 44.1 kHz
#
# IMPORTANT: video and audio use DIFFERENT ports (PORT and PORT+1).
#   - Two ffmpeg "-listen 1" outputs in ONE process deadlock on ffmpeg 4.2.
#   - Two processes CANNOT bind the same port.
#   - So each stream is its own ffmpeg process on its own port. Verified: with
#     separate ports the two streams coexist fine (the board connects video
#     first, then audio, so the source is not hammered simultaneously).
# Point the board's "网络电视" video URL at :PORT/video and audio URL at
# :PORT+1/audio (the audio URL is editable on the /nettv config page).
#
# Stability notes (2026-11-30):
#   * ffmpeg's HTTP output is SINGLE-CLIENT. When the board reconnects or a
#     browser tab closes mid-stream, the write fails with "Connection reset by
#     peer" / "Broken pipe" and ffmpeg exits. Each process is wrapped in an
#     auto-restart loop, so a fresh listener comes back in 1s and the board's
#     own reconnect picks it up. This fixes the "Connection reset by peer" log.
#   * -reconnect* is input-side only; it keeps the m3u8 HTTP input alive across
#     playlist segment ends ("URL read error: End of file" is normal).
#
# Usage:
#   ./tools/iptv-stream.sh -u <url> [options]
#
# Options:
#   -u URL     IPTV source URL (required). e.g. http://x/live.m3u8 or rtsp://...
#   -p PORT    base HTTP port; video=PORT, audio=PORT+1 (default 8080)
#   -W WIDTH   video width  (default 320, matches the board screen)
#   -H HEIGHT  video height (default 170, matches the board screen)
#   -r FPS     video frame rate (default 25; lower to 8-12 if the board stutters)
#   -q QUALITY MJPEG quality 2-31, lower = better (default 8)
#   -b BITRATE audio bitrate in kbps (default 128)
#   -A         audio-only source: no video, audio served at :PORT/audio
#   -h         show this help
#
# Requirements: ffmpeg with the mjpeg + libmp3lame encoders (stock Ubuntu /
# OpenWrt ffmpeg-full builds have both).
#
# Examples:
#   ./tools/iptv-stream.sh -u 'http://isp.example/live/chan.m3u8'
#   ./tools/iptv-stream.sh -u 'rtsp://cam.local/stream' -p 8090 -r 10
#   ./tools/iptv-stream.sh -u 'http://radio.example/stream' -A
#
set -uo pipefail

SRC=""
PORT=8080
# 2026-11-30 帧率/画质设置：
#   * 用户要求 25fps（画面更连贯）。注意：ESP32-S3 软解 JPEG + SPI 刷屏，
#     25fps 每帧只有 ~40ms，对板子偏重；若实测又卡/掉帧，把 FPS 调回 12 或 8。
#   * 分辨率对齐右侧分栏视频区 220x166，1:1 不缩放、不拉伸。
FPS=25
QUALITY=12
WIDTH=220
HEIGHT=166
ABR=128
AUDIO_ONLY=0

usage() { sed -n '2,/^set /p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }

while [ $# -gt 0 ]; do
  case "$1" in
    -u) SRC="${2:-}"; shift 2 ;;
    -p) PORT="${2:-}"; shift 2 ;;
    -W) WIDTH="${2:-}"; shift 2 ;;
    -H) HEIGHT="${2:-}"; shift 2 ;;
    -r) FPS="${2:-}"; shift 2 ;;
    -q) QUALITY="${2:-}"; shift 2 ;;
    -b) ABR="${2:-}"; shift 2 ;;
    -A) AUDIO_ONLY=1; shift ;;
    -h|--help) usage 0 ;;
    *) echo "unknown option: $1" >&2; usage 1 ;;
  esac
done

[ -n "$SRC" ] || { echo "IPTV source URL is required (-u)" >&2; usage 1; }
command -v ffmpeg >/dev/null 2>&1 || { echo "ffmpeg not found; install it first" >&2; exit 1; }

# BusyBox hostname (OpenWrt/iStoreOS) has no -I; use `ip` which is always
# present. Guard with `|| true` so a failed probe cannot abort under set -u.
HOST_IP="$(ip -4 -o addr show scope global 2>/dev/null | awk '{print $4}' | cut -d/ -f1 | head -1 || true)"
[ -n "$HOST_IP" ] || HOST_IP="<this-host>"

APORT=$((PORT + 1))

echo "==> source      : $SRC"
if [ "$AUDIO_ONLY" -eq 1 ]; then
  echo "==> audio       : http://${HOST_IP}:${PORT}/audio  (MP3 ${ABR}k)"
else
  echo "==> video       : http://${HOST_IP}:${PORT}/video  (${WIDTH}x${HEIGHT} @ ${FPS}fps, MJPEG q${QUALITY})"
  echo "==> audio       : http://${HOST_IP}:${APORT}/audio  (MP3 ${ABR}k)"
fi
echo "==> board URLs  : use the LAN IP of this machine, not <this-host>"
echo "==> auto-restart: on (client disconnect recovers in 1s)"
echo

FILTER="[0:v]scale=${WIDTH}:${HEIGHT}:force_original_aspect_ratio=decrease,pad=${WIDTH}:${HEIGHT}:(ow-iw)/2:(oh-ih)/2,setsar=1,fps=${FPS},format=yuvj420p[v]"

# Common INPUT options. -reconnect* is input-side (HTTP/m3u8) only. -c:v h264
# forces software decode (avoids h264_v4l2m2m probing on OpenWrt).
INPUT_OPTS=(-hide_banner -loglevel warning -re -reconnect 1 -reconnect_streamed 1 -reconnect_delay_max 5 -c:v h264 -i "$SRC")

run_video() {
  while true; do
    ffmpeg "${INPUT_OPTS[@]}" \
      -filter_complex "$FILTER" \
      -map '[v]' -c:v mjpeg -q:v "$QUALITY" -f mpjpeg -listen 1 \
      "http://0.0.0.0:${PORT}/video"
    echo "[$(date +%H:%M:%S)] video 中断，1s 后重启..." >&2
    sleep 1
  done
}

run_audio() {
  while true; do
    # -content_type audio/mpeg 是关键：ffmpeg 4.2 的 mp3 muxer 在 HTTP 上默认
    # 发 application/octet-stream，板端 ESP32AudioI2S 把它映射成 CT_TXT（当文本
    # 播放器），于是「连接完成 31ms」后立刻 EOF、播完 noAudio1、报「无法解码」。
    # 显式 audio/mpeg 才会被映射成 CT_MP3 正常出声。实测 2026-11-30。
    if [ "$AUDIO_ONLY" -eq 1 ]; then
      ffmpeg "${INPUT_OPTS[@]}" \
        -vn -c:a libmp3lame -b:a "${ABR}k" -ac 2 -ar 44100 \
        -f mp3 -content_type audio/mpeg -listen 1 "http://0.0.0.0:${PORT}/audio"
    else
      ffmpeg "${INPUT_OPTS[@]}" \
        -vn -c:a libmp3lame -b:a "${ABR}k" -ac 2 -ar 44100 \
        -f mp3 -content_type audio/mpeg -listen 1 "http://0.0.0.0:${APORT}/audio"
    fi
    echo "[$(date +%H:%M:%S)] audio 中断，1s 后重启..." >&2
    sleep 1
  done
}

if [ "$AUDIO_ONLY" -eq 1 ]; then
  run_audio
else
  # Stagger the two listeners slightly so both source pulls never start on the
  # exact same tick (some IPTV servers rate-limit simultaneous connections).
  run_audio &
  APID=$!
  sleep 1
  run_video &
  VPID=$!
  trap 'kill "$VPID" "$APID" 2>/dev/null || true' INT TERM
  wait "$VPID" "$APID"
fi
