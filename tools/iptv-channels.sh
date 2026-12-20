#!/usr/bin/env bash
# 网络电视多频道推流管家：读 iptv-channels.cfg，为每个频道起一路 iptv-stream.sh。
# 每个频道独占一对端口（视频 P、音频 P+1），互不冲突；任一进程退出会被立即拉起。
# 设计给 systemd 托管（前台运行、收到 TERM 时清理所有子进程）。
set -uo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
CFG="${1:-$DIR/iptv-channels.cfg}"
STREAM="$DIR/iptv-stream.sh"
LOGD="$DIR/.stream"
mkdir -p "$LOGD"

log() { echo "[$(date +%H:%M:%S)] $*" >&2; }

# 读配置，跳过注释/空行；行格式: 名称|源URL|基础端口
mapfile -t LINES < <(grep -vE '^\s*(#|$)' "$CFG" 2>/dev/null || true)
if [ ${#LINES[@]} -eq 0 ]; then
  log "频道表为空: $CFG（将不推任何流）"
fi

PIDS=()
stop_all() {
  log "停止所有频道推流..."
  for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null || true; done
  # 兜底：杀掉本管家起的所有 iptv-stream 子进程
  pkill -P $$ 2>/dev/null || true
  wait 2>/dev/null || true
}
trap stop_all INT TERM EXIT

# 每个频道一个守护子 shell：进程退出 1s 后重启，永不让某频道永久掉线。
run_channel() {
  local name="$1" src="$2" port="$3"
  while true; do
    log "启动频道 [$name] 视频:${port} 音频:$((port+1))"
    "$STREAM" -u "$src" -p "$port" >>"$LOGD/channel-${port}.log" 2>&1
    log "频道 [$name] 中断，1s 后重启"
    sleep 1
  done
}

for line in "${LINES[@]}"; do
  IFS='|' read -r name src port <<<"$line"
  name="$(echo "$name" | xargs)"; src="$(echo "$src" | xargs)"; port="$(echo "$port" | xargs)"
  if [ -z "$name" ] || [ -z "$src" ] || ! [[ "$port" =~ ^[0-9]+$ ]]; then
    log "跳过无效行: $line"
    continue
  fi
  run_channel "$name" "$src" "$port" &
  PIDS+=($!)
done

log "已启动 ${#PIDS[@]} 个频道，等待中..."
wait
