#!/bin/sh
# ============================================================================
# ESP32-IPTV —— 一键备份（在软路由上跑）
# 用法: sh tools/backup.sh
# 备份内容: 整个 /opt/esp32-iptv 脚本、频道表、README、工具，外加 /etc/init.d/esp32-iptv
# 输出目录: /opt/esp32-iptv-backups/
# ============================================================================

DST=/opt/esp32-iptv
BAK=/opt/esp32-iptv-backups
TS="$(date +%Y%m%d_%H%M%S)"
OUT="$BAK/esp32-iptv-$TS.tar.gz"

[ -d "$DST" ] || { echo "!! 找不到 $DST"; exit 1; }
mkdir -p "$BAK"

# 全备（含 80MB ffmpeg-static）；想省空间可在 tar 后加 --exclude=opt/esp32-iptv/ffmpeg-static
tar czf "$OUT" -C / opt/esp32-iptv etc/init.d/esp32-iptv 2>/dev/null || {
  echo "!! 备份失败"; exit 1;
}

ls -lh "$OUT"
echo
echo "备份完成: $OUT"
echo "里面包含: /opt/esp32-iptv/ 全部 + /etc/init.d/esp32-iptv"
echo "恢复方法: sh $DST/tools/rollback.sh $OUT"
echo
echo "查看已有备份: ls -lh $BAK/"
