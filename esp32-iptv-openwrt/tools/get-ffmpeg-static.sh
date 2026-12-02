#!/bin/sh
# ============================================================================
# ESP32-IPTV —— 独立下载带 h264 的静态 ffmpeg（在软路由上跑）
# 用法: sh tools/get-ffmpeg-static.sh
# 说明: iStoreOS/OpenWrt 自带 ffmpeg 通常没有原生 h264 解码（只有 v4l2m2m，x86 用不了），
#       视频必须用静态版。本脚本和 doctor.sh fix 同源，单独提供方便小白/离线排错。
# 来源: https://johnvansickle.com/ffmpeg/releases/  （也可从 https://dl.shiping.date/ffmpeg/ 手动下）
# ============================================================================

DST=/opt/esp32-iptv
OUT="$DST/ffmpeg-static"
XZ=/tmp/esp32-ffmpeg-static.tar.xz
EX=/tmp/esp32-ff-extract

ARCH="$(uname -m)"
case "$ARCH" in
  x86_64|amd64) U="https://johnvansickle.com/ffmpeg/releases/ffmpeg-release-amd64-static.tar.xz" ;;
  aarch64|arm64) U="https://johnvansickle.com/ffmpeg/releases/ffmpeg-release-arm64-static.tar.xz" ;;
  *) echo "!! 未适配架构 $ARCH：请手动下载对应静态 ffmpeg 放到 $OUT"; exit 1 ;;
esac

command -v xz >/dev/null 2>&1 || opkg install xz >/dev/null 2>&1 || true
command -v wget >/dev/null 2>&1 || { echo "!! 缺 wget，先 opkg install wget"; exit 1; }

echo "下载静态 ffmpeg ($ARCH) ..."
rm -f "$XZ"
wget -q -O "$XZ" "$U" 2>/dev/null || {
  echo "!! 下载失败，检查软路由外网/DNS；也可手动从 https://dl.shiping.date/ffmpeg/ 下载后 scp 到 $OUT"
  exit 1
}
rm -rf "$EX"; mkdir -p "$EX"
tar -xJf "$XZ" -C "$EX" 2>/dev/null || tar -xf "$XZ" -C "$EX"
BIN="$(find "$EX" -maxdepth 2 -name ffmpeg -type f | head -1)"
[ -n "$BIN" ] || { echo "!! 解压包里没找到 ffmpeg"; exit 1; }
cp "$BIN" "$OUT"; chmod +x "$OUT"

echo "已安装: $OUT"
ls -lh "$OUT"
echo "--- 验证 h264/hevc/mjpeg/mp3 ---"
"$OUT" -hide_banner -decoders 2>/dev/null | awk '$2=="h264"||$2=="hevc" {print "  D " $0}'
"$OUT" -hide_banner -encoders 2>/dev/null | awk '$2=="mjpeg"||$2=="libmp3lame" {print "  E " $0}'
/etc/init.d/esp32-iptv restart >/dev/null 2>&1 || true
echo "完成。跑 sh $DST/doctor.sh cctv1 体检。"
