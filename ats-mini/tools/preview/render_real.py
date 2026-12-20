#!/usr/bin/env python3
# 真像素渲染器（2026-12-19）：解析固件内置字体 FontCN.cpp（font_cn_16 位图+字形表），
# 按设备完全相同的字形/度量/坐标画搜索页，输出 PNG——像素级模拟显示屏。
# 用法：python3 ats-mini/tools/preview/render_real.py [输出.png]
import re, struct, zlib, os, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
SRC = os.path.join(ROOT, 'ats-mini', 'FontCN.cpp')
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'ats-mini', 'tools', 'preview', 'search_real.png')

# ---------- 解析字体 ----------
s = open(SRC, encoding='utf-8').read()
bm = re.search(r'font_cn_16_bitmaps\[\] PROGMEM = \{(.*?)\};', s, re.S).group(1)
bitmaps = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', bm)]
gl = re.search(r'font_cn_16_glyphs\[\] PROGMEM = \{(.*?)\};\n\nconst lgfx::EncodeRange', s, re.S).group(1)
# 十进制结构体：{off, w, h, xa, xo, yo}
gcells = re.findall(r'\{\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+),\s*(-?\d+),\s*(-?\d+)\s*\}', gl)
glyphs = [(int(a), int(b), int(c), int(d), int(e), int(f)) for a, b, c, d, e, f in gcells]
rl = re.search(r'font_cn_16_ranges\[\] PROGMEM = \{(.*?)\};', s, re.S).group(1)
rcells = re.findall(r'\{\s*(0x[0-9A-Fa-f]+|\d+),\s*(0x[0-9A-Fa-f]+|\d+),\s*(0x[0-9A-Fa-f]+|\d+)\s*\}', rl)
rcells = [(int(a, 0) if a.startswith('0x') else int(a), int(b, 0) if b.startswith('0x') else int(b), int(c, 0) if c.startswith('0x') else int(c)) for a, b, c in rcells]
rs = [(int(a), int(b), int(c)) for a, b, c in rcells]

def glyph(cp):
    for st, en, base in rs:
        if st <= cp <= en:
            return glyphs[base + (cp - st)]
    return None

# ---------- 画布 ----------
W, H = 320, 170
px = [[(10, 10, 18) for _ in range(W)] for _ in range(H)]  # 深底近似 TH.bg

def setpix(x, y, rgb):
    if 0 <= x < W and 0 <= y < H:
        px[y][x] = rgb

def rect(x0, y0, w, h, rgb):
    for y in range(y0, y0 + h):
        for x in range(x0, x0 + w):
            setpix(x, y, rgb)

def roundrect(x0, y0, w, h, rgb):
    rect(x0, y0, w, h, rgb)

def text(x, y, s, rgb, scale=1):
    """按设备字形画文字（y = 文字基线上方起点近似：设备 drawString datum 基线）"""
    cx = x
    for ch in s:
        g = glyph(ord(ch)) if ord(ch) >= 0x20 else None
        if g is None:
            cx += 8
            continue
        off, gw, gh, xa, xo, yo = g
        rowbytes = (gw + 7) // 8
        for r in range(gh):
            bits = bitmaps[off + r * rowbytes]
            for c in range(gw):
                if bits & (0x80 >> c):
                    setpix(cx + xo + c, y + yo + r, rgb)
        cx += xa

# ---------- 搜索页（坐标同 Menu.cpp）----------
# 主题近似色
BG=(10,10,18); KB=(22,22,42); BORD=(58,58,90); TXT=(200,200,232)
GREEN=(61,220,132); DIM=(58,58,90); HL=(26,42,74); RES=(200,200,232)
MUT=(138,138,184)

for y in range(H):
    for x in range(W):
        px[y][x] = BG

# 查询框 bx=15 by=2 bw=58 bh=16
roundrect(15, 2, 58, 16, KB)
text(20, 8, "ri_", TXT)   # 示意查询内容
# 候选行（y≈10 基线，框上方）
text(159, 6, "1中 2种 3钟 4忠＞", GREEN)
# 左滚动指示条 x=0 宽3
for r in range(6):
    rect(0, 28 + r*23, 3, 22, DIM)
# 键盘 keyX=12 keyY=28 键22 步长23
keys = "abcdefghijklmnopqrstuvwxyz删英退选"
for r in range(6):
    for c in range(6):
        pos = r*6+c
        x = 12 + c*23; y = 28 + r*23
        lab = ""
        if pos < 26: lab = keys[pos]
        elif pos < 30: lab = "删英退选"[pos-26]
        elif pos == 30: lab = "←"
        elif pos < 35: lab = str(pos-30)
        elif pos == 35: lab = "→"
        roundrect(x, y, 22, 22, KB)
        if lab: text(x+5, y+8, lab, TXT)
# 键盘右滚动条 rightX=12+138+6=156 宽3
for r in range(6):
    rect(156, 28 + r*23, 3, 22, DIM)
# 结果框 listX=159 listY=31 高134（g26 等高）
roundrect(159, 31, 157, 134, BORD)
# 按钮行（框内顶部）
for i, tab in enumerate(["本地", "网络", "重搜"]):
    tx = 159 + 5 + i * ((157-10)//3)
    roundrect(tx, 33, (157-10)//3, 16, HL if i == 0 else KB)
    text(tx+8, 38, tab, RES if i == 0 else MUT)
# 电台名（示例）
for i, nm in enumerate(["佛山南海广播", "佛山电台FM94.6真爱946", "佛山电台真爱946", "佛山综合广播"]):
    text(166, 60 + i*23, nm, RES)
# WiFi 图标（顶部右缘，三弧近似）
wx = 320 - 9
for r, w in [(14, 13), (9, 8), (4, 3)]:
    for a in range(240, 301):
        import math
        rad = math.radians(a)
        xx = wx + r * math.cos(rad); yy = 16 + 8 + (r/2) * math.sin(rad) * 0 + 5 + r*0.2
        # 简化：弧近似
for r in (14, 9, 4):
    pass  # 弧用近似像素：画右上半弧
# 简化 WiFi：画三段同心弧（右上）
for r in (14, 9, 4):
    for a in range(240, 301):
        rad = math.radians(a)
        xx = int(wx + r * math.cos(rad)); yy = int(21 + r * math.sin(rad) * 0.55)
        if 240 <= a <= 300:
            setpix(xx, yy, GREEN)

# ---------- 输出 PNG ----------
raw = bytearray()
for y in range(H):
    raw.append(0)
    for x in range(W):
        r, g, b = px[y][x]
        raw += bytes((r, g, b))
def chunk(typ, d):
    c = struct.pack('>I', len(d)) + typ + d
    return c + struct.pack('>I', zlib.crc32(typ + d) & 0xffffffff)
png = b'\x89PNG\r\n\x1a\n'
png += chunk(b'IHDR', struct.pack('>IIBBBBB', W, H, 8, 2, 0, 0, 0))
png += chunk(b'IDAT', zlib.compress(bytes(raw), 9))
png += chunk(b'IEND', b'')
open(OUT, 'wb').write(png)
print('真像素渲染完成 ->', OUT, len(png), 'bytes')
