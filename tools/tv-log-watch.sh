#!/bin/sh
# tv-log-watch.sh —— 网络电视「持续抓日志测试」取证脚本（只读）
#
# 用法: sh tools/tv-log-watch.sh [轮数=15] [间隔秒=15]
# 产出: captures/tv-log-watch-YYYYmmdd-HHMM.log
#   每轮同时抓：①板端 192.168.1.101 /log（fw、uptime、state、迟到帧、无信号、
#   收流超时、看门狗、换台/选台记录）；②软路由 192.168.1.100 logread 关键行 +
#   avmux/socat/ffmpeg 进程计数 + 服务状态。结尾自动汇总。
#
# 硬约束（实施规划规则 28）：只读取证，绝不改任何源码/配置/cfg/固件/台位；
# 路由器密码只在运行时从本机凭据文件读入内存，绝不写进本脚本或任何仓库文件。
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ROUNDS="${1:-15}"
INTERVAL="${2:-15}"
BOARD="192.168.1.101"
ROUTER="192.168.1.100"
CRED="${TVWATCH_CRED:-$HOME/.workbuddy/credentials/openwrt-router.token}"
OUT="$ROOT/captures/tv-log-watch-$(date +%Y%m%d-%H%M).log"

ASK="$(mktemp /tmp/tvwatch-ask.XXXXXX)"
chmod 700 "$ASK"
printf '#!/bin/sh\necho "%s"\n' "$(cat "$CRED")" > "$ASK"
export SSH_ASKPASS="$ASK" SSH_ASKPASS_REQUIRE=force DISPLAY=:0

echo "=== 持续抓日志开始 $(date '+%F %T') 轮数=$ROUNDS 间隔=${INTERVAL}s ===" > "$OUT"
echo "=== 输出: $OUT ===" >> "$OUT"

i=1
while [ "$i" -le "$ROUNDS" ]; do
  {
    echo ""
    echo "===== 采样 $i/$ROUNDS  $(date '+%F %T') ====="
    echo "--- 板端 /log ---"
    curl -s --noproxy '*' -m 6 "http://$BOARD/log" | awk 'NR<=11 || /无信号|请换台|无码流|收流超时|看门狗|迟到帧|重连|选台|换台|视频已连接|AV时间戳|非法|错误|error/'
    echo "--- 软路由 logread / 进程 ---"
    setsid ssh -o StrictHostKeyChecking=no -o ConnectTimeout=8 "root@$ROUTER" '
      logread | tail -60 | grep -E "404|非法频道|av 接入|启动 ffmpeg|Immediate exit|Broken pipe|缓存|Error|错误" | tail -12
      printf "进程 avmux=%s socat=%s ffmpeg=%s  " \
        "$(ps | grep -c "[a]vmux")" "$(ps | grep -c "[s]ocat")" "$(ps | grep -c "[f]fmpeg-static")"
      /etc/init.d/esp32-iptv status 2>/dev/null
    ' 2>/dev/null
    echo ""
  } >> "$OUT" 2>&1
  i=$((i + 1))
  [ "$i" -le "$ROUNDS" ] && sleep "$INTERVAL"
done

rm -f "$ASK"

{
  echo ""
  echo "===== 汇总 $(date '+%F %T') ====="
  printf "采样轮数: %s\n" "$ROUNDS"
  printf "板端 fw 版本(去重): "
  grep -o 'fw=ats-mini-cn-net [0-9: -]*' "$OUT" | sort -u | tr '\n' ' '; echo
  printf "板端 uptime 范围: "
  grep -o 'uptime=[0-9]*s' "$OUT" | sort -u | tr '\n' ' '; echo
  printf "'无信号/请换台/无码流' 命中: %s\n" "$(grep -c -E '无信号|请换台|无码流' "$OUT" || true)"
  printf "'收流超时' 命中: %s\n" "$(grep -c '收流超时' "$OUT" || true)"
  printf "'任务看门狗' 命中: %s\n" "$(grep -c '看门狗' "$OUT" || true)"
  printf "'迟到帧' 行: "
  grep -o '迟到帧=[0-9]*' "$OUT" | sort -u | tr '\n' ' '; echo
  printf "板端出现过的选台: "
  grep -o '选台 [A-Za-z0-9+]*' "$OUT" | sort -u | tr '\n' ' '; echo
  printf "软路由 404 行: %s / 非法频道 key 行: %s / av 接入行: %s\n" \
    "$(grep -c 'HTTP error 404' "$OUT" || true)" \
    "$(grep -c '非法频道' "$OUT" || true)" \
    "$(grep -c 'av 接入' "$OUT" || true)"
  printf "软路由进程计数样本: "
  grep -o '进程 avmux=[0-9]* socat=[0-9]* ffmpeg=[0-9]*' "$OUT" | sort -u | tr '\n' ' '; echo
  echo "=== 持续抓日志结束 ==="
} >> "$OUT" 2>&1

echo "DONE $OUT"
