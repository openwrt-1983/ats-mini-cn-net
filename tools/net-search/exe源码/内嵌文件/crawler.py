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
  python3 crawler.py -k "Jazz" "郭德纲" -n 20
  python3 crawler.py -k "新闻" --mode radio -n 30
  python3 crawler.py -f keywords.txt --mode podcast -o my_report

输出（默认写到 ./output/）：
  report-网络电台.txt  电台专用清单（只有电台）
  report-播客.txt      播客专用清单（只有播客，带 RSS 订阅地址）
  report.txt           两者合并的清单
  report.html          自包含报告：分区标题、筛选、电台播放、播客 RSS
  report.json / report.csv  原始数据 / Excel 表格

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
                "feed": feed,                                  # RSS 订阅地址（ESP32 播客用这个）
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


# ---------- 导出 ----------

def write_json_csv(items, outdir):
    jpath = os.path.join(outdir, "report.json")
    with open(jpath, "w", encoding="utf-8") as f:
        json.dump(items, f, ensure_ascii=False, indent=2)

    cpath = os.path.join(outdir, "report.csv")
    with open(cpath, "w", encoding="utf-8-sig", newline="") as f:
        w = csv.writer(f)
        w.writerow(["类型", "标题", "链接", "来源", "国家/作者", "RSS订阅地址", "简介"])
        for it in items:
            meta = it.get("meta", {})
            extra = meta.get("country", "") if it.get("kind") == "radio" else meta.get("author", "")
            w.writerow([
                it.get("kind", "radio"),
                it.get("title", ""),
                it.get("url", ""),
                it.get("source", ""),
                extra,
                meta.get("feed", "") if it.get("kind") == "podcast" else "",
                it.get("snippet", ""),
            ])
    return jpath, cpath


KIND_NAME = {"radio": "网络电台", "podcast": "播客"}


def _group_by_kind(items):
    groups = {}
    for it in items:
        groups.setdefault(it.get("kind", "radio"), []).append(it)
    return groups


def _txt_group_lines(kind, group):
    """单个类别的正文行（不含总标题），电台/播客两种文件共用。"""
    lines = []
    lines.append("【%s】 %d 条" % (KIND_NAME.get(kind, kind), len(group)))
    lines.append("-" * 64)
    for i, it in enumerate(group, 1):
        meta = it.get("meta", {})
        snippet = re.sub(r"\s+", " ", it.get("snippet", "") or "").strip()
        lines.append("%d. %s" % (i, it.get("title", "")))
        lines.append("   链接: %s" % it.get("url", ""))
        if kind == "podcast" and meta.get("feed"):
            lines.append("   RSS : %s" % meta["feed"])
        info = "   来源: %s" % it.get("source", "")
        if kind == "radio":
            if meta.get("country"):
                info += " ｜ 国家: %s" % meta["country"]
            if meta.get("codec"):
                info += " ｜ 格式: %s" % meta["codec"]
        else:
            if meta.get("author"):
                info += " ｜ 作者: %s" % meta["author"]
            if meta.get("category"):
                info += " ｜ 分类: %s" % meta["category"]
            if meta.get("episodes"):
                info += " ｜ 集数: %s" % meta["episodes"]
        lines.append(info)
        if snippet:
            lines.append("   简介: %s" % snippet)
        lines.append("")
    return lines


def write_txt(items, outdir, desc):
    """合并清单 report.txt：电台和播客两大组。utf-8-sig 带 BOM，记事本不乱码。"""
    path = os.path.join(outdir, "report.txt")
    groups = _group_by_kind(items)
    lines = ["=" * 64, "全网搜索 · 电台与播客", desc,
             "共 %d 条结果（网络电台 %d ｜ 播客 %d）" % (
                 len(items), len(groups.get("radio", [])), len(groups.get("podcast", []))),
             "=" * 64, ""]
    for kind in ("radio", "podcast"):
        group = groups.get(kind, [])
        if group:
            lines += _txt_group_lines(kind, group)
            lines.append("")
    with open(path, "w", encoding="utf-8-sig") as f:
        f.write("\n".join(lines))
    return path


def write_split_txt(items, outdir, desc):
    """按类别拆成两个独立文件，文件名直接写明类别，一眼分清哪个是哪个。"""
    groups = _group_by_kind(items)
    paths = {}
    for kind, fname in (("radio", "report-网络电台.txt"), ("podcast", "report-播客.txt")):
        group = groups.get(kind, [])
        lines = ["=" * 64, "全网搜索 · %s" % KIND_NAME[kind], desc,
                 "共 %d 条" % len(group), "=" * 64, ""]
        lines += _txt_group_lines(kind, group)
        p = os.path.join(outdir, fname)
        with open(p, "w", encoding="utf-8-sig") as f:
            f.write("\n".join(lines))
        paths[kind] = p
    return paths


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
<div class="bar"><input type="text" id="q" placeholder="在结果里筛选标题/链接/RSS/来源…" autofocus>
<span class="tab active" data-k="all">全部</span><span class="tab" data-k="radio">电台</span>
<span class="tab" data-k="podcast">播客</span></div>
<div class="stat" id="stat"></div><div id="list"></div>
</div><script>
const DATA = __DATA__;
const $=id=>document.getElementById(id);
let kind='all';
function esc(s){return (s||'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));}
function hi(s,q){s=esc(s);if(!q)return s;try{return s.replace(new RegExp('('+q.replace(/[.*+?^${}()|[\]\\]/g,'\\$&')+')','gi'),'<mark>$1</mark>');}catch(e){return s;}}
function render(){
  const q=$('q').value.trim();
  const rows=DATA.filter(it=>kind==='all'||it.kind===kind).filter(it=>{
    if(!q)return true;
    const hay=(it.title||'')+' '+it.url+' '+(it.source||'')+' '+(it.snippet||'')+' '+((it.meta&&it.meta.feed)||'');
    return hay.toLowerCase().includes(q.toLowerCase());
  });
  rows.sort((a,b)=>(a.kind==='radio'?0:1)-(b.kind==='radio'?0:1));
  $('stat').textContent='共 '+DATA.length+' 条，当前显示 '+rows.length+' 条（电台来自 Radio Browser，播客来自 Apple Podcasts）';
  const box=$('list');box.innerHTML='';
  if(!rows.length){box.innerHTML='<div class="item">没有匹配的结果。</div>';return;}
  let lastKind='';
  rows.forEach(it=>{
    if(kind==='all' && it.kind!==lastKind){
      const h=document.createElement('div');h.className='grouphead';
      h.textContent = it.kind==='radio' ? '◆ 网络电台（Radio Browser · 可直接播放）' : '◆ 播客节目（Apple Podcasts · 下方为 RSS 订阅地址）';
      box.appendChild(h);lastKind=it.kind;
    }
    const div=document.createElement('div');div.className='item';
    const title=it.title||'(无标题)';
    const m=it.meta||{};
    const meta=[it.source,(m.country||m.author),(m.codec||m.category)].filter(Boolean).map(x=>'<span class="tag">'+esc(x)+'</span>').join('');
    const snippet=it.snippet||'';
    if(it.kind==='radio'){
      div.innerHTML='<div class="row"><div><div><a class="title" href="'+esc(it.url)+'" target="_blank" rel="noopener">'+hi(title,q)+'</a></div><div class="meta">'+meta+'</div>'+(snippet?'<div class="snippet">'+hi(snippet,q)+'</div>':'')+'</div><button class="play">播放</button></div><audio style="display:none" controls></audio>';
      div.querySelector('.play').onclick=function(){const au=div.querySelector('audio');au.style.display='block';au.src=it.url;au.play().catch(()=>{});};
    }else{
      const feed=m.feed||'';
      div.innerHTML='<div><a class="title" href="'+esc(it.url)+'" target="_blank" rel="noopener">'+hi(title,q)+'</a></div><div class="meta">'+meta+(m.episodes?'<span class="tag">'+m.episodes+' 集</span>':'')+'</div>'+(snippet?'<div class="snippet">'+hi(snippet,q)+'</div>':'')+(feed?'<div class="snippet">RSS: <a href="'+esc(feed)+'" target="_blank" rel="noopener">'+esc(feed.slice(0,140))+'</a></div>':'');
    }
    box.appendChild(div);
  });
}
document.querySelectorAll('.tab').forEach(t=>t.onclick=()=>{document.querySelectorAll('.tab').forEach(x=>x.classList.remove('active'));t.classList.add('active');kind=t.dataset.k;render();});
$('q').addEventListener('input',render);render();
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
    if mode in ("web", "blog"):
        print("[!] 已不再搜网页结果，自动改为「电台+播客」。", file=sys.stderr)
        mode = "all"
    all_items = []
    for kw in keywords:
        label = kw if kw else "(默认)"
        print("\n[*] 关键词: %s" % label)
        batch = []
        if mode in ("all", "radio"):
            r = search_radio(opener, kw, kwargs.radio_limit)
            print("    电台: %d 条" % len(r))
            batch += r
        if mode in ("all", "podcast"):
            p = search_podcast(opener, kw, kwargs.limit)
            print("    播客: %d 条" % len(p))
            batch += p
        all_items += batch

    items = dedupe(all_items)
    os.makedirs(kwargs.outdir, exist_ok=True)
    j, c = write_json_csv(items, kwargs.outdir)
    desc = "关键词: %s ｜ 抓取时间: %s ｜ 代理: %s" % (
        ", ".join(kwargs.keywords) or "默认", datetime.now().strftime("%Y-%m-%d %H:%M:%S"), proxy or "直连")
    h = write_html(items, kwargs.outdir, desc)
    t = write_txt(items, kwargs.outdir, desc)
    split = write_split_txt(items, kwargs.outdir, desc)
    print("\n[完成] 共 %d 条结果" % len(items))
    print("  网络电台清单 -> %s" % split["radio"])
    print("  播客清单     -> %s" % split["podcast"])
    for p in (t, h, j, c):
        print("  -> %s" % p)
    return items


def build_args(keywords=None, mode="all", limit=15, radio_limit=20, proxy=PROXY,
               fetch_title=True, outdir="output", engines=None, workers=10,
               fetch_max=40, keyword_file=None, no_fetch_title=False):
    """供 GUI 调用：构造与命令行等价的参数对象。"""
    if engines is None:
        engines = ["bing", "baidu"]
    return argparse.Namespace(
        keywords=list(keywords or []), keyword_file=keyword_file, mode=mode,
        limit=int(limit), radio_limit=int(radio_limit), engines=list(engines),
        proxy=proxy, workers=int(workers), fetch_title=bool(fetch_title),
        fetch_max=int(fetch_max), outdir=outdir, no_fetch_title=bool(no_fetch_title),
    )


def main():
    ap = argparse.ArgumentParser(description="全网爬虫：全球网络电台 + 播客（Apple Podcasts）")
    ap.add_argument("-k", "--keywords", nargs="+", default=[], help="关键词，可多个")
    ap.add_argument("-f", "--keyword-file", help="关键词文件，每行一个")
    ap.add_argument("-n", "--limit", type=int, default=15, help="播客最多条数（默认 15）")
    ap.add_argument("--radio-limit", type=int, default=20, help="电台最多条数（默认 20）")
    ap.add_argument("--engines", nargs="+", default=["bing", "baidu"], help="已废弃，保留仅为兼容旧调用")
    ap.add_argument("--mode", choices=["all", "radio", "podcast", "web", "blog"], default="all",
                    help="all=电台+播客（默认）/ radio=仅电台 / podcast=仅播客；web/blog 自动按 all 处理")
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
    if not args.proxy:
        args.proxy = None
    crawl(args)


if __name__ == "__main__":
    main()
