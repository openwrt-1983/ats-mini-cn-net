#!/bin/sh
# ============================================================================
# ESP32-IPTV 网络电视推流 —— OpenWrt 一键安装/更新（v13.2：相对 pts + 断网缓存）
# 把整个 esp32-iptv/ 目录拷到软路由任一处（如 /tmp/esp32-iptv），在软路由上执行：
#   sh /tmp/esp32-iptv/install-openwrt.sh
# 作用：装 ffmpeg + lame + socat、装脚本到 /opt/esp32-iptv、注册 procd 服务、
#       开机自启并立即启动。更新时重跑本脚本即可（会先停新旧服务）。
#
# 文件集：核心 4 个（esp32-iptv / iptv-channels.sh / iptv-http.sh /
# iptv-channels.cfg）+ 二进制 2 个（ffmpeg-static / avmux）+ 工具脚本
# （install-openwrt.sh / doctor.sh / tools/*.sh）+ 文档 README.md + SOURCES.md
# + avmux 源码。旧的 iptv-channel.sh、check-video.sh、fix-decoder.sh、
# fix-video.sh 已合并进 doctor.sh，不再安装。
# ============================================================================

set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
DST=/opt/esp32-iptv

echo "==> 1/5 装依赖（ffmpeg + mp3 编码器 + socat）"
opkg update >/dev/null 2>&1 || echo "  opkg update 失败，尝试继续（可能已装过）"
if ! command -v ffmpeg >/dev/null 2>&1; then
  opkg install ffmpeg || { echo "ffmpeg 安装失败，检查软件源"; exit 1; }
fi
# 视频走静态 ffmpeg（自带 h264 解码 + mjpeg/mp3 编码），系统 ffmpeg 只做兜底。
# 缺原生 h264 时提示用 doctor.sh fix 下载静态版。
if ! ffmpeg -hide_banner -decoders 2>/dev/null | awk '$2 == "h264" { found=1 } END { exit !found }'; then
  echo "  系统 ffmpeg 无原生 h264：视频会用 /opt/esp32-iptv/ffmpeg-static"
  echo "  （若该文件缺失，跑 sh $DST/doctor.sh fix 下载）"
fi
if ! command -v socat >/dev/null 2>&1; then
  echo "  安装 socat（单端口按需分发）..."
  opkg install socat 2>/dev/null || echo "  socat 安装失败；将尝试 nc -e，若也不可用请手动 opkg install socat"
fi

echo "==> 2/5 停旧服务（兼容老的 ats-mini-iptv）"
/etc/init.d/esp32-iptv stop >/dev/null 2>&1 || true
/etc/init.d/ats-mini-iptv stop >/dev/null 2>&1 || true
/etc/init.d/ats-mini-iptv disable >/dev/null 2>&1 || true

echo "==> 3/5 安装脚本到 $DST"
mkdir -p "$DST/.stream"
# 核心脚本
cp "$DIR/iptv-channels.sh" "$DIR/iptv-http.sh" "$DST/"
chmod +x "$DST/iptv-channels.sh" "$DST/iptv-http.sh"
# 工具脚本
[ -f "$DIR/doctor.sh" ] && { cp "$DIR/doctor.sh" "$DST/"; chmod +x "$DST/doctor.sh"; }
[ -f "$DIR/README.md" ] && cp "$DIR/README.md" "$DST/README.md"
[ -f "$DIR/SOURCES.md" ] && cp "$DIR/SOURCES.md" "$DST/SOURCES.md"
# 运维工具（备份/回滚/验证/权限/下载静态 ffmpeg）
[ -d "$DIR/tools" ] && {
  mkdir -p "$DST/tools"
  cp "$DIR/tools/"*.sh "$DST/tools/" 2>/dev/null || true
  chmod +x "$DST/tools/"*.sh 2>/dev/null || true
}
# 二进制：avmux 和静态 ffmpeg（源码包 avmux/avmux 子目录）
[ -f "$DIR/avmux/avmux" ] && { cp "$DIR/avmux/avmux" "$DST/avmux"; chmod +x "$DST/avmux"; }
[ -f "$DIR/ffmpeg-static" ] && { cp "$DIR/ffmpeg-static" "$DST/ffmpeg-static"; chmod +x "$DST/ffmpeg-static"; }
# avmux 源码也留一份在软路由上，方便以后直接改/查
[ -f "$DIR/avmux/avmux.c" ] && {
  mkdir -p "$DST/avmux-src"
  cp "$DIR/avmux/avmux.c" "$DST/avmux-src/avmux.c"
  [ -f "$DIR/avmux/test-avmux.sh" ] && cp "$DIR/avmux/test-avmux.sh" "$DST/avmux-src/test-avmux.sh"
}
echo "  已装: $(ls "$DST" | grep -v '\.cfg$' | grep -v '^\.' | tr '\n' ' ')"

# 频道表升级：旧表是「频道名|源URL|数字端口」，自动迁移成「key|频道名|源URL」。
if [ -f "$DST/iptv-channels.cfg" ]; then
  OLD_FORMAT="$(awk -F'|' '/^[ \t]*#/ { next } NF>=3 { p=$3; gsub(/[ \t]/,"",p); if (p ~ /^[0-9]+$/) { print "yes"; exit } }' "$DST/iptv-channels.cfg")"
  if [ "$OLD_FORMAT" = "yes" ]; then
    cp "$DST/iptv-channels.cfg" "$DST/iptv-channels.old.cfg"
    awk -F'|' '/^[ \t]*#/ { next } NF>=3 { i++; printf "ch%d|%s|%s\n", i, $1, $2 }' "$DST/iptv-channels.cfg" > "$DST/iptv-channels.cfg.new"
    mv "$DST/iptv-channels.cfg.new" "$DST/iptv-channels.cfg"
    echo "  已迁移旧端口式频道表 -> key 式；备份: $DST/iptv-channels.old.cfg"
    echo "  请把板子 /nettv 的 URL 改成 /ch1/av 这种格式（音频URL留空）"
  else
    echo "  保留现有频道表 $DST/iptv-channels.cfg"
  fi
else
  cp "$DIR/iptv-channels.cfg" "$DST/iptv-channels.cfg"
fi

echo "==> 4/5 注册 procd 服务"
cp "$DIR/esp32-iptv" /etc/init.d/esp32-iptv
chmod +x /etc/init.d/esp32-iptv
/etc/init.d/esp32-iptv enable
/etc/init.d/esp32-iptv start

echo "==> 5/5 验证"
sleep 6
echo "--- 服务状态 ---"
/etc/init.d/esp32-iptv status 2>&1 || true
echo "--- 监听端口 ---"
netstat -ltn 2>/dev/null | grep -E ':6666' || ss -ltn 2>/dev/null | grep -E ':6666' || echo "  (暂无 6666 监听，看日志)"
echo "--- 软路由 LAN IP（板子网页填这个）---"
ip -4 addr show br-lan 2>/dev/null | grep -oE 'inet [0-9.]+' | head -1 || ip -4 addr show 2>/dev/null | grep -oE 'inet [0-9.]+' | head -1
echo "--- 服务日志 ---"
logread 2>/dev/null | grep 'esp32-iptv' | tail -10 || true

echo
echo "完成。板子网页 /nettv 填（IP 换成上面查到的 LAN IP，音频URL留空）："
echo "  央视|央视一套|http://<LAN IP>:6666/cctv1/av|"
echo "key（cctv1）来自 $DST/iptv-channels.cfg 第一列；所有频道共用 6666 一个端口。"
echo "常用：/etc/init.d/esp32-iptv {start|stop|restart|status}"
echo "改频道：编辑 $DST/iptv-channels.cfg 后 restart"
echo "设断网缓存：编辑 $DST/iptv-channels.sh 顶部【用户设置区】后 restart"
echo "  默认已开 60 秒缓存（CACHE_SEC=60），不用改也能用；设 0 可关闭"
echo "体检/修复：sh $DST/doctor.sh cctv1    或    sh $DST/doctor.sh fix cctv1"
