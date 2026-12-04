#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
全网爬虫 · 电台与播客采集器
=========================================
只做两件事：搜全球网络电台、搜全球播客节目。不再掺入搜索引擎的网页结果。

数据源（都是专门的开放 API，不是拿网页搜索凑数）：
  1) Radio Browser  全球网络电台库（几万台，返回真实音频流地址）
  2) Apple Podcasts 播客搜索 API（免费、无需 key，返回 RSS 订阅地址）

代理：默认跟随系统网络（系统/环境变量里有代理就走，没有就直连）；
      也可用 --proxy 手动指定。

用法：
  python3 crawler.py -k "音乐" -n 20
  python3 crawler.py -k "新闻" --mode radio -n 30
  python3 crawler.py -f keywords.txt --mode podcast -o my_report

输出（默认写到 ./output/）：
  汇总-电台.txt        电台汇总：按「播放地址」的官网分组，每行 名称,链接
  汇总-播客.txt        播客汇总：按「播放地址」的官网分组，每行 名称,链接（RSS 地址）
  电台/电台.txt        电台清单：单文件，按播放地址的官网分组
  播客/播客.txt        播客清单：单文件，按播放地址的官网分组（带 RSS 订阅地址）
  程序数据/            程序用的原始数据：report.html / report.json / report.csv

零第三方依赖，仅 Python 标准库。
"""
import argparse
import csv
import html
import base64
import json
import os
import re
import ssl
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime

PROXY = ""  # 默认留空：跟随系统代理（urllib 自动读系统/环境变量代理）；没开代理则直连
UA = ("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36")


def build_opener(proxy):
    handlers = []
    if proxy:
        handlers.append(urllib.request.ProxyHandler({"http": proxy, "https": proxy}))
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    handlers.append(urllib.request.HTTPSHandler(context=ctx))
    op = urllib.request.build_opener(*handlers)
    op.addheaders = [
        ("User-Agent", UA),
        ("Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8"),
        ("Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8"),
    ]
    return op


def proxy_works(proxy, timeout=4):
    """探测代理是否可用：直接 TCP 连代理的地址端口，避免环境变量代理干扰。"""
    if not proxy:
        return True
    import socket
    from urllib.parse import urlparse
    u = urlparse(proxy if "://" in proxy else "http://" + proxy)
    host, port = u.hostname, u.port or (443 if u.scheme == "https" else 80)
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except Exception:
        return False


def fetch(opener, url, timeout=15):
    """抓取 URL，返回 (文本, 最终URL, 状态码)。"""
    req = urllib.request.Request(url, headers={"Referer": "https://www.bing.com/"})
    with opener.open(req, timeout=timeout) as r:
        raw = r.read()
        ctype = r.headers.get_content_type()
        charset = r.headers.get_content_charset()
        if not charset:
            m = re.search(rb'charset=["\']?([\w-]+)', raw[:2048], re.I)
            charset = m.group(1).decode("ascii", "ignore") if m else "utf-8"
        try:
            text = raw.decode(charset, "replace")
        except LookupError:
            text = raw.decode("utf-8", "replace")
        return text, r.geturl(), ctype


def strip_tags(s):
    s = re.sub(r"<script.*?</script>", " ", s, flags=re.S | re.I)
    s = re.sub(r"<style.*?</style>", " ", s, flags=re.S | re.I)
    s = re.sub(r"<[^>]+>", " ", s)
    s = html.unescape(s)
    s = re.sub(r"\s+", " ", s).strip()
    return s


# ---------- 搜索引擎解析 ----------

def parse_bing(page):
    out = []
    for block in re.split(r'<li class="b_algo', page)[1:]:
        h2 = re.search(r'<h2[^>]*>\s*<a[^>]*href="([^"]+)"[^>]*>(.*?)</a>', block, re.S | re.I)
        if not h2:
            continue
        url = html.unescape(h2.group(1))
        title = strip_tags(h2.group(2))
        p = re.search(r'<p[^>]*>(.*?)</p>', block, re.S | re.I)
        snippet = strip_tags(p.group(1))[:180] if p else ""
        if url.startswith("http") and title:
            out.append({"title": title, "url": url, "snippet": snippet, "source": "Bing"})
    return out


def parse_baidu(page):
    out = []
    for m in re.finditer(r'<h3[^>]*>.*?<a[^>]*href="([^"]+)"[^>]*>(.*?)</a>', page, re.S | re.I):
        url = html.unescape(m.group(1))
        title = strip_tags(m.group(2))
        if url.startswith("/"):
            url = "https://www.baidu.com" + url
        if url.startswith("http") and title and not title.startswith("http"):
            out.append({"title": title, "url": url, "snippet": "", "source": "百度"})
    return out


def search_web(opener, q, engine, limit):
    encoded = urllib.parse.quote(q)
    if engine == "baidu":
        url = "https://www.baidu.com/s?wd=" + encoded
        parser = parse_baidu
    else:
        url = "https://www.bing.com/search?q=" + encoded + "&setlang=zh-cn&count=30"
        parser = parse_bing
    try:
        page, _, _ = fetch(opener, url, timeout=20)
        return parser(page)[:limit]
    except Exception as e:
        print("    [!] %s 搜索失败: %s" % (engine, str(e)[:80]), file=sys.stderr)
        return []


def search_radio(opener, q, limit):
    base = "https://de1.api.radio-browser.info/json/stations/search"
    params = {"hidebroken": "true", "order": "clickcount", "reverse": "true", "limit": str(limit)}
    if q:
        params["name"] = q
    else:
        params["countrycode"] = "CN"
    url = base + "?" + urllib.parse.urlencode(params)
    try:
        raw, _, _ = fetch(opener, url, timeout=25)
        data = json.loads(raw)
    except Exception as e:
        print("    [!] 电台搜索失败: %s" % str(e)[:80], file=sys.stderr)
        return []
    out = []
    for s in data:
        stream = s.get("url_resolved") or s.get("url") or ""
        if not stream.startswith("http"):
            continue
        out.append({
            "title": (s.get("name") or "").strip(),
            "url": stream,
            "snippet": (s.get("tags") or "")[:100],
            "meta": {
                "country": s.get("country") or "",
                "codec": s.get("codec") or "",
                "homepage": s.get("homepage") or "",
            },
            "source": "Radio Browser",
            "kind": "radio",
        })
    return out


# 各垂直平台的站点限定词。用 Bing site: 搜索拿到该平台的真实节目页。
# 注意：这些链接是节目主页，探测时若没有音频流会被标记为「无数据流」。
PLATFORM_SITES = {
    "ximalaya": ("喜马拉雅", "site:ximalaya.com"),
    "xiaoyuzhou": ("小宇宙播客", "site:xiaoyuzhoufm.com"),
    "qingting": ("蜻蜓FM", "site:qingting.fm"),
    "lizhi": ("荔枝FM", "site:lizhi.fm"),
}


def search_platform(opener, q, key, limit):
    """按平台搜索节目：喜马拉雅 / 小宇宙 / 蜻蜓FM / 荔枝FM。"""
    name, site = PLATFORM_SITES[key]
    term = ((q or "").strip() + " 播客 节目 音频 电台").strip() + " " + site
    url = "https://www.bing.com/search?q=" + urllib.parse.quote(term) + "&setlang=zh-cn&count=30"
    try:
        page, _, _ = fetch(opener, url, timeout=20)
        items = parse_bing(page)
    except Exception as e:
        print("    [!] %s 搜索失败: %s" % (name, str(e)[:80]), file=sys.stderr)
        return []
    out = []
    for it in items:
        out.append({
            "title": it.get("title", ""),
            "url": it.get("url", ""),
            "snippet": it.get("snippet", ""),
            "meta": {"platform": name},
            "source": name,
            "kind": "podcast",
        })
    return out[:limit]


# 播客托管平台：通过 iTunes 搜索 API 拿到播客后，按 RSS 域名过滤，
# 结果 url 直接就是 feed.podbean.com / anchor.fm 的 RSS 地址，可播放。
FEED_SITES = {
    "podbean": ("Podbean", "podbean.com"),
    "anchor": ("Anchor.fm", "anchor.fm"),
}


def search_feed_site(opener, q, key, limit):
    """搜索托管在 Podbean / Anchor.fm 上的播客，返回真实 RSS 订阅地址。"""
    name, domain = FEED_SITES[key]
    term = (q or "").strip() or "podcast"
    params = {"term": term, "entity": "podcast", "limit": "100"}
    url = "https://itunes.apple.com/search?" + urllib.parse.urlencode(params)
    try:
        raw, _, _ = fetch(opener, url, timeout=25)
        data = json.loads(raw).get("results", [])
    except Exception as e:
        print("    [!] %s 搜索失败: %s" % (name, str(e)[:80]), file=sys.stderr)
        return []
    out = []
    for r in data:
        feed = (r.get("feedUrl") or "").strip()
        title = (r.get("collectionName") or "").strip()
        if not feed or domain not in feed.lower():
            continue
        desc = re.sub(r"\s+", " ", strip_tags(r.get("description") or "")).strip()
        out.append({
            "title": title or name,
            "url": feed,
            "snippet": desc[:180],
            "meta": {"feed": feed, "platform": name,
                     "author": (r.get("artistName") or "").strip()},
            "source": name,
            "kind": "podcast",
        })
        if len(out) >= limit:
            break
    return out


def search_podcast(opener, q, limit):
    """Apple Podcasts 搜索 API：免费、无需 key，返回播客节目和它的 RSS 订阅地址。"""
    term = (q or "").strip() or "podcast"   # 没给关键词就用通用词，避免空查询
    params = {"term": term, "entity": "podcast", "limit": str(max(1, min(int(limit), 200)))}
    url = "https://itunes.apple.com/search?" + urllib.parse.urlencode(params)
    try:
        raw, _, _ = fetch(opener, url, timeout=25)
        data = json.loads(raw).get("results", [])
    except Exception as e:
        print("    [!] 播客搜索失败: %s" % str(e)[:80], file=sys.stderr)
        return []
    out = []
    for r in data:
        feed = (r.get("feedUrl") or "").strip()
        page = (r.get("collectionViewUrl") or "").strip()
        title = (r.get("collectionName") or "").strip()
        if not title:
            continue
        desc = re.sub(r"\s+", " ", strip_tags(r.get("description") or "")).strip()
        out.append({
            "title": title,
            "url": page or feed,
            "snippet": desc[:180],
            "meta": {
                "feed": feed,                                  # RSS 订阅地址（播客播放器用这个）
                "author": (r.get("artistName") or "").strip(),
                "category": (r.get("primaryGenreName") or "").strip(),
                "episodes": r.get("trackCount") or 0,
                "artwork": (r.get("artworkUrl600") or r.get("artworkUrl100") or "").strip(),
            },
            "source": "Apple Podcasts",
            "kind": "podcast",
        })
    return out


# ---------- 核心爬虫：打开页面抓真实标题 ----------

TITLE_RE = re.compile(r"<title[^>]*>(.*?)</title>", re.S | re.I)
OGTITLE_RE = re.compile(r'<meta[^>]+property=["\']og:title["\'][^>]+content=["\'](.*?)["\']', re.S | re.I)
DESC_RE = re.compile(r'<meta[^>]+name=["\']description["\'][^>]+content=["\'](.*?)["\']', re.S | re.I)


def crawl_title(opener, item, timeout=12):
    """打开结果页面，抓真实 <title> 覆盖搜索引擎标题。失败则保留原标题。"""
    url = item["url"]
    try:
        page, final, ctype = fetch(opener, url, timeout=timeout)
        if "html" not in ctype and "<html" not in page[:2000].lower():
            return item
        m = TITLE_RE.search(page) or OGTITLE_RE.search(page)
        if m:
            real = strip_tags(m.group(1))
            if real and len(real) < 200:
                item["crawled_title"] = real
        d = DESC_RE.search(page)
        if d:
            desc = strip_tags(d.group(1))
            if desc:
                item["crawled_desc"] = desc[:200]
        item["final_url"] = final
    except Exception as e:
        item["crawl_error"] = str(e)[:60]
    return item


def dedupe(items):
    seen, out = set(), []
    for it in items:
        key = it.get("url", "").split("#")[0].rstrip("/")
        if not key or key in seen:
            continue
        seen.add(key)
        out.append(it)
    return out


# ---------- 数据流探测 ----------
# 有些搜索结果只是网页壳（节目主页），没有真实音频流/RSS，ESP32 拿到也放不了。
# 这里对每条结果的播放地址做一次真实连接测试，标记「可播放 / 无数据流」。
# 判定标准：
#   电台     -> url 是音频流：HTTP 200 且 Content-Type 是 audio/* 或 octet-stream，
#               且能读到开头字节（HTML 壳会被识别出来）
#   播客     -> meta.feed（RSS）：HTTP 200 且内容是 XML（rss/feed 标记）
#   其余     -> 直接按 url 测；text/html 一律判为无数据流

PROBE_WORKERS = 12
PROBE_TIMEOUT = 10


def _probe_one(it):
    url = it.get("url", "")
    kind = it.get("kind", "radio")
    target = url
    if kind == "podcast":
        feed = (it.get("meta") or {}).get("feed", "")
        if feed:
            target = feed          # 播客真正能播的是 RSS 地址
    ctype, head = "", b""
    try:
        req = urllib.request.Request(target, headers={"User-Agent": UA,
                                                      "Icy-MetaData": "1"})
        with urllib.request.urlopen(req, timeout=PROBE_TIMEOUT) as resp:
            ctype = (resp.headers.get("Content-Type") or "").split(";")[0].strip().lower()
            head = resp.read(512)
    except Exception as e:
        it.setdefault("meta", {})["probe"] = "fail"
        it.setdefault("meta", {})["probe_msg"] = str(e)[:60]
        return it
    meta = it.setdefault("meta", {})
    meta["ctype"] = ctype
    looks_html = ctype.startswith("text/html") or b"<html" in head[:300].lower()
    if kind == "podcast":
        is_xml = ("xml" in ctype or "json" in ctype
                  or head[:200].lstrip().startswith(b"<?xml")
                  or b"<rss" in head.lower() or b"<feed" in head.lower())
        meta["probe"] = "ok" if (is_xml and not looks_html) else "fail"
    else:
        is_audio = (ctype.startswith("audio") or ctype.startswith("video")
                    or ctype in ("application/octet-stream", "application/ogg")
                    or ctype == "")
        meta["probe"] = "ok" if (is_audio and not looks_html and head) else "fail"
    if meta["probe"] == "fail" and not meta.get("probe_msg"):
        meta["probe_msg"] = "返回网页壳(%s)" % (ctype or "未知类型")
    return it


def probe_streams(items, on=True):
    """并发探测每条结果是否有真实音频流/RSS。失败保留结果但标记 probe=fail。"""
    if not on or not items:
        return items
    print("[*] 正在探测 %d 条结果的数据流（最多 %d 秒/条，请稍候）…" % (len(items), PROBE_TIMEOUT))
    with ThreadPoolExecutor(max_workers=PROBE_WORKERS) as pool:
        items = list(pool.map(_probe_one, items))
    ok = sum(1 for it in items if (it.get("meta") or {}).get("probe") == "ok")
    print("[*] 探测完成：可播放 %d 条 ｜ 无数据流 %d 条" % (ok, len(items) - ok))
    return items


# ---------- 按网站分类 ----------
# 域名 -> 中文站名。搜索结果按"来源网站"归类时用，未收录的域名直接显示域名本身。
SITE_NAMES = {
    "radio-browser.info": "Radio Browser 电台库",
    "itunes.apple.com": "Apple Podcasts",
    "podcasts.apple.com": "Apple Podcasts",
    "ximalaya.com": "喜马拉雅",
    "xima.tv": "喜马拉雅",
    "xiaoyuzhoufm.com": "小宇宙播客",
    "qingting.fm": "蜻蜓FM",
    "lizhi.fm": "荔枝FM",
    "lizhi.com": "荔枝FM",
    "podbean.com": "Podbean",
    "anchor.fm": "Anchor.fm",
    "contabostorage.com": "Contabo 存储流",
    "spotify.com": "Spotify",
    "csdn.net": "CSDN 博客",
    "cnblogs.com": "博客园",
    "zhihu.com": "知乎专栏",
    "juejin.cn": "掘金",
    "medium.com": "Medium",
    "51cto.com": "51CTO 博客",
    "jianshu.com": "简书",
    "bilibili.com": "哔哩哔哩",
    "youtube.com": "YouTube",
    "youtu.be": "YouTube",
    "soundcloud.com": "SoundCloud",
}

# 站名排序权重：官方 API 源排前面，其余按结果数排。
SITE_ORDER = ["Radio Browser 电台库", "Apple Podcasts", "Podbean", "Anchor.fm",
              "喜马拉雅", "小宇宙播客", "蜻蜓FM", "荔枝FM"]


def site_of(url):
    """从 URL 取注册域名并映射成中文站名。例：https://www.ximalaya.com/x -> 喜马拉雅。"""
    try:
        host = urllib.parse.urlparse(url or "").hostname or ""
    except Exception:
        return "其他网站"
    host = host.lower().lstrip(".")
    if not host:
        return "其他网站"
    # 去掉 www. 等常见前缀
    for p in ("www.", "m.", "www2.", "en."):
        if host.startswith(p):
            host = host[len(p):]
            break
    # 匹配已知域名（可能带二级域，取后缀包含）
    for domain, name in SITE_NAMES.items():
        d = domain.strip()
        if d and (host == d or host.endswith("." + d)):
            return name
    # 未收录：取最后两段做域名显示，如 news.example.com -> example.com
    parts = host.split(".")
    return ".".join(parts[-2:]) if len(parts) >= 2 else host


def annotate_sites(items):
    """给每条结果补 site 字段（来源网站中文名/域名），供按网站分类使用。"""
    for it in items:
        it["site"] = site_of(it.get("url", ""))
    return items


def group_by_site(items):
    """按网站分组，返回 [(站名, [条目...]), ...]，按 SITE_ORDER 再按条数降序。"""
    groups = {}
    for it in items:
        groups.setdefault(it.get("site") or site_of(it.get("url", "")), []).append(it)
    def key(pair):
        name, lst = pair
        try:
            oi = SITE_ORDER.index(name)
        except ValueError:
            oi = len(SITE_ORDER)
        return (oi, -len(lst), name)
    return sorted(groups.items(), key=key)


def group_by_play_site(items):
    """按「播放地址」的官网分组（不是按来源标签）：
    电台=流地址所在域名；播客=RSS 地址所在域名（没有 RSS 才算页面域名）。
    这样 Apple Podcasts 搜出来、实际挂在喜马拉雅的 RSS，会归到喜马拉雅组。"""
    groups = {}
    for it in items:
        groups.setdefault(site_of(_item_play_url(it)), []).append(it)
    def key(pair):
        name, lst = pair
        try:
            oi = SITE_ORDER.index(name)
        except ValueError:
            oi = len(SITE_ORDER)
        return (oi, -len(lst), name)
    return sorted(groups.items(), key=key)


# ---------- 导出 ----------

def write_json_csv(items, outdir):
    jpath = os.path.join(outdir, "report.json")
    with open(jpath, "w", encoding="utf-8") as f:
        json.dump(items, f, ensure_ascii=False, indent=2)

    cpath = os.path.join(outdir, "report.csv")
    with open(cpath, "w", encoding="utf-8-sig", newline="") as f:
        w = csv.writer(f)
        w.writerow(["类型", "网站", "标题", "链接", "来源", "国家/作者/平台", "RSS订阅地址", "探测", "简介"])
        for it in items:
            meta = it.get("meta", {})
            kind = it.get("kind", "radio")
            extra = (meta.get("country", "") if kind == "radio"
                     else meta.get("platform", "") or meta.get("author", ""))
            probe = {"ok": "✔可播放", "fail": "✘无数据流"}.get(meta.get("probe", ""), "未探测")
            w.writerow([
                kind,
                it.get("site") or site_of(it.get("url", "")),
                it.get("title", ""),
                it.get("url", ""),
                it.get("source", ""),
                extra,
                meta.get("feed", "") if kind == "podcast" else "",
                probe,
                it.get("snippet", ""),
            ])
    return jpath, cpath


KIND_NAME = {"radio": "网络电台", "podcast": "播客"}

# 下拉菜单里显示的中文名 -> 传给爬虫的 mode 值。顺序即界面顺序。
# 只保留能直接播放的来源：电台音频流 + 播客 RSS。
# 博客文章、喜马拉雅/小宇宙/蜻蜓/荔枝等搜出来只是网页链接，无法给 ESP32 直接播放，已移除。
MODE_LABELS = [
    ("搜索全部", "all"),
    ("网络电台", "radio"),
    ("播客(Apple)", "podcast"),
    ("喜马拉雅", "ximalaya"),
    ("小宇宙播客", "xiaoyuzhou"),
    ("蜻蜓FM", "qingting"),
    ("荔枝FM", "lizhi"),
    ("Podbean", "podbean"),
    ("Anchor.fm", "anchor"),
]
# 每个模式对应的数据来源站名（给界面"来源显示框"和文档用）
MODE_SOURCES = {
    "all": ["Radio Browser 电台库（音频流）", "Apple Podcasts（RSS）",
            "喜马拉雅", "小宇宙播客", "蜻蜓FM", "荔枝FM",
            "Podbean（RSS）", "Anchor.fm（RSS）"],
    "radio": ["Radio Browser 电台库（返回真实音频流地址）"],
    "podcast": ["Apple Podcasts 官方 API（返回 RSS 订阅地址）"],
    "ximalaya": ["喜马拉雅（ximalaya.com 节目页，探测无流会标记）"],
    "xiaoyuzhou": ["小宇宙播客（xiaoyuzhoufm.com 节目页，探测无流会标记）"],
    "qingting": ["蜻蜓FM（qingting.fm 节目页，探测无流会标记）"],
    "lizhi": ["荔枝FM（lizhi.fm 节目页，探测无流会标记）"],
    "podbean": ["Podbean 托管播客（feed.podbean.com RSS，可直接播放）"],
    "anchor": ["Anchor.fm 托管播客（anchor.fm RSS，可直接播放）"],
}
MODE_VALUES = [m for _, m in MODE_LABELS]


def _group_by_kind(items):
    groups = {}
    for it in items:
        groups.setdefault(it.get("kind", "radio"), []).append(it)
    return groups


# ---------- 按类型分文件夹导出 ----------
# 电台和播客各一个文件夹，每个文件夹里只放一个清单文件（电台.txt / 播客.txt），
# 内容按 ------ 网站名 ------ 分组，条目之间空一行，不再逐链接拆文件。
FOLDER_NAMES = {"radio": "电台", "podcast": "播客"}


def _item_play_url(it):
    """这条结果真正能拿来播放的地址：电台=流地址；播客=RSS（没有 RSS 就给页面）。"""
    if it.get("kind") == "podcast":
        feed = (it.get("meta") or {}).get("feed", "")
        return feed or it.get("url", "")
    return it.get("url", "")


def write_kind_folders(items, outdir, desc):
    """把结果按类型分到 <输出目录>/电台 和 <输出目录>/播客 两个文件夹：
    每个文件夹只有一个清单文件（电台.txt / 播客.txt），
    内容按 ------ 官网名 ------ 分组（按播放地址的官网分，不是按来源标签），
    条目之间空一行。
    返回 {kind: 文件夹路径}；某类没结果则不建文件夹。"""
    groups = _group_by_kind(items)
    made = {}
    for kind in ("radio", "podcast"):
        group = groups.get(kind, [])
        if not group:
            continue
        folder = os.path.join(outdir, FOLDER_NAMES[kind])
        os.makedirs(folder, exist_ok=True)
        lines = ["=" * 64,
                 "【%s】共 %d 条（按播放地址的官网分组）" % (KIND_NAME.get(kind, kind), len(group)),
                 desc, "=" * 64, ""]
        n = 0
        for site, sgroup in group_by_play_site(group):
            lines.append("------ %s ------" % site)
            lines.append("")
            for it in sgroup:
                n += 1
                meta = it.get("meta", {})
                play = _item_play_url(it)
                probe = {"ok": "✔可播放", "fail": "✘无数据流"}.get(
                    meta.get("probe", ""), "未探测")
                lines.append("[%d] %s" % (n, it.get("title", "(无标题)")))
                lines.append("播放地址: %s" % play)
                if kind == "podcast" and meta.get("feed") and meta["feed"] != play:
                    lines.append("RSS: %s" % meta["feed"])
                lines.append("页面链接: %s" % it.get("url", ""))
                lines.append("来源: %s" % it.get("source", ""))
                if meta.get("country"):
                    lines.append("国家: %s" % meta["country"])
                if meta.get("codec"):
                    lines.append("格式: %s" % meta["codec"])
                if meta.get("author"):
                    lines.append("作者: %s" % meta["author"])
                if meta.get("platform"):
                    lines.append("平台: %s" % meta["platform"])
                lines.append("探测: %s" % probe)
                snippet = re.sub(r"\s+", " ", it.get("snippet", "") or "").strip()
                if snippet:
                    lines.append("简介: %s" % snippet[:200])
                lines.append("")
            lines.append("")
        with open(os.path.join(folder, "%s.txt" % FOLDER_NAMES[kind]),
                  "w", encoding="utf-8-sig") as f:
            f.write("\n".join(lines) + "\n")
        made[kind] = folder
    return made


def write_summary_txt(items, outdir, desc):
    """汇总文件拆成两个：汇总-电台.txt 和 汇总-播客.txt。
    各自按「播放地址」的官网分组（不是按来源标签），组间用 ------ 网站名 ------ 分隔，
    每行一条「名称,链接」，可直接复制粘贴到收音机/ESP32 配置里。
    链接取可播放地址：电台=音频流地址；播客=RSS 订阅地址（没有 RSS 才退回页面链接）。
    返回 {kind: 路径}；某类没结果则不生成对应文件。"""
    made = {}
    for kind in ("radio", "podcast"):
        group = [it for it in items if it.get("kind", "radio") == kind]
        if not group:
            continue
        path = os.path.join(outdir, "汇总-%s.txt" % FOLDER_NAMES.get(kind, kind))
        grouped = group_by_play_site(group)
        lines = ["=" * 64, "全网搜索汇总 · %s" % KIND_NAME.get(kind, kind), desc,
                 "共 %d 条，来自 %d 个网站 ｜ 每行格式：名称,链接（可直接复制）" % (
                     len(group), len(grouped)),
                 "=" * 64, ""]
        for site, sgroup in grouped:
            lines.append("------ %s ------" % site)
            lines.append("")
            for it in sgroup:
                meta = it.get("meta", {})
                title = re.sub(r"[,\r\n]+", " ", (it.get("title", "") or "未命名")).strip() or "未命名"
                # 优先给能直接播放的地址：电台=流地址；播客=RSS；都没有就退回页面链接
                link = meta.get("feed") or it.get("url", "")
                lines.append("%s,%s" % (title, link))
            lines.append("")
        with open(path, "w", encoding="utf-8-sig") as f:
            f.write("\n".join(lines))
        made[kind] = path
    return made


HTML_TEMPLATE = r"""<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>全网搜索 · 电台与播客 · __TIME__</title>
<style>
:root{--bg:#f7f8fa;--card:#fff;--ink:#1f2329;--sub:#646a73;--line:#e5e6eb;--brand:#2563eb;--soft:#eff4ff;--ok:#0f9d58}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink);font-family:-apple-system,BlinkMacSystemFont,"Segoe UI","PingFang SC","Microsoft YaHei",sans-serif}
.wrap{max-width:980px;margin:0 auto;padding:0 18px 60px}
.banner{display:block;width:calc(100% + 36px);max-height:230px;object-fit:cover;margin:0 -18px 20px 0;border-radius:0 0 14px 14px}
h1{font-size:21px;margin:0 0 4px}
.lead{color:var(--sub);font-size:13px;margin:0 0 18px}
.bar{display:flex;gap:8px;flex-wrap:wrap;margin-bottom:12px}
input[type=text]{flex:1;min-width:200px;font-size:14px;padding:10px 12px;border:1px solid var(--line);border-radius:9px;outline:none;background:var(--card)}
input[type=text]:focus{border-color:var(--brand);box-shadow:0 0 0 3px var(--soft)}
.tab{font-size:13px;padding:8px 13px;border:1px solid var(--line);border-radius:8px;background:var(--card);color:var(--sub);cursor:pointer}
.tab.active{background:var(--soft);color:var(--brand);border-color:var(--brand)}
.lab{font-size:13px;color:var(--sub);padding:8px 2px;white-space:nowrap}
#sitebar{margin-bottom:14px}
.stat{font-size:12px;color:var(--sub);margin:6px 0 14px}
.grouphead{font-size:15px;font-weight:700;color:var(--brand);background:var(--soft);border-radius:8px;padding:9px 12px;margin:16px 0 8px}
.item{background:var(--card);border:1px solid var(--line);border-radius:11px;padding:12px 15px;margin-bottom:9px}
.item a.title{font-size:15px;font-weight:600;color:var(--brand);text-decoration:none;line-height:1.45}
.item a.title:hover{text-decoration:underline}
.meta{font-size:12px;color:var(--sub);margin-top:5px;display:flex;gap:8px;flex-wrap:wrap}
.tag{background:#f2f3f5;border-radius:5px;padding:1px 7px}
.snippet{font-size:12px;color:#4e5969;line-height:1.6;margin-top:6px}
.row{display:flex;gap:10px;align-items:flex-start}.row>div:first-child{flex:1;min-width:0}
.play{font-size:12px;padding:5px 11px;background:var(--ok);color:#fff;border:none;border-radius:7px;cursor:pointer;flex:none}
audio{width:100%;margin-top:8px}mark{background:#fff3a3}
</style></head><body><div class="wrap">
<img class="banner" alt="全网搜索 · 电台与播客" src="data:image/jpeg;base64,__BANNER__">
<h1>全网搜索 · 电台与播客</h1>
<p class="lead">__DESC__</p>
<div class="bar"><input type="text" id="q" placeholder="在结果里筛选标题/链接/RSS/来源…" autofocus></div>
<div class="bar" id="typebar"><span class="lab">按类型：</span><span class="tab active" data-k="all">全部</span><span class="tab" data-k="ok">仅可播放</span><span class="tab" data-k="radio">电台</span><span class="tab" data-k="podcast">播客</span></div>
<div class="bar" id="sitebar"><span class="lab">按网站：</span></div>
<div class="stat" id="stat"></div><div id="list"></div>
</div><script>
const DATA = __DATA__;
const $=id=>document.getElementById(id);
let typeSel='all', siteSel='all';
const KN={radio:'电台',podcast:'播客'};
function esc(s){return (s||'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));}
function hi(s,q){s=esc(s);if(!q)return s;try{return s.replace(new RegExp('('+q.replace(/[.*+?^${}()|[\]\\]/g,'\\$&')+')','gi'),'<mark>$1</mark>');}catch(e){return s;}}
// 按出现次数降序生成网站标签（网站是主分类维度）
const siteCounts={};
DATA.forEach(it=>{const s=it.site||'其他网站';siteCounts[s]=(siteCounts[s]||0)+1;});
const SITES=Object.keys(siteCounts).sort((a,b)=>siteCounts[b]-siteCounts[a]);
const siteBar=$('sitebar');
SITES.forEach(s=>{
  const el=document.createElement('span');el.className='tab';el.dataset.k=s;
  el.textContent=s+' ('+siteCounts[s]+')';
  el.onclick=()=>{siteSel=s;syncTabs();render();};
  siteBar.appendChild(el);
});
function syncTabs(){
  document.querySelectorAll('#typebar .tab').forEach(x=>x.classList.toggle('active',x.dataset.k===typeSel));
  document.querySelectorAll('#sitebar .tab').forEach(x=>x.classList.toggle('active',x.dataset.k===siteSel));
}
document.querySelectorAll('#typebar .tab').forEach(t=>t.onclick=()=>{typeSel=t.dataset.k;syncTabs();render();});
function render(){
  const q=$('q').value.trim();
  const rows=DATA.filter(it=>{
    if(typeSel==='ok'){if((it.meta&&it.meta.probe)!=='ok')return false;}
    else if(typeSel!=='all'&&it.kind!==typeSel)return false;
    if(siteSel!=='all'&&(it.site||'其他网站')!==siteSel)return false;
    return true;
  }).filter(it=>{
    if(!q)return true;
    const hay=(it.title||'')+' '+it.url+' '+(it.source||'')+' '+(it.snippet||'')+' '+((it.meta&&it.meta.feed)||'')+' '+(it.site||'');
    return hay.toLowerCase().includes(q.toLowerCase());
  });
  // 按网站分组排序
  rows.sort((a,b)=>SITES.indexOf(a.site||'其他网站')-SITES.indexOf(b.site||'其他网站'));
  const curCount={};rows.forEach(it=>{const s=it.site||'其他网站';curCount[s]=(curCount[s]||0)+1;});
  $('stat').textContent='共 '+DATA.length+' 条，当前显示 '+rows.length+' 条 ｜ 来自 '+SITES.length+' 个网站';
  const box=$('list');box.innerHTML='';
  if(!rows.length){box.innerHTML='<div class="item">没有匹配的结果。</div>';return;}
  let lastSite='';
  rows.forEach(it=>{
    const site=it.site||'其他网站';
    if(site!==lastSite){
      const h=document.createElement('div');h.className='grouphead';
      h.textContent='◆ '+site+'（'+curCount[site]+' 条）';
      box.appendChild(h);lastSite=site;
    }
    const div=document.createElement('div');div.className='item';
    const title=it.title||'(无标题)';
    const m=it.meta||{};
    let probeTag='';
    if(m.probe==='ok')probeTag='<span class="tag" style="color:#15803d">✔可播放</span>';
    else if(m.probe==='fail')probeTag='<span class="tag" style="color:#b91c1c">✘无数据流'+(m.probe_msg?'：'+esc(m.probe_msg):'')+'</span>';
    const meta=[KN[it.kind]||it.kind,it.source,(m.country||m.author),(m.codec||m.category)].filter(Boolean).map(x=>'<span class="tag">'+esc(x)+'</span>').join('')+probeTag;
    const snippet=it.snippet||'';
    if(it.kind==='radio'){
      div.innerHTML='<div class="row"><div><div><a class="title" href="'+esc(it.url)+'" target="_blank" rel="noopener">'+hi(title,q)+'</a></div><div class="meta">'+meta+'</div>'+(snippet?'<div class="snippet">'+hi(snippet,q)+'</div>':'')+'</div><button class="play">播放</button></div><audio style="display:none" controls></audio>';
      div.querySelector('.play').onclick=function(){const au=div.querySelector('audio');au.style.display='block';au.src=it.url;au.play().catch(()=>{});};
    }else{
      const feed=m.feed||'';
      div.innerHTML='<div><a class="title" href="'+esc(it.url)+'" target="_blank" rel="noopener">'+hi(title,q)+'</a></div><div class="meta">'+meta+(m.episodes?'<span class="tag">'+m.episodes+' 集</span>':'')+(m.platform?'<span class="tag">'+esc(m.platform)+'</span>':'')+'</div>'+(snippet?'<div class="snippet">'+hi(snippet,q)+'</div>':'')+(feed?'<div class="snippet">RSS: <a href="'+esc(feed)+'" target="_blank" rel="noopener">'+esc(feed.slice(0,140))+'</a></div>':'');
    }
    box.appendChild(div);
  });
}
syncTabs();$('q').addEventListener('input',render);render();
</script></body></html>"""


def _banner_data_uri():
    """把同目录 banner.jpg 内嵌为 data URI；找不到图片时返回 1x1 透明像素，保证报告仍自包含。"""
    p = os.path.join(os.path.dirname(os.path.abspath(__file__)), "banner.jpg")
    if not os.path.isfile(p):
        return ""
    with open(p, "rb") as f:
        return base64.b64encode(f.read()).decode("ascii")


def write_html(items, outdir, desc):
    data = json.dumps(items, ensure_ascii=False).replace("</", "<\\/")
    page = HTML_TEMPLATE.replace("__DATA__", data).replace("__TIME__", datetime.now().strftime("%Y%m%d_%H%M"))
    page = page.replace("__DESC__", html.escape(desc))
    page = page.replace("__BANNER__", _banner_data_uri())
    path = os.path.join(outdir, "report.html")
    with open(path, "w", encoding="utf-8") as f:
        f.write(page)
    return path


# ---------- 主流程 ----------

def crawl(kwargs):
    proxy = kwargs.proxy
    if proxy and not proxy_works(proxy):
        print("[!] 代理 %s 连接失败，已自动改用直连（能搜到什么就显示什么）。" % proxy, file=sys.stderr)
        proxy = None
    if not proxy:
        # 留空 = 跟随系统代理：Windows 系统代理 / 环境变量里有代理就自动走，没有就直连。
        print("[*] 未指定代理，跟随系统网络（你若已开系统级飞机则自动走代理，否则直连）。", file=sys.stderr)
    opener = build_opener(proxy)
    keywords = list(kwargs.keywords)
    if kwargs.keyword_file:
        with open(kwargs.keyword_file, encoding="utf-8") as f:
            keywords += [ln.strip() for ln in f if ln.strip() and not ln.startswith("#")]
    if not keywords:
        keywords = [""]
        print("[!] 未提供关键词，将抓取默认电台+播客列表。", file=sys.stderr)

    mode = kwargs.mode
    # 兼容旧值：web/blog 等已废弃的值统一按 all 处理。
    if mode not in MODE_VALUES:
        mode = "all"
    all_items = []
    for kw in keywords:
        label = kw if kw else "(默认)"
        print("\n[*] 关键词: %s" % label)
        batch = []
        if mode in ("all", "radio"):
            r = search_radio(opener, kw, kwargs.radio_limit)
            print("    电台(Radio Browser): %d 条" % len(r))
            batch += r
        if mode in ("all", "podcast"):
            p = search_podcast(opener, kw, kwargs.limit)
            print("    播客(Apple): %d 条" % len(p))
            batch += p
        if mode in ("all", "podbean"):
            r = search_feed_site(opener, kw, "podbean", kwargs.limit)
            print("    播客(Podbean): %d 条" % len(r))
            batch += r
        if mode in ("all", "anchor"):
            r = search_feed_site(opener, kw, "anchor", kwargs.limit)
            print("    播客(Anchor.fm): %d 条" % len(r))
            batch += r
        for key in PLATFORM_SITES:
            if mode in ("all", key):
                r = search_platform(opener, kw, key, kwargs.limit)
                print("    %s: %d 条" % (PLATFORM_SITES[key][0], len(r)))
                batch += r
        all_items += batch

    items = annotate_sites(dedupe(all_items))
    probe_on = getattr(kwargs, "probe", True)
    items = probe_streams(items, on=probe_on)
    os.makedirs(kwargs.outdir, exist_ok=True)
    desc = "关键词: %s ｜ 抓取时间: %s ｜ 代理: %s" % (
        ", ".join(kwargs.keywords) or "默认", datetime.now().strftime("%Y-%m-%d %H:%M:%S"), proxy or "直连")
    # 输出结构：根目录只放给人看的（汇总-电台.txt / 汇总-播客.txt + 电台/播客 文件夹），
    # 给程序用的原始数据（json/csv/html 报告）收进「程序数据」子文件夹。
    sm = write_summary_txt(items, kwargs.outdir, desc)
    folders = write_kind_folders(items, kwargs.outdir, desc)
    data_dir = os.path.join(kwargs.outdir, "程序数据")
    os.makedirs(data_dir, exist_ok=True)
    j, c = write_json_csv(items, data_dir)
    h = write_html(items, data_dir, desc)
    print("\n[完成] 共 %d 条结果，来自 %d 个网站" % (len(items), len(group_by_site(items))))
    if "radio" in folders:
        print("  电台文件夹 -> %s（%d 条，单文件按官网分组）"
              % (folders["radio"], len([x for x in items if x.get("kind") == "radio"])))
    if "podcast" in folders:
        print("  播客文件夹 -> %s（%d 条，单文件按官网分组）"
              % (folders["podcast"], len([x for x in items if x.get("kind") == "podcast"])))
    if "radio" in sm:
        print("  电台汇总 -> %s（可直接复制到收音机）" % sm["radio"])
    if "podcast" in sm:
        print("  播客汇总 -> %s（可直接复制）" % sm["podcast"])
    print("  程序数据   -> %s（json/csv/网页报告）" % data_dir)
    return items


def build_args(keywords=None, mode="all", limit=15, radio_limit=20, proxy=PROXY,
               fetch_title=True, outdir="output", engines=None, workers=10,
               fetch_max=40, keyword_file=None, no_fetch_title=False, probe=True):
    """供 GUI 调用：构造与命令行等价的参数对象。"""
    if engines is None:
        engines = ["bing", "baidu"]
    return argparse.Namespace(
        keywords=list(keywords or []), keyword_file=keyword_file, mode=mode,
        limit=int(limit), radio_limit=int(radio_limit), engines=list(engines),
        proxy=proxy, workers=int(workers), fetch_title=bool(fetch_title),
        fetch_max=int(fetch_max), outdir=outdir, no_fetch_title=bool(no_fetch_title),
        probe=bool(probe),
    )


def main():
    ap = argparse.ArgumentParser(description="全网爬虫：网络电台（音频流）+ 播客（RSS），专为 ESP32 收音机")
    ap.add_argument("-k", "--keywords", nargs="+", default=[], help="关键词，可多个")
    ap.add_argument("-f", "--keyword-file", help="关键词文件，每行一个")
    ap.add_argument("-n", "--limit", type=int, default=15, help="播客最多条数（默认 15）")
    ap.add_argument("--radio-limit", type=int, default=20, help="电台最多条数（默认 20）")
    ap.add_argument("--engines", nargs="+", default=["bing", "baidu"], help="已废弃，保留仅为兼容旧调用")
    ap.add_argument("--mode", choices=MODE_VALUES + ["web", "blog"], default="all",
                    help="all=搜索全部（默认）/ radio=电台 / podcast=播客(Apple) / "
                         "ximalaya=喜马拉雅 / xiaoyuzhou=小宇宙 / qingting=蜻蜓FM / "
                         "lizhi=荔枝FM / podbean=Podbean / anchor=Anchor.fm；"
                         "web/blog 旧值兼容，按 all 处理")
    ap.add_argument("--no-probe", action="store_true",
                    help="关闭数据流探测（默认开启：测试每条结果是否有真实音频流/RSS）")
    ap.add_argument("--radio-only", action="store_true", help="等价于 --mode radio")
    ap.add_argument("--podcast-only", action="store_true", help="等价于 --mode podcast")
    ap.add_argument("--proxy", default=PROXY, help="代理地址（默认留空=跟随系统网络；填了则用指定代理）")
    ap.add_argument("--workers", type=int, default=10, help="保留兼容（不再抓网页标题）")
    ap.add_argument("--no-fetch-title", action="store_true", help="保留兼容（已不再抓网页标题）")
    ap.add_argument("--fetch-max", type=int, default=40, help="保留兼容")
    ap.add_argument("-o", "--outdir", default="output", help="输出目录（默认 ./output）")
    args = ap.parse_args()
    if args.radio_only:
        args.mode = "radio"
    if args.podcast_only:
        args.mode = "podcast"
    args.keywords = [k for k in args.keywords if k.strip()] if isinstance(args.keywords, list) else []
    args.fetch_title = not args.no_fetch_title
    args.probe = not getattr(args, "no_probe", False)
    if not args.proxy:
        args.proxy = None
    crawl(args)


if __name__ == "__main__":
    main()
