#!/usr/bin/env python3
"""解析 AA55 复用流抓包，定位起播空窗 / 突发。

用法: parse-av-probe.py <capture.bin>
帧格式: AA 55 | type | seq | len:4BE | pts:4BE | payload
  type 0x56=视频(MJPEG) 0x41=音频(MP3)
  pts 为 avmux 进程启动后的墙钟毫秒（从 1000 起），因此 pts 差即真实时间差。
"""
import struct
import sys

if len(sys.argv) < 2:
    sys.exit("usage: parse-av-probe.py <capture.bin>")

data = open(sys.argv[1], "rb").read()
i = 0
pk = []
while i + 12 <= len(data):
    if data[i] != 0xAA or data[i + 1] != 0x55:
        j = data.find(b"\xaa\x55", i + 1)
        if j < 0:
            break
        i = j
        continue
    typ = data[i + 2]
    seq = data[i + 3]
    ln = struct.unpack(">I", data[i + 4:i + 8])[0]
    pts = struct.unpack(">I", data[i + 8:i + 12])[0]
    if i + 12 + ln > len(data):
        break
    pk.append((pts, typ, seq, ln))
    i += 12 + ln

print("总字节=%d  完整包=%d  未解析尾=%d" % (len(data), len(pk), len(data) - i))
if not pk:
    sys.exit(0)

v = [p for p in pk if p[1] == 0x56]
a = [p for p in pk if p[1] == 0x41]
print("视频帧=%d  音频块=%d" % (len(v), len(a)))
print("pts 范围: %d ~ %d (跨度 %d ms)" % (pk[0][0], pk[-1][0], pk[-1][0] - pk[0][0]))

print("\n=== 按墙钟 500ms 分桶 ===")
buckets = {}
for p, t, s, l in pk:
    b = (p - 1000) // 500
    buckets.setdefault(b, [0, 0, 0])
    buckets[b][0] += 1
    buckets[b][1] += l + 12
    if t == 0x56:
        buckets[b][2] += 1
for b in sorted(buckets):
    c, by, vf = buckets[b]
    print("  %4d~%4d ms : 包 %3d  字节 %7d  视频帧 %2d  %s"
          % (1000 + b * 500, 1000 + (b + 1) * 500, c, by, vf, "#" * min(40, c)))

print("\n=== 相邻包 pts 间隔 ===")
gaps = [pk[k][0] - pk[k - 1][0] for k in range(1, len(pk))]
big = [(k, gaps[k]) for k in range(len(gaps)) if gaps[k] >= 300]
print("  >=300ms 的间隔数=%d" % len(big))
for k, g in big[:15]:
    print("    第%d包(pts=%d,type=0x%02x) 后隔 %d ms 才有下一包(pts=%d)"
          % (k, pk[k][0], pk[k][1], g, pk[k + 1][0]))
burst = sum(1 for g in gaps if g <= 2)
print("  间隔<=2ms 的突发包=%d / 总包 %d (%.1f%%)"
      % (burst, len(pk), 100.0 * burst / len(pk)))

print("\n=== 前 12 个包 ===")
for p in pk[:12]:
    print("  pts=%5d type=0x%02x seq=%3d len=%5d" % (p[0], p[1], p[2], p[3]))
