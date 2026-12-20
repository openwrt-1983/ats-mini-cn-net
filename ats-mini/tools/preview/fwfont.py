#!/usr/bin/env python3
# 固件真字体解析（FontCN.cpp font_cn_16 位图+字形表）——供 SVG/PNG 渲染器共用。
# 解析出的字形 = 设备点阵真像素，任何渲染器用它画的字都和收音机一致。
import re, struct, os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))

_fs = open(os.path.join(ROOT, 'ats-mini', 'FontCN.cpp'), encoding='utf-8').read()
_bitmaps = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})',
    re.search(r'font_cn_16_bitmaps\[\] PROGMEM = \{(.*?)\};', _fs, re.S).group(1))]
_gl = re.search(r'font_cn_16_glyphs\[\] PROGMEM = \{(.*?)\};\n\nconst lgfx::EncodeRange', _fs, re.S).group(1)
_glyphs = [(int(a), int(b), int(c), int(d), int(e), int(f))
    for a, b, c, d, e, f in re.findall(
        r'\{\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+),\s*(-?\d+),\s*(-?\d+)\s*\}', _gl)]
_rl = re.search(r'font_cn_16_ranges\[\] PROGMEM = \{(.*?)\};', _fs, re.S).group(1)
_RS = [(int(a, 0), int(b, 0), int(c, 0))
    for a, b, c in re.findall(
        r'\{\s*(0x[0-9A-Fa-f]+|\d+),\s*(0x[0-9A-Fa-f]+|\d+),\s*(0x[0-9A-Fa-f]+|\d+)\s*\}', _rl)]

def glyph(cp):
    """Unicode 码点 → (offset, w, h, xAdvance, xOffset, yOffset)"""
    for st, en, base in _RS:
        if st <= cp <= en:
            return _glyphs[base + (cp - st)]
    return None

def svg_text(x, y, txt, fill, scale=2):
    """按设备真位图画字 → SVG rect 列表（scale = 2x 放大）"""
    out = []
    cx = x
    for ch in txt:
        g = glyph(ord(ch)) if ord(ch) >= 0x20 else None
        if g is None:
            cx += 8
            continue
        off, gw, gh, xa, xo, yo = g
        rb = (gw + 7) // 8
        for r in range(gh):
            bits = _bitmaps[off + r * rb]
            for c in range(gw):
                if bits & (0x80 >> c):
                    out.append(
                        f'<rect x="{cx+xo+c*scale}" y="{(y+yo+r)*scale}" '
                        f'width="{scale}" height="{scale}" fill="{fill}"/>')
        cx += xa
    return out
