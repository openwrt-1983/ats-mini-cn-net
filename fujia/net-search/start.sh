#!/bin/bash
# 一键启动全网搜索服务（走本机飞机代理）
cd "$(dirname "$0")" || exit 1
PY=/home/mima1234/.workbuddy/binaries/python/versions/3.13.12/bin/python3
[ -x "$PY" ] || PY=python3

echo "正在启动全网搜索服务…"
echo "代理端口：127.0.0.1:7890（请确保飞机已开启）"
echo "网页地址：http://127.0.0.1:8765"
echo "按 Ctrl+C 停止服务"
echo ""

# 尽量打开浏览器（有则用，没有不影响）
if command -v xdg-open >/dev/null 2>&1; then
  (sleep 1; xdg-open http://127.0.0.1:8765 >/dev/null 2>&1) &
fi

exec "$PY" server.py
