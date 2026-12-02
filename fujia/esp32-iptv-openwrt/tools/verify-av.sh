#!/bin/sh
# ============================================================================
# ESP32-IPTV —— 端到端验证 /av 复用流（在软路由上直接跑）
# 用法: sh tools/verify-av.sh [频道key] [抓流秒数]
#   sh tools/verify-av.sh cctv1 8
# 作用: 抓一段 /av 流，数视频/音频帧头、JPEG SOI/EOI，打印结论。
# 说明: wget -T 只管连接超时，无限流不会自己退出，所以后台 + sleep + kill 硬限时。
# ============================================================================

DST=/opt/esp32-iptv
KEY="${1:-cctv1}"
SEC="${2:-8}"
PORT="$(grep -o 'PORT=[0-9][0-9]*' /etc/init.d/esp32-iptv 2>/dev/null | head -1 | cut -d= -f2)"
PORT="${PORT:-6666}"
URL="http://127.0.0.1:${PORT}/${KEY}/av"
TMP="/tmp/esp32-verify-${KEY}.bin"

echo "========== ESP32-IPTV 端到端验证 =========="
echo "频道: $KEY   URL: $URL   时长: ${SEC}s"
echo

/etc/init.d/esp32-iptv status 2>/dev/null | grep -q running || \
  echo "!! 服务没在跑，先执行 /etc/init.d/esp32-iptv restart"

rm -f "$TMP"
wget -T 5 -O "$TMP" "$URL" >/dev/null 2>&1 &
WPID=$!
sleep "$SEC"
kill "$WPID" 2>/dev/null || true
wait "$WPID" 2>/dev/null || true
sleep 1

if [ ! -s "$TMP" ]; then
  echo "!! 没抓到任何数据：检查端口、频道 key、源是否可用"
  exit 1
fi

SZ="$(wc -c < "$TMP")"
NV="$(grep -ao "$(printf "\xaa\x55\x56")" "$TMP" 2>/dev/null | wc -l)"
NA="$(grep -ao "$(printf "\xaa\x55\x41")" "$TMP" 2>/dev/null | wc -l)"
NSOI="$(grep -ao "$(printf "\xff\xd8")" "$TMP" 2>/dev/null | wc -l)"
NEOI="$(grep -ao "$(printf "\xff\xd9")" "$TMP" 2>/dev/null | wc -l)"

echo "抓到字节数      : $SZ"
echo "视频帧头 AA55 56: $NV"
echo "音频块头 AA55 41: $NA"
echo "JPEG 开始 FFD8  : $NSOI"
echo "JPEG 结束 FFD9  : $NEOI"
echo

if [ "$NV" -gt 0 ] && [ "$NA" -gt 0 ] && [ "$NSOI" -gt 0 ] && [ "$NEOI" -gt 0 ]; then
  echo "OK: 音视频复用流正常（有完整 JPEG 帧 + 音频块）。"
  echo "   若板子仍黑屏/无声，检查板子 /nettv URL 端口是否为 $PORT、音频URL是否留空、固件是否 b234+。"
else
  echo "!! 流不完整：视频帧头=$NV 音频块头=$NA SOI=$NSOI EOI=$NEOI"
  echo "   跑 sh $DST/doctor.sh fix $KEY 查解码器；或直接看 logread。"
fi
echo
echo "抓流文件保留在: $TMP  （可用 xxd -l 64 $TMP 看帧头）"
