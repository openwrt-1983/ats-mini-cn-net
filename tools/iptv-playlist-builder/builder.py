#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ATS-Mini 网络电视频道清单转换器。

输入：导入文件（txt / m3u / 频道表）或标准输入，每行支持：
  [分组]                            # 后续频道使用这个分组
  频道名,源URL                       # 旧两段式
  分组|频道名|视频URL|音频URL        # 新四段式（音频可空）
  频道名|源URL                       # 两段式竖线
  #EXTINF:123,频道名                 # m3u，下一行是 URL
  http://.../index.m3u8              # m3u 的 URL 行

输出：
  1. iptv-channels.cfg     服务器端：key|频道名|源URL
  2. nettv-list-old.txt    收音机端（旧两段式，设备 /nettv 回显同款）：[分组] + 频道名,http://IP:PORT/key/av
  3. nettv-list-four.txt   收音机端（新四段式）：分组|频道名|http://IP:PORT/key/av|
  4. report.txt            改 key / 重复 / 缺源的检查报告

硬规则：服务器端 key 只允许 [A-Za-z0-9_+-]；点号、中文等一律换成下划线，
下划线下划线折叠，首尾下划线去掉；空 key 用 ch<序号>；重复自动加 _2/_3…
音频 URL 恒为空，四段式末尾的 | 必须保留。
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path
from typing import Iterable

KEY_RE = re.compile(r"^[A-Za-z0-9_+\-]+$")
AV_KEY_RE = re.compile(r"/([A-Za-z0-9_+\-]+)/av(?:[?#]|$)")
ALLOWED = set("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+-")
MAX_KEY_LEN = 28


def slugify(text: str) -> str:
    s = "".join(ch if ch in ALLOWED else "_" for ch in text)
    while "__" in s:
        s = s.replace("__", "_")
    return s.strip("_")[:MAX_KEY_LEN]


def make_key(name: str, index: int, used: set[str], url: str = "") -> tuple[str, str]:
    """返回 (key, 说明)。说明为空表示原样保留。"""
    if name and KEY_RE.fullmatch(name):
        base = name[:MAX_KEY_LEN]
        reason = ""
    else:
        base = slugify(name)
        reason = "原名字含非法字符，已生成 key"
        if not base and url:
            stem = re.sub(r"\.(m3u8?|mp4|ts)$", "", url.rsplit("/", 1)[-1].split("?")[0], flags=re.I)
            base = slugify(stem)
            if base:
                reason = "名字无 ASCII 字符，已改用 URL 文件名生成 key"
        if not base:
            base = f"ch{index}"
    key = base
    if key in used:
        n = 2
        while True:
            suffix = f"_{n}"
            candidate = base[: MAX_KEY_LEN - len(suffix)] + suffix
            if candidate not in used:
                key = candidate
                break
            n += 1
        reason = f"key 重复，已改为 {key}"
    used.add(key)
    return key, reason


def parse_input(text: str, default_group: str) -> list[dict]:
    entries: list[dict] = []
    group = default_group
    pending_name = ""

    for raw in text.splitlines():
        line = raw.strip().lstrip("\ufeff")
        if not line:
            continue
        if line.startswith("#EXTINF:"):
            rest = line.split(":", 1)[1]
            pending_name = rest.split(",", 1)[-1].strip() if "," in rest else rest.strip()
            continue
        if line.startswith("#") or line.startswith(";"):
            continue
        if line.startswith("[") and line.endswith("]"):
            group = line[1:-1].strip() or default_group
            continue
        if re.match(r"^https?://", line, re.I) and pending_name:
            entries.append({"group": group, "name": pending_name, "url": line, "line": line})
            pending_name = ""
            continue

        if "|" in line:
            parts = [p.strip() for p in line.split("|")]
            if len(parts) >= 4:
                g, name, url = parts[0] or group, parts[1], parts[2]
            elif len(parts) == 3:
                g, name, url = group, parts[0], parts[1]
            else:
                g, name, url = group, parts[0], parts[1] if len(parts) > 1 else ""
        elif "," in line:
            parts = [p.strip() for p in line.split(",")]
            g, name, url = group, parts[0], parts[1] if len(parts) > 1 else ""
        elif "\t" in line:
            parts = [p.strip() for p in line.split("\t") if p.strip()]
            g, name, url = group, parts[0], parts[1] if len(parts) > 1 else ""
        else:
            parts = line.split(None, 1)
            g, name, url = group, parts[0], parts[1].strip() if len(parts) > 1 else ""

        entries.append({"group": g or group, "name": name, "url": url, "line": line})

    return entries


def build(entries: Iterable[dict], router_ip: str, port: str) -> tuple[str, str, str, str]:
    used: set[str] = set()
    server_lines = [
        "# 由 iptv-playlist-builder 生成",
        "# 每行: key|频道名|源URL",
        "# key 只允许 A-Za-z0-9_+-，否则路由器会返回“非法频道 key”",
        "#",
    ]
    old_lines: list[str] = []
    four_lines: list[str] = []
    warnings: list[str] = []
    last_group = None

    for idx, entry in enumerate(entries, 1):
        name = entry["name"].strip()
        url = entry["url"].strip()
        group = entry["group"].strip() or "自定义"

        if not url:
            warnings.append(f"第 {idx} 条 [{name}] 没有 URL，已跳过。")
            continue

        m = AV_KEY_RE.search(url)
        reason = ""
        if m and KEY_RE.fullmatch(m.group(1)) and m.group(1) not in used:
            key = m.group(1)
            used.add(key)
        else:
            key, reason = make_key(name or f"ch{idx}", idx, used, url)
            if m and not reason:
                reason = f"URL 里的 key 非法，已改为 {key}"
        if reason:
            warnings.append(f"第 {idx} 条 [{name}] {reason}。")

        if re.search(r"/av(?:[?#]|$)", url, re.I):
            source = ""
            warnings.append(f"第 {idx} 条 [{name}] 输入的是板端 /av 地址，源 URL 未知，服务器行留空，请手工补源。")
        else:
            source = url

        display = name or key
        server_lines.append(f"{key}|{display}|{source}" if source else f"{key}|{display}|")

        if group != last_group:
            old_lines.append(f"[{group}]")
            last_group = group
        radio_url = f"http://{router_ip}:{port}/{key}/av"
        old_lines.append(f"{display},{radio_url}")
        four_lines.append(f"{group}|{display}|{radio_url}|")

    if not warnings:
        warnings.append("检查通过：没有发现非法 / 重复 key，也没有缺源条目。")

    return "\n".join(server_lines) + "\n", "\n".join(old_lines) + "\n", "\n".join(four_lines) + "\n", "\n".join(warnings) + "\n"


def main() -> int:
    ap = argparse.ArgumentParser(description="ATS-Mini 网络电视频道清单转换器")
    ap.add_argument("input", nargs="?", help="输入文件；不传则读标准输入")
    ap.add_argument("--output-dir", default=".", help="输出目录（默认当前目录）")
    ap.add_argument("--router-ip", default="192.168.1.100", help="推流服务器 IP（默认 192.168.1.100）")
    ap.add_argument("--port", default="6666", help="推流端口（默认 6666）")
    ap.add_argument("--group", default="自定义", help="没有分组时使用的默认分组")
    args = ap.parse_args()

    if args.input:
        text = Path(args.input).read_text(encoding="utf-8-sig", errors="replace")
    else:
        text = sys.stdin.read()

    entries = parse_input(text, args.group)
    server, old, four, report = build(entries, args.router_ip, args.port)

    out = Path(args.output_dir)
    out.mkdir(parents=True, exist_ok=True)
    for filename, content in (
        ("iptv-channels.cfg.txt", server),
        ("nettv-list-old.txt", old),
        ("nettv-list-four.txt", four),
        ("report.txt", report),
    ):
        (out / filename).write_text(content, encoding="utf-8")

    print(f"已处理 {len(entries)} 条，输出到 {out.resolve()}")
    print(report, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
