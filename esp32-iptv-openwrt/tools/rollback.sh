#!/bin/sh
# ============================================================================
# ESP32-IPTV —— 从备份恢复（在软路由上跑，需显式确认）
# 用法: sh tools/rollback.sh <备份tar.gz>
#   sh tools/rollback.sh /opt/esp32-iptv-backups/esp32-iptv-20261130_234500.tar.gz
# 不传参数会列出可用备份。恢复会覆盖当前脚本和频道表 —— 必须输入 YES 才继续。
# ============================================================================

BAK=/opt/esp32-iptv-backups
DST=/opt/esp32-iptv

if [ -z "$1" ]; then
  echo "可用备份:"
  ls -lh "$BAK"/*.tar.gz /opt/esp32-iptv-backup-*.tar.gz 2>/dev/null || echo "  (没有备份)"
  echo
  echo "用法: sh $DST/tools/rollback.sh <备份tar.gz>"
  exit 0
fi

TAR="$1"
[ -f "$TAR" ] || { echo "!! 备份文件不存在: $TAR"; exit 1; }

# 简单校验备份里确实有主目录
tar tzf "$TAR" 2>/dev/null | grep -q 'opt/esp32-iptv/' || {
  echo "!! 这不像 esp32-iptv 的备份（里面没有 opt/esp32-iptv/）"; exit 1;
}

echo "即将用备份覆盖当前配置:"
echo "  备份: $TAR"
echo "  目标: $DST 与 /etc/init.d/esp32-iptv"
echo "当前频道表会被备份里的版本覆盖。确定请手工输入大写 YES:"
read -r CONFIRM
[ "$CONFIRM" = "YES" ] || { echo "已取消"; exit 0; }

/etc/init.d/esp32-iptv stop >/dev/null 2>&1 || true
# 先把现状留一份，避免恢复错了连回滚机会都没有
sh "$DST/tools/backup.sh" >/dev/null 2>&1 || true
tar xzf "$TAR" -C /
chmod +x "$DST"/*.sh "$DST/esp32-iptv" "$DST/avmux" "$DST/ffmpeg-static" \
         /etc/init.d/esp32-iptv "$DST/tools/"*.sh 2>/dev/null || true
/etc/init.d/esp32-iptv enable >/dev/null 2>&1 || true
/etc/init.d/esp32-iptv restart
sleep 3
/etc/init.d/esp32-iptv status
netstat -ltn 2>/dev/null | grep ':6666' || echo "!! 6666 没监听，检查日志"
echo "恢复完成。"
