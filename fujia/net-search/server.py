#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
全网搜索本地服务 —— 所有出站请求走本机「飞机」代理 (127.0.0.1:7890)
提供:
  GET /api/search?q=关键词&engine=bing|baidu&type=web|blog
      -> 全网搜索，返回 [{title, url, snippet, source}]
  GET /api/radio?q=关键词&limit=30
      -> Radio Browser 全球电台（5万+台），返回 [{title, url, country, tags, codec}]
  GET /api/health
      -> 服务与代理状态
零第三方依赖，仅用 Python 标准库。
"""
import http.server
import socketserver
import urllib.request
import urllib.parse
import urllib.error
import ssl
import json
import re
import html
import sys
import threading

PORT = 8765
PROXY = "http://127.0.0.1:7890"   # 飞机的 HTTP/混合端口
UA = ("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/124.0 Safari/537.36")

_ctx = ssl.create_default_context()
_ctx.check_hostname = False
_ctx.verify_mode = ssl.CERT_NONE
_opener = urllib.request.build_opener(
    urllib.request.ProxyHandler({"http": PROXY, "https": PROXY}),
    urllib.request.HTTPSHandler(context=_ctx),
)
_opener.addheaders = [("User-Agent", UA), ("Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8")]


def fetch(url, timeout=15):
    """走飞机抓取 URL，返回 (text, final_url)。"""
    req = urllib.request.Request(url)
    with _opener.open(req, timeout=timeout) as r:
        raw = r.read()
        charset = r.headers.get_content_charset() or "utf-8"
        try:
            text = raw.decode(charset, "replace")
        except LookupError:
            text = raw.decode("utf-8", "replace")
        return text, r.geturl()


def strip_tags(s):
    s = re.sub(r"<script.*?</script>", " ", s, flags=re.S | re.I)
    s = re.sub(r"<style.*?</style>", " ", s, flags=re.S | re.I)
    s = re.sub(r"<[^>]+>", " ", s)
    s = html.unescape(s)
    s = re.sub(r"\s+", " ", s).strip()
    return s


def parse_bing(page):
    """Bing: <li class="b_algo"> ... <h2><a href="URL">标题</a></h2> ... <p>摘要</p>"""
    out = []
    for block in re.split(r'<li class="b_algo', page)[1:]:
        h2 = re.search(r'<h2[^>]*>\s*<a[^>]*href="([^"]+)"[^>]*>(.*?)</a>', block, flags=re.S | re.I)
        if not h2:
            h2 = re.search(r'<h2[^>]*>(.*?)</h2>', block, flags=re.S | re.I)
            if not h2:
                continue
            a = re.search(r'href="([^"]+)"', h2.group(1), flags=re.I)
            title = strip_tags(h2.group(1))
            if not a or not title:
                continue
            href = html.unescape(a.group(1))
        else:
            href = html.unescape(h2.group(1))
            title = strip_tags(h2.group(2))
        p = re.search(r'<p[^>]*>(.*?)</p>', block, flags=re.S | re.I)
        snippet = strip_tags(p.group(1))[:200] if p else ""
        if title:
            out.append({"title": title, "url": href, "snippet": snippet, "source": "Bing"})
    return out


def parse_baidu(page):
    """百度: <h3 class="t"><a href="URL">标题</a></h3>"""
    out = []
    for m in re.finditer(r'<h3[^>]*>.*?<a[^>]*href="([^"]+)"[^>]*>(.*?)</a>', page, flags=re.S | re.I):
        href = html.unescape(m.group(1))
        title = strip_tags(m.group(2))
        if title.startswith("http"):
            continue
        if href.startswith("/"):
            href = "https://www.baidu.com" + href
        if title:
            out.append({"title": title, "url": href, "snippet": "", "source": "百度"})
    return out


def search_web(q, engine="bing", kind="web", limit=20):
    engine = engine if engine in ("bing", "baidu") else "bing"
    query = q
    if kind == "blog":
        query = q + " blog 技术博客"
    encoded = urllib.parse.quote(query)
    if engine == "baidu":
        url = "https://www.baidu.com/s?wd=" + encoded
    else:
        url = "https://www.bing.com/search?q=" + encoded + "&setlang=zh-cn"
    try:
        page, _ = fetch(url)
        items = parse_bing(page) if engine == "bing" else parse_baidu(page)
    except Exception:
        # 主引擎失败则切备用
        alt = "https://www.baidu.com/s?wd=" + encoded if engine == "bing" else "https://www.bing.com/search?q=" + encoded + "&setlang=zh-cn"
        page, _ = fetch(alt)
        items = parse_baidu(page) if "baidu" in alt else parse_bing(page)
    # 去重 + 清洗
    seen, clean = set(), []
    for it in items:
        u = it.get("url", "")
        if not u.startswith("http") or u in seen:
            continue
        seen.add(u)
        clean.append(it)
        if len(clean) >= limit:
            break
    return clean


def search_radio(q, limit=30):
    q = (q or "").strip()
    base = "https://de1.api.radio-browser.info/json/stations/search"
    params = {"hidebroken": "true", "order": "clickcount", "reverse": "true", "limit": str(limit)}
    if q:
        params["name"] = q
    else:
        params["countrycode"] = "CN"
    url = base + "?" + urllib.parse.urlencode(params)
    raw, _ = fetch(url, timeout=20)
    data = json.loads(raw)
    out = []
    for s in data:
        stream = s.get("url_resolved") or s.get("url") or ""
        if not stream.startswith("http"):
            continue
        out.append({
            "title": (s.get("name") or "").strip(),
            "url": stream,
            "country": s.get("country") or "",
            "tags": (s.get("tags") or "")[:80],
            "codec": s.get("codec") or "",
            "homepage": s.get("homepage") or "",
            "source": "Radio Browser",
        })
    return out


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        sys.stderr.write("[%s] %s\n" % (self.log_date_time_string(), fmt % args))

    def _send(self, obj, code=200):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        qs = urllib.parse.parse_qs(parsed.query)
        def g(key, default=""):
            return qs.get(key, [default])[0]
        try:
            if parsed.path == "/api/health":
                return self._send({"ok": True, "proxy": PROXY, "port": PORT})
            if parsed.path == "/api/search":
                q = g("q").strip()
                if not q:
                    return self._send({"error": "请输入关键词", "items": []}, 400)
                items = search_web(q, g("engine", "bing"), g("type", "web"))
                return self._send({"q": q, "engine": g("engine", "bing"), "count": len(items), "items": items})
            if parsed.path == "/api/radio":
                q = g("q").strip()
                items = search_radio(q, int(g("limit", "30")))
                return self._send({"q": q, "count": len(items), "items": items})
            if parsed.path == "/":
                self.send_response(302)
                self.send_header("Location", "/index.html")
                self.end_headers()
                return
        except Exception as e:
            return self._send({"error": "%s: %s" % (type(e).__name__, e), "items": []}, 500)
        # 静态文件：/index.html 等
        import os
        name = parsed.path.lstrip("/") or "index.html"
        safe = os.path.basename(name)
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), safe)
        if os.path.isfile(path):
            with open(path, "rb") as f:
                body = f.read()
            ctype = "text/html; charset=utf-8" if safe.endswith(".html") else "application/octet-stream"
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_response(404)
        self.end_headers()


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if __name__ == "__main__":
    print("=" * 56)
    print("  全网搜索本地服务已启动")
    print("  代理: %s  (飞机)" % PROXY)
    print("  网页: http://127.0.0.1:%d" % PORT)
    print("  按 Ctrl+C 停止")
    print("=" * 56)
    Server(("127.0.0.1", PORT), Handler).serve_forever()
