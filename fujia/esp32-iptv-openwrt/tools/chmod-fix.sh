#!/bin/sh
# ============================================================================
# ESP32-IPTV —— 一键修复文件权限（在软路由上跑）
# 用法: sh tools/chmod-fix.sh
# 场景: 从 Windows 拷贝/解压后脚本丢失可执行位，服务起不来时跑这个。
# ============================================================================

DST=/opt/esp32-iptv
[ -d "$DST" ] || { echo "!! 找不到 $DST"; exit 1; }

chmod +x "$DST"/*.sh "$DST/esp32-iptv" "$DST/avmux" "$DST/ffmpeg-static" 2>/dev/null || true
chmod +x "$DST/tools/"*.sh 2>/dev/null || true
chmod +x /etc/init.d/esp32-iptv 2>/dev/null || true
chmod 644 "$DST/iptv-channels.cfg" "$DST/README.md" "$DST/SOURCES.md" 2>/dev/null || true

echo "权限已修复。核对:"
ls -l "$DST" | grep -E 'esp32-iptv|\.sh$|avmux|ffmpeg-static|cfg'
echo
/etc/init.d/esp32-iptv restart
sleep 2
/etc/init.d/esp32-iptv status
netstat -ltn 2>/dev/null | grep ':6666' || echo "!! 6666 没监听，看日志"
