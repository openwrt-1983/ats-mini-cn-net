#!/usr/bin/env bash
#
# stream-ctl.sh — 网络电视推流管家（在你自己的机器上运行）
#
# 【重要】AI 那侧的沙箱会在每轮对话结束时冻结后台进程，所以推流必须由你
# 在自己机器的终端上启动，才能真正常驻。AI 负责：你说「电视推流」→给出
# 一键命令 → 你跑 → 把 health.log / check 结果交给 AI → AI 诊断并给修改建议。
#
# 一句话触发约定：
#   你：「电视推流」 → 我给出下面这条一键命令并说明板子要填的 URL
#      cd /mnt/sdb1/esp32/ats-mini-cn-net/tools && ./stream-ctl.sh start
#   然后让我「看日志 / 检查推流」，我就抓 .stream/*.log 帮你排错。
#
# 用法:
#   stream-ctl.sh start [URL]   后台常驻启动推流（默认源=央视1套）
#   stream-ctl.sh stop          停止推流（含残留 ffmpeg 清理）
#   stream-ctl.sh status        查看进程 / 端口 / 板子应填的 URL
#   stream-ctl.sh check         自检：状态 + 日志错误扫描 + 最近日志
#   stream-ctl.sh log [N]       查看最近 N 行日志（默认 40）
#   stream-ctl.sh url [URL]     查看 / 修改默认源 URL（写入 .stream/url.cfg）
#   stream-ctl.sh watch [秒]    常驻自检，每 N 秒扫日志，告警写 health.log
#   stream-ctl.sh health        查看自检告警记录
#
# 设计要点:
#   * 用 setsid + nohup 让推流脱离终端常驻（前提：跑在你自己的真实终端）。
#   * 日志固定写到 .stream/stream.log，告警写 .stream/health.log，随时可抓。
#   * check 区分「致命错误」与「客户端断开后的正常自动恢复」，避免误报。
#   * 推荐另开一个终端跑 `stream-ctl.sh watch`，实现"自动抓错误日志"。
#
set -uo pipefail

HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
RUN="$HERE/.stream"
LOG="$RUN/stream.log"
PIDF="$RUN/stream.pid"
URLF="$RUN/url.cfg"
PORT=8080
APORT=8081
FALLBACK_URL='https://ali-m-l.cztv.com/channels/lantian/channel001/1080p.m3u8'
mkdir -p "$RUN"

host_ip() { ip -4 -o addr show scope global 2>/dev/null | awk '{print $4}' | cut -d/ -f1 | head -1; }
cur_url() { [ -s "$URLF" ] && cat "$URLF" || echo "$FALLBACK_URL"; }
listening(){ ss -ltn 2>/dev/null | grep -q ":$1 "; }
# 存活以「端口在监听」为准——setsid 会 fork，PID 文件里的中间进程会退出，
# 用 kill -0 判断会误报死亡。
alive() {
  if listening "$PORT" || listening "$APORT"; then return 0; fi
  [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null
}

do_start() {
  local url="${1:-$(cur_url)}"
  # 2026-11-30 修复「假启动」：alive() 只要任一端口在听就返回真，导致音频残留时
  # start 误判「已在运行」，崩掉的视频那路永远起不来（用户反复「又不播放」的根因）。
  # 这里要求两个端口都监听才算真正运行；缺任意一个就先彻底清理再起。
  if alive && listening "$PORT" && listening "$APORT"; then
    echo "[已经在运行] PID=$(cat "$PIDF")"; echo; do_status; return 0
  fi
  if listening "$PORT" || listening "$APORT"; then
    echo "[端口不完整，先清理残留再启动]"
    do_stop >/dev/null 2>&1 || true
    sleep 1
  fi
  echo "$url" > "$URLF"
  : > "$LOG"
  setsid nohup "$HERE/iptv-stream.sh" -u "$url" -p "$PORT" >>"$LOG" 2>&1 </dev/null &
  echo $! > "$PIDF"
  disown 2>/dev/null || true
  sleep 4
  echo "=========================================="
  echo "  网络电视推流 已启动"
  echo "=========================================="
  do_status
  echo
  echo "日志: $LOG"
  echo "（自动重启已开启：客户端断开会 1 秒内恢复）"
}

do_stop() {
  if alive; then
    local p; p=$(cat "$PIDF")
    kill -TERM -- "-$p" 2>/dev/null || kill "$p" 2>/dev/null
    sleep 1
  fi
  # 兜底：清掉本管家端口上的残留 ffmpeg
  for pat in "0.0.0.0:$PORT/video" "0.0.0.0:$APORT/audio"; do
    for f in $(pgrep -f "$pat" 2>/dev/null); do kill "$f" 2>/dev/null; done
  done
  rm -f "$PIDF"
  echo "[已停止]"
}

do_status() {
  local hip; hip=$(host_ip)
  if alive; then echo "进程   : 运行中 (PID $(cat "$PIDF"))"; else echo "进程   : 未运行"; fi
  if listening "$PORT"; then echo "视频   : :$PORT  监听中 ✓"; else echo "视频   : :$PORT  未监听 ✗"; fi
  if listening "$APORT"; then echo "音频   : :$APORT 监听中 ✓"; else echo "音频   : :$APORT 未监听 ✗"; fi
  echo "源     : $(cur_url)"
  echo "----------------------------"
  echo "板子视频 URL: http://$hip:$PORT/video"
  echo "板子音频 URL: http://$hip:$APORT/audio"
}

do_check() {
  echo "===== 推流自检 $(date '+%H:%M:%S') ====="
  do_status
  echo
  echo "----- 日志错误扫描 -----"
  if [ ! -s "$LOG" ]; then
    echo "[!] 日志为空——推流可能没起来"
    return 1
  fi
  local fatal
  fatal=$(grep -aE 'ffmpeg not found|Address already in use|Invalid data found|Connection refused|Unable to open|Unknown input|Error opening input|No such file|Permission denied|protocol not found' "$LOG" | tail -8)
  if [ -n "$fatal" ]; then
    echo "[致命错误]"
    echo "$fatal"
  else
    echo "✓ 无致命错误"
  fi
  local recon
  recon=$(grep -acE 'End of file|Broken pipe|Connection reset|中断，1s 后重启' "$LOG")
  echo "自动恢复次数（客户端断开属正常）: $recon"
  echo
  echo "----- 最近 20 行日志 -----"
  tail -20 "$LOG"
  echo "=============================="
  [ -z "$fatal" ] && alive && listening "$PORT" && listening "$APORT"
}

do_log() { tail -n "${1:-40}" "$LOG" 2>/dev/null || echo "无日志"; }

# watch — 常驻自检（在你自己的终端跑，不受 AI 沙箱限制）
# 每 10 秒扫一次 stream.log，发现致命错误/端口掉了就写带时间戳的告警到
# health.log；同类告警 60 秒内不重复刷屏。这样"自动抓错误"落到本机。
do_watch() {
  local interval="${1:-10}" last="" now msg
  local HL="$RUN/health.log"
  echo "[watch] 每 ${interval}s 自检一次，告警写入: $HL" >&2
  while true; do
    now=$(date +%s)
    msg=""
    if ! listening "$PORT" || ! listening "$APORT"; then
      msg="端口异常: video(:${PORT})=$([ listening "$PORT" ] && echo up || echo DOWN) audio(:${APORT})=$([ listening "$APORT" ] && echo up || echo DOWN)"
    else
      local fatal
      fatal=$(grep -aE 'ffmpeg not found|Address already in use|Invalid data found|Connection refused|Unable to open|Unknown input|Error opening input|No such file|Permission denied|protocol not found' "$LOG" 2>/dev/null | tail -1)
      [ -n "$fatal" ] && msg="日志错误: $fatal"
    fi
    if [ -n "$msg" ] && [ "$msg" != "$last" ]; then
      echo "[$(date '+%F %T')] $msg" >> "$HL"
      echo "[$(date '+%T')] 告警: $msg" >&2
      last="$msg"
    elif [ -z "$msg" ]; then
      last=""
    fi
    sleep "$interval"
  done
}

do_url() {
  if [ $# -ge 1 ] && [ -n "${1:-}" ]; then
    echo "$1" > "$URLF"; echo "默认源已设为: $1"
  else
    echo "当前默认源: $(cur_url)"
  fi
}

case "${1:-}" in
  start)  do_start "${2:-}" ;;
  stop)   do_stop ;;
  status) do_status ;;
  check)  do_check ;;
  log)    do_log "${2:-40}" ;;
  url)    do_url "${2:-}" ;;
  watch)  do_watch "${2:-10}" ;;
  health) cat "$RUN/health.log" 2>/dev/null || echo "无告警记录" ;;
  *) echo "用法: $0 {start [URL]|stop|status|check|log [N]|url [URL]|watch [秒]|health}"; exit 1 ;;
esac
