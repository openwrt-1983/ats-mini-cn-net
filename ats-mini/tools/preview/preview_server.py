#!/usr/bin/env python3
# 搜索页布局预览服务器（独立运行，不依赖任何 AI 会话/进程）。
#
# 用法（自己运行，自己停）：
#   python3 ats-mini/tools/preview/preview_server.py          # 默认 8765 端口
#   python3 ats-mini/tools/preview/preview_server.py 9000     # 自定义端口
#   浏览器打开 http://<本机IP>:<端口>/search_layout.svg
#   Ctrl+C 停止。
#
# 工作方式：每次请求 /search_layout.svg 前自动重跑 render_search.py
# （从 Menu.cpp 现读常量），所以改完 Menu.cpp 布局后浏览器一刷新就是新布局，
# 不用手动重新生成。服务器独立于任何 AI 会话，关掉终端/会话都照跑。
import http.server, socketserver, subprocess, os, sys, threading

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
RENDER = os.path.join(ROOT, 'ats-mini', 'tools', 'preview', 'render_search.py')
TEMP = os.path.join(ROOT, 'ats-mini', 'tools', 'preview')   # SVG 输出/服务都在源码目录 tools/preview/

class Handler(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header('Cache-Control', 'no-store, must-revalidate')   # 防缓存旧图
        super().end_headers()

    def do_GET(self):
        if self.path.startswith('/search_layout.svg'):
            # 每次请求都重新生成（刷新即最新）
            try:
                subprocess.run([sys.executable, RENDER], check=True,
                              capture_output=True, timeout=30)
            except Exception:
                pass
        return super().do_GET()
    def log_message(self, fmt, *args):
        pass   # 安静模式，不刷访问日志

def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    os.makedirs(TEMP, exist_ok=True)
    # 首次生成一次，保证启动即可访问
    try:
        subprocess.run([sys.executable, RENDER], check=True, capture_output=True, timeout=30)
    except Exception:
        pass
    socketserver.TCPServer.allow_reuse_address = True
    os.chdir(TEMP)   # 从 .temp 目录服务（search_layout.svg 在这里）
    with socketserver.TCPServer(('0.0.0.0', port), Handler) as httpd:
        print(f'预览服务器已启动：http://<本机IP>:{port}/search_layout.svg  （Ctrl+C 停止）')
        httpd.serve_forever()

if __name__ == '__main__':
    main()
