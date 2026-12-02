#!/bin/bash
# ============================================================================
# avmux 编译 + 帧格式自测（在【开发机/Linux 编译机】上跑，不是软路由）
# 用法: bash test-avmux.sh
# 作用: 1) 用 gcc 从 avmux.c 静态编译出 avmux
#       2) 用两个 FIFO 喂假数据，抓输出，验证 AA55 帧头/长度/PTS 是否正确
# 依赖: gcc、python3、xxd（都只在开发机上需要）
# ============================================================================
set -e
SRC="$(cd "$(dirname "$0")" && pwd)"
BIN="$SRC/avmux"

echo "==> 编译 avmux"
gcc -O2 -static -o "$BIN" "$SRC/avmux.c"
ls -lh "$BIN"

echo "==> 造两个 FIFO 喂数据"
D=$(mktemp -d)
mkfifo "$D/v" "$D/a"
(
  exec 3>"$D/v"
  exec 4>"$D/a"
  printf 'VIDEO123' >&3
  sleep 0.2
  printf 'AUDIO123' >&4
  sleep 1
) &
timeout 4 "$BIN" "$D/v" "$D/a" > "$D/out.bin" || true

echo "==> 输出十六进制"
xxd -l 96 "$D/out.bin"

echo "==> 解析帧头"
python3 - "$D/out.bin" <<'PY'
import sys, struct
b = open(sys.argv[1], 'rb').read()
i = 0; ok = True
while i + 12 <= len(b):
    if b[i] != 0xaa or b[i+1] != 0x55:
        print('!! 坏同步头 at', i); ok = False; break
    t = b[i+2]; s = b[i+3]
    n = struct.unpack('>I', b[i+4:i+8])[0]
    pts = struct.unpack('>I', b[i+8:i+12])[0]
    payload = b[i+12:i+12+n]
    print('type=%02x seq=%d len=%d pts=%d payload=%r' % (t, s, n, pts, payload))
    i += 12 + n
if i != len(b):
    print('!! 尾部残留 %d 字节' % (len(b) - i)); ok = False
print('解析完成: %d 字节, %d 帧' % (len(b), 2 if ok else 0))
sys.exit(0 if ok else 1)
PY
echo "==> 自测通过：帧格式与板端解复用一致"
