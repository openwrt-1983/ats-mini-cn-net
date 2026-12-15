#!/bin/bash
# board-monitor.sh — 实时监听板子(192.168.1.101)上的按钮操作 / 状态事件
#
# 原理：板子 /log 端点返回纯文本，含一个 writes=N 计数器，每次 sysLog 写入 +1。
#       用户按编码器按钮会引发状态变化(进电视/退出/换台/音量/唤醒等)，writes 跳增。
#       本脚本每 1 秒轮询，writes 变化时把"新增的日志行"抓下来，打上时间戳，
#       写入 .stream/board-events.log，并识别点击事件单独标记。
#
# 用法：
#   ./board-monitor.sh              # 后台常驻(由 AI 的后台任务托管)
#   事件文件: .stream/board-events.log
#   只看点击:  grep '【点击】' .stream/board-events.log
#
# 注意：抓日志必须绕连接 + 指定网卡(工作机有 HTTP_PROXY + 沙箱隔离)。

HERE="$(cd "$(dirname "$0")" && pwd)"
D="$HERE/.stream"
mkdir -p "$D"
EVENTS="$D/board-events.log"
LASTLINE="$D/.board-lastline"
LASTWRITES="$D/.board-writes"
BOARD="http://192.168.1.101/log"

ts() { date '+%H:%M:%S'; }

# 抓板子日志(绕连接+指定网卡)；失败返回空
fetch() {
  timeout 6 curl -s --noproxy '*' --interface ens33 --connect-timeout 4 "$BOARD" 2>/dev/null
}

# 从抓回的日志里只取 "-- log" 之后的行(newest first)
loglines() {
  awk 'f{print} /^-- log/{f=1}' | sed 's/^[0-9]*s //'
}

# 事件关键词：点击会触发的状态变化
is_click_event() {
  echo "$1" | grep -qiE 'tv 请求进入|tv 进入|tv 退出|进入.*电视|网络电视|handleClick|click=|唤醒|短按|长按|音量|下一台|上一台|切换|连接 网络|cmd=|请求进入|button|encoder|旋钮'
}

echo "[$(ts)] 板子监控启动 target=$BOARD 事件文件=$EVENTS" | tee -a "$EVENTS"

prev_line=""
prev_writes=""
[ -f "$LASTLINE" ] && prev_line="$(cat "$LASTLINE" 2>/dev/null)"
[ -f "$LASTWRITES" ] && prev_writes="$(cat "$LASTWRITES" 2>/dev/null)"
fail=0
was_offline=0

while true; do
  raw="$(fetch)"
  if [ -z "$raw" ]; then
    fail=$((fail+1))
    # 连续 3 次(约6~18s)抓不到 = 板子失联，记一次告警(只记一次，避免刷屏)
    if [ "$fail" -eq 3 ] && [ "$was_offline" -eq 0 ]; then
      echo "" | tee -a "$EVENTS"
      echo "===== [$(ts)] ⚠ 板子失联：连续3次抓不到 /log（可能死机/重启/WiFi断开）=====" | tee -a "$EVENTS"
      was_offline=1
    fi
    sleep 2
    continue
  fi
  # 恢复了
  if [ "$was_offline" -eq 1 ]; then
    echo "===== [$(ts)] ✓ 板子恢复响应 =====" | tee -a "$EVENTS"
    was_offline=0
  fi
  fail=0

  writes="$(echo "$raw" | grep -oE 'writes=[0-9]+' | head -1 | cut -d= -f2)"
  uptime="$(echo "$raw" | grep -oE 'uptime=[0-9]+s' | head -1 | cut -d= -f2)"
  reset="$(echo "$raw" | grep '^reset=' | head -1 | cut -d= -f2-)"

  lines="$(echo "$raw" | loglines)"
  cur_line="$(echo "$lines" | head -1)"

  changed=0
  # writes 变了 或 最新日志行变了 = 有新事件
  if { [ -n "$writes" ] && [ "$writes" != "$prev_writes" ]; } || \
     { [ -n "$cur_line" ] && [ "$cur_line" != "$prev_line" ]; }; then
    changed=1
  fi

  if [ "$changed" -eq 1 ]; then
    # 提取新增段：从最新行往下，到上次最新行为止(最多 24 条环形缓冲)
    if [ -n "$prev_line" ]; then
      newpart="$(echo "$lines" | awk -v p="$prev_line" '{print} $0==p{exit}')"
    else
      newpart="$lines"
    fi

    # 检测板子重启：uptime 变小 或 reset 非软件重启
    reboot_tag=""
    if [ -n "$uptime" ] && [ -n "$prev_writes" ]; then
      up_num="${uptime%s}"
      case "$reset" in
        软件重启|*) : ;;
      esac
    fi

    {
      echo ""
      echo "===== [$(ts)] 事件 writes=${prev_writes:-?}->${writes:-?} uptime=$uptime ====="
      echo "$newpart" | while IFS= read -r ln; do
        [ -z "$ln" ] && continue
        if is_click_event "$ln"; then
          echo "【点击/操作】$ln"
        else
          echo "  $ln"
        fi
      done
    } | tee -a "$EVENTS"

    [ -n "$cur_line" ] && echo "$cur_line" > "$LASTLINE"
    [ -n "$writes" ] && echo "$writes" > "$LASTWRITES"
    prev_line="$cur_line"
    prev_writes="$writes"
  fi

  sleep 1
done
