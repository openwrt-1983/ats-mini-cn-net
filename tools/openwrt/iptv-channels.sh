#!/bin/sh
# ============================================================================
# ATS-Mini 网络电视 —— 多频道推流管家（OpenWrt / busybox ash 版）
# ============================================================================
# 读同目录 iptv-channels.cfg，每行「频道名|源URL|基础端口」，为每个频道起一个
# iptv-channel.sh。本脚本由 procd 托管：前台 wait，收到 TERM 时清理所有子进程。
# 只用 POSIX sh 语法，无 bash 数组。
# ============================================================================

DIR="$(cd "$(dirname "$0")" && pwd)"
CFG="${1:-$DIR/iptv-channels.cfg}"
CH="$DIR/iptv-channel.sh"
LOGD="$DIR/.stream"
mkdir -p "$LOGD"

log() { echo "[$(date +%H:%M:%S)] $*" >&2; }

[ -f "$CFG" ] || { log "找不到频道表: $CFG"; exit 1; }

PIDS=""
cleanup() {
  log "停止所有频道推流"
  for p in $PIDS; do kill "$p" 2>/dev/null; done
  wait 2>/dev/null
  exit 0
}
trap cleanup INT TERM

# 每个频道一个守护子 shell，崩了 1 秒重来。
run_chan() {
  local name="$1" src="$2" port="$3"
  while true; do
    log "起播 [$name] 视频:${port} 音频:$((port + 1))"
    "$CH" "$src" "$port" >>"$LOGD/channel-${port}.log" 2>&1
    log "频道 [$name] 中断，1s 后重启"
    sleep 1
  done
}

COUNT=0
while IFS='|' read -r name src port; do
  # 去注释/空行/首尾空格
  case "$name" in ''|\#*) continue;; esac
  name="$(echo "$name" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
  src="$(echo "$src" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
  port="$(echo "$port" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
  case "$port" in ''|*[!0-9]*) log "跳过无效行: $name|$src|$port"; continue;; esac
  [ -n "$src" ] || continue
  run_chan "$name" "$src" "$port" &
  PIDS="$PIDS $!"
  COUNT=$((COUNT + 1))
done < "$CFG"

log "已启动 $COUNT 个频道，前台等待（procd 托管）"
wait
