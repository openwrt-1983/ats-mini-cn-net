#!/bin/sh
# ============================================================================
# ESP32-IPTV 网络电视 —— 一键体检 + 修复（合并原 check-video / fix-decoder / fix-video）
# 在软路由上执行：
#   sh /opt/esp32-iptv/doctor.sh [频道key]         # 体检（默认 cctv1，抓 /av 流）
#   sh /opt/esp32-iptv/doctor.sh fix [频道key]     # 先确保有原生 h264 解码器，再体检
# 新方案是 /av 单连接复用流（AA55 帧头），本脚本按新格式数视频/音频帧。
# ============================================================================

DST=/opt/esp32-iptv
STATIC="$DST/ffmpeg-static"
TMP=/tmp/esp32-av-doctor.bin
KEY=cctv1
DO_FIX=0
[ "$1" = "fix" ] && { DO_FIX=1; shift; }
[ -n "$1" ] && KEY="$1"

PORT="$(grep -o 'PORT=[0-9][0-9]*' /etc/init.d/esp32-iptv 2>/dev/null | head -1 | cut -d= -f2)"
PORT="${PORT:-6666}"
URL="http://127.0.0.1:${PORT}/${KEY}/av"

SYS_FFMPEG="$(command -v ffmpeg)"
DECODER="$SYS_FFMPEG"
[ -x "$STATIC" ] && DECODER="$STATIC"

has_native_codec() {
  _ff="$1"; _codec="$2"
  [ -x "$_ff" ] || return 1
  "$_ff" -hide_banner -decoders 2>/dev/null | awk -v c="$_codec" '$2 == c { found=1 } END { exit !found }'
}

ensure_h264() {
  if has_native_codec "$SYS_FFMPEG" h264; then
    echo "  系统 ffmpeg 已有原生 h264: $SYS_FFMPEG"; return 0
  fi
  if has_native_codec "$STATIC" h264; then
    echo "  静态 ffmpeg 已有原生 h264: $STATIC"; return 0
  fi
  echo "  !! 缺原生 h264 解码器（只有 h264_v4l2m2m 在 x86 软路由用不了）。"
  echo "  正在下载静态 ffmpeg（约 38MB）..."
  ARCH="$(uname -m)"
  case "$ARCH" in
    x86_64|amd64) U="https://johnvansickle.com/ffmpeg/releases/ffmpeg-release-amd64-static.tar.xz" ;;
    aarch64|arm64) U="https://johnvansickle.com/ffmpeg/releases/ffmpeg-release-arm64-static.tar.xz" ;;
    *) echo "  !! 架构 $ARCH 未适配，请手动把静态 ffmpeg 放到 $STATIC"; return 1 ;;
  esac
  command -v xz >/dev/null 2>&1 || opkg install xz >/dev/null 2>&1 || true
  XZ=/tmp/esp32-ffmpeg-static.tar.xz
  rm -f "$XZ"
  wget -q -O "$XZ" "$U" 2>/dev/null || { echo "  !! 下载失败，检查外网或手动传 $STATIC"; return 1; }
  rm -rf /tmp/esp32-ff-extract; mkdir -p /tmp/esp32-ff-extract
  tar -xJf "$XZ" -C /tmp/esp32-ff-extract 2>/dev/null || tar -xf "$XZ" -C /tmp/esp32-ff-extract
  BIN="$(find /tmp/esp32-ff-extract -maxdepth 2 -name ffmpeg -type f | head -1)"
  [ -n "$BIN" ] || { echo "  !! 解压包里没找到 ffmpeg"; return 1; }
  cp "$BIN" "$STATIC"; chmod +x "$STATIC"
  echo "  已装: $STATIC"; ls -lh "$STATIC"
  /etc/init.d/esp32-iptv restart >/dev/null 2>&1 || true
}

echo "========== ESP32-IPTV 网络电视体检 [$(date +%H:%M:%S)] =========="
echo "频道 key: $KEY   端口: $PORT   /av 单连接"

if [ "$DO_FIX" = "1" ]; then
  echo
  echo "========== 0. 修复模式：确保原生 h264 =========="
  ensure_h264 || exit 1
fi

echo
echo "========== 1. ffmpeg 能力（当前用: $DECODER）=========="
echo "-- 编码器 --"
"$DECODER" -hide_banner -encoders 2>/dev/null | grep -E 'mjpeg|libmp3lame' | sed 's/^/  /' || echo "  !! 缺编码器"
echo "-- 原生 h264/hevc 解码器 --"
"$DECODER" -hide_banner -decoders 2>/dev/null | awk '$2=="h264" || $2=="hevc" {print "  " $0}' || true
has_native_codec "$DECODER" h264 || echo "  !! 无原生 h264 → 跑: sh $DST/doctor.sh fix $KEY"

echo
echo "========== 2. 频道表 =========="
grep -v '^[[:space:]]*#' "$DST/iptv-channels.cfg" 2>/dev/null | grep "^${KEY}|" || echo "  !! 找不到 key=[$KEY]，检查 $DST/iptv-channels.cfg"

echo
echo "========== 3. 抓 9 秒 /av 流并数帧 =========="
echo "URL: $URL"
rm -f "$TMP"
# 抓 9 秒 /av 流：wget -T 只管连接超时，持续收到数据时不会自己退出，
# 所以用后台 + sleep + kill 硬性限时（busybox ash 下 socat 管道+sleep 会卡住）。
wget -T 8 -O "$TMP" "$URL" >/dev/null 2>&1 &
WPID=$!
sleep 9
kill "$WPID" 2>/dev/null || true
wait "$WPID" 2>/dev/null || true
if [ -s "$TMP" ]; then
  ls -lh "$TMP"
  # 轻量数帧：视频帧 payload 是完整 JPEG（FFD8 开头），数 SOI 即视频帧数；
  # 每个视频帧头 AA55 56 也可数，但 grep -ao 对二进制更稳更快。
  NV="$(grep -ao "$(printf "\xff\xd8")" "$TMP" 2>/dev/null | wc -l)"
  NA="$(grep -ao "$(printf "\xaa\x55\x41")" "$TMP" 2>/dev/null | wc -l)"
  echo "  视频帧(JPEG FFD8): $NV    音频块头(AA55 41): $NA"
  if [ "$NV" -gt 0 ] 2>/dev/null; then
    echo "  OK: 软路由侧 /av 复用流出帧正常。若板子无画面/无声，检查板端固件(b234+)和 /nettv 的 URL（端口必须是 6666，音频URL留空）。"
  else
    echo "  !! 没有视频帧。看下面日志里的 ffmpeg 报错。"
  fi
else
  echo "  !! 没抓到数据：服务没监听 / key 不对 / 源连不上。"
fi

echo
echo "========== 4. 服务日志（最近 20 行）=========="
logread 2>/dev/null | grep 'esp32-iptv' | tail -20 || echo "  (无日志)"

echo
echo "========== 5. 监听端口 =========="
netstat -ltn 2>/dev/null | grep ":$PORT" || ss -ltn 2>/dev/null | grep ":$PORT" || echo "  !! 端口 $PORT 没在监听，跑: /etc/init.d/esp32-iptv restart"

echo
echo "========== 体检完成 =========="
