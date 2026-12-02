@echo off
chcp 65001 >nul
cd /d "%~dp0"
echo 正在启动全网搜索服务...
echo 代理端口：127.0.0.1:7890（请确保飞机已开启）
echo 网页地址：http://127.0.0.1:8765
echo 按 Ctrl+C 停止服务
echo.
start "" http://127.0.0.1:8765
where python >nul 2>nul
if %errorlevel%==0 (
  python server.py
) else (
  py -3 server.py
)
pause
