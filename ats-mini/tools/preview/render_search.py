# 搜索页布局示意图（清楚字体版）——从 Menu.cpp 现读常量生成。
# 布局坐标 100% 真（同 Menu.cpp），字形用清楚近似字体（真像素参考：烧固件截真机图）。
# 用法：改完 Menu.cpp 搜索页常量后运行本脚本，浏览器刷新即看新布局。
import os, re, math

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
SRC = os.path.join(ROOT, 'ats-mini', 'Menu.cpp')
OUT = os.path.join(ROOT, 'ats-mini', 'tools', 'preview', 'search_layout.svg')

s = open(SRC, encoding='utf-8').read()
def val(name):
    m = re.search(rf'#define {name}\s+(\d+)', s)
    return int(m.group(1)) if m else None

COLS  = val('SEARCH_KEY_COLS') or 6
ROWS  = val('SEARCH_KEY_ROWS') or 6
W     = val('SEARCH_KEY_W') or 18
STEP  = val('SEARCH_KEY_STEP') or 20
LETTERS = val('SEARCH_KEY_LETTERS') or 26
AREA_W = val('SEARCH_AREA_W') or (COLS * STEP)

keys = "abcdefghijklmnopqrstuvwxyz"
keyX, keyY = 12, 33   # g101：下移5px贴屏底
sel_r, sel_c = 2, 1          # 示意：光标在键盘第3行第2格
listX = keyX + AREA_W + 6 + 5 + 6
listW = 320 - listX - 4
scrollX = keyX + AREA_W + 6
listY = 23  # g101：下移5px                   # g30：框往上扩——顶到查询框底下(y=18)，里面空间更大（WiFi 最后画盖上层）
kb_bottom = keyY + (ROWS - 1) * STEP + W

BG='#0a0a12'; KB='#16162a'; BORD='#3a3a5a'; TXT='#8a8ab8'; SEL='#3ddc84'
HL='#1a2a4a'; RES='#c8c8e8'; DIM='#3a3a5a'; BAR='#5a8ac8'

def txt(x, y, t, fill, size=11):
    return [f'<text x="{x}" y="{y}" fill="{fill}" font-size="{size}" '
           f'font-family="WenQuanYi Micro Hei, sans-serif">{t}</text>']

parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="640" height="340" viewBox="-10 -10 340 190">',
         '<g transform="translate(10,10)">',
         f'<rect x="0" y="0" width="320" height="170" fill="{BG}"/>',
         # 查询框（g15：收窄到 6 字母宽 58px）
         f'<rect x="15" y="3" width="{AREA_W}" height="16" rx="3" fill="{KB}" stroke="{BORD}"/>',
         *txt(21, 9, "ri_", '#c8c8e8'),
         # g33：选出的汉字显示在搜索框右侧（框外）5px——示意「中国之声」
         *txt(79, 10, "中国之声", '#3ddc84', 11)]

# 左滚动指示条 x=0 宽3（6 段，暗）
for r in range(ROWS):
    y = keyY + r * STEP
    parts.append(f'<rect x="0" y="{y}" width="3" height="{W}" fill="{DIM}"/>')

# 键盘 6列x6行（含底部行 ←1234→）
for r in range(ROWS):
    for c in range(COLS):
        pos = r * COLS + c
        x = keyX + c * STEP; y = keyY + r * STEP
        lab = ""
        if pos < 26: lab = keys[pos]
        elif pos < 30: lab = "退删数英"[pos-26]   # g39：第 5 行重排
        elif pos == 30: lab = "←"
        elif pos < 35: lab = str(pos-30)
        elif pos == 35: lab = "→"
        parts.append(f'<rect x="{x}" y="{y}" width="{W}" height="{W}" rx="2" fill="{KB}" stroke="{BORD}"/>')
        if lab:
            parts.extend(txt(x+5, y+11, lab, TXT, 9))

# 键盘右侧滚动指示条 rightX 宽3（6 段，暗）
for r in range(ROWS):
    y = keyY + r * STEP
    parts.append(f'<rect x="{scrollX}" y="{y}" width="3" height="{W}" fill="{DIM}"/>')

# 键盘区紫色框（g28：顶 = WiFi 底(30) + 2px = 32；底 = 键盘底 165）
parts.append(f'<rect x="{keyX-3}" y="18" width="{AREA_W+6}" height="{kb_bottom-18}" rx="3" fill="none" stroke="#c000c0" stroke-width="2"/>')
# 结果框（g26 等高：键盘底边 - 框顶）
# 结果框边框 = 设备主题色（默认蓝 0x001F，RGB≈(0,0,128) 深蓝紫）
parts.append(f'<rect x="{listX}" y="{listY}" width="{listW}" height="{kb_bottom-listY}" rx="3" fill="none" stroke="#c000c0" stroke-width="2"/>')
# 按钮行（框内顶部，本地默认高亮）
bw2 = (listW - 10) // 3
by2 = listY + 2
for i, tab in enumerate(['本地', '网络', '重搜']):
    tx = listX + 5 + i * bw2
    active = False   # g34：打字态不高亮任何按钮（只在光标进按钮行时高亮）
    parts.append(f'<rect x="{tx}" y="{by2}" width="{bw2}" height="16" rx="2" fill="{HL if active else KB}" stroke="{SEL if active else BORD}"/>')
    parts.extend(txt(tx+8, by2+11, tab, RES if active else '#8a8ab8', 10))

# 候选行（g21 分页：1中 2种 3钟 4忠 ＞）
parts.append(f'<text x="295" y="11" fill="{SEL}" font-size="10" text-anchor="end" font-family="WenQuanYi Micro Hei, sans-serif">1中 2种 3钟 4忠＞</text>')   # g31：右端 = WiFi 左沿(300) - 5px

# 电台名（示例）
for i, nm in enumerate(['佛山南海广播', '佛山电台FM94.6真爱946', '佛山电台真爱946', '佛山综合广播']):
    parts.extend(txt(listX+8, listY+36+i*STEP, nm, RES, 11))

# 结果区右缘滚动条 宽3
parts.append(f'<rect x="{listX+listW-4}" y="{listY}" width="3" height="{kb_bottom-listY}" fill="{DIM}"/>')

# WiFi 图标（顶部右缘，三弧近似）
wx = 320 - 9
for r in (14, 9, 4):
    for a in range(240, 301):
        rad = math.radians(a)
        xx = int(wx + r * math.cos(rad)); yy = int(15 + r * math.sin(rad) * 0.55)   # g32：WiFi 图标上挪 6px（贴屏幕最顶右缘，同设备）
        parts.append(f'<rect x="{xx}" y="{yy}" width="2" height="2" fill="{SEL}"/>')

parts.append('</g>')
parts.append('</svg>')
open(OUT, 'w', encoding='utf-8').write('\n'.join(parts))
print(f'{COLS}列x{ROWS}行 键{W}px 步长{STEP}px -> {OUT}')
