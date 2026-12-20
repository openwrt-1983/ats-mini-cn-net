#!/usr/bin/env bash
# 一键把网络电视推流装成 systemd 服务（开机自启 + 崩溃自恢复）。
# 用法：在你自己的终端跑  sudo bash install-stream-service.sh
# 装完后推流归系统管理，不再随 AI 会话/工具调用被冻结，随时测都在。
set -e

D=/mnt/sdb1/esp32/ats-mini-cn-net/tools
SVC=/etc/systemd/system/ats-mini-iptv.service

if [ "$(id -u)" -ne 0 ]; then
  echo "请用 sudo 运行：sudo bash $0" >&2
  exit 1
fi

echo "==> 1/6 清掉旧的临时推流残留（管家循环 + ffmpeg + 占端口进程）"
pkill -9 -f 'iptv[-]channels.sh' 2>/dev/null || true
pkill -9 -f 'iptv[-]stream.sh' 2>/dev/null || true
pkill -9 -f 'ffmpeg.*808[0-9]' 2>/dev/null || true
for p in 8080 8081 8082 8083 8084 8085 8086 8087; do fuser -k ${p}/tcp 2>/dev/null || true; done
sleep 1

echo "==> 2/6 修日志目录属主（服务以 mima1234 运行，要能写 .stream）"
chown -R mima1234:mima1234 "$D/.stream"

echo "==> 3/6 安装服务文件"
cp "$D/ats-mini-iptv.service" "$SVC"
chmod 644 "$SVC"

echo "==> 4/6 重载 systemd + 开机自启 + 立即启动"
systemctl daemon-reload
systemctl enable ats-mini-iptv.service
systemctl restart ats-mini-iptv.service

echo "==> 5/6 等 12 秒让 ffmpeg 拉源并监听"
sleep 12

echo "==> 6/6 验证"
systemctl is-active ats-mini-iptv.service && echo "  服务状态: active" || echo "  服务状态: 异常（看下方 journal）"
echo "--- 监听端口（每个频道视频P/音频P+1）---"
ss -ltn | grep -E ':808[0-9]' || echo "  !! 无端口监听"
echo "--- 首频道音频 Content-Type（应 audio/mpeg）---"
timeout 4 curl -s -D - -o /dev/null --max-time 2 http://127.0.0.1:8081/audio 2>/dev/null | grep -i 'content-type' | head -1 || echo "  (音频暂未就绪)"
echo "--- 首频道视频能否读到数据 ---"
timeout 5 curl -s --noproxy '*' http://127.0.0.1:8080/video --max-time 4 -o /dev/null -w "  收到 %{size_download} 字节\n" 2>/dev/null || true
echo "--- 服务日志尾部 ---"
journalctl -u ats-mini-iptv.service -n 8 --no-pager 2>/dev/null | tail -8 || true

echo
echo "完成。以后推流常驻，板子随时测都在；查看状态：systemctl status ats-mini-iptv"
echo "停止服务：sudo systemctl stop ats-mini-iptv ；卸载： sudo systemctl disable --now ats-mini-iptv && sudo rm $SVC"
