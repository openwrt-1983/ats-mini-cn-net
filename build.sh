#!/usr/bin/env bash
#
# 修改前必读 —— ats-mini/实施规划.md（实时台账）规则清单 + 待确认清单。
# 硬规则：默认只编/只发 16M，8M 不复制桌面、不复制归档；默认增量编译，
# clean 才全量；桌面旧固件用 rm -f 永久删除，不进回收站；编译归档后
# 不自动上传 GitHub Release，只有阿龙明确说“上传”才传（规则 30）。
#
# Build ats-mini-cn against the bundled SI4732 driver fork, in two variants:
#   out/8M/  - for 8 MB flash boards   (partitions_8M.csv,  app slots 3.625 MB)
#   out/16M/ - for 16 MB flash boards  (partitions_16M.csv, app slots 7.625 MB)
#
# The fork (ats-mini/libraries/SI4732, a hardened 2.1.8) and the official
# PU2CLR SI4735 library both ship a header named SI4735.h. The fork adds
# busTimeout and the bounded retries SI4735-fixed.h relies on, so it has to be
# the one that wins: --library gives that path top priority when arduino-cli
# resolves includes, and the profile file (sketch.yaml) must stay disabled
# because a profile pins the official library and ignores sketch/libraries.
#
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
ARDUINO_CLI="${ARDUINO_CLI:-$HOME/bin/arduino-cli}"

SKETCH="$ROOT/ats-mini"
LIB="$SKETCH/libraries/SI4732"
LIB_AUDIO="$SKETCH/libraries/ESP32AudioI2S"
LIB_SMB="$SKETCH/libraries/TinySMB"
# 第三方依赖也内置在仓库里（与 ~/Arduino/libraries 同版本的源码副本），
# 换机器 / 别人克隆下来不用先装库就能直接编译。
LIB_GFX="$SKETCH/libraries/LovyanGFX"
LIB_ASYNC="$SKETCH/libraries/AsyncTCP"
LIB_WEB="$SKETCH/libraries/ESPAsyncWebServer"
LIB_JSON="$SKETCH/libraries/ArduinoJson"

# Same board options as the upstream profile, CPU stays at 80 MHz
# (-DF_CPU=80000000L, then main.cpp calls setCpuFrequencyMhz(80)).
# FlashSize is appended per variant below.
FQBN_BASE="CDCOnBoot=cdc,PSRAM=opi,CPUFreq=240,USBMode=hwcdc,FlashMode=qio,PartitionScheme=custom,DebugLevel=none"

if [ -f "$SKETCH/sketch.yaml" ]; then
  echo "ats-mini/sketch.yaml is present: arduino-cli would switch to profile mode," >&2
  echo "install the official PU2CLR SI4735 and ignore the bundled fork." >&2
  echo "Rename it to sketch.yaml.disabled first." >&2
  exit 1
fi

# /tmp is often a small tmpfs; arduino-cli unpacks a lot while it builds.
export TMPDIR="${TMPDIR:-$HOME/build-tmp}"
mkdir -p "$TMPDIR"

# The core's prebuild hook copies <sketch>/partitions.csv into the build dir,
# so swap in the variant's table before each compile and restore the default
# (8M) file afterwards, keeping the working tree clean.
restore_partitions() { cp "$SKETCH/partitions_8M.csv" "$SKETCH/partitions.csv"; }
trap restore_partitions EXIT

build_variant()
{
  local size="$1"
  local outdir="$ROOT/out/$size"
  local staging="$ROOT/out_staging/$size"
  local fqbn="esp32:esp32:esp32s3:FlashSize=$size,$FQBN_BASE"
  local csv="$SKETCH/partitions_${size}.csv"
  local bin app_size bin_size

  # 先编译到暂存目录：编译或体积检查失败时，out/ 里上一版固件原样保留，
  # 随时可以烧。只有新固件全部就绪，才替换 out/ 里的旧文件
  # （用户规则 2026-11-25：改代码不许把已编译的固件删掉）。
  rm -rf "$staging"
  mkdir -p "$staging"

  echo "=== variant ${size}: $fqbn ==="
  cp "$csv" "$SKETCH/partitions.csv"

  "$ARDUINO_CLI" compile \
    --fqbn "$fqbn" \
    --library "$LIB" \
    --library "$LIB_AUDIO" \
    --library "$LIB_SMB" \
    --library "$LIB_GFX" \
    --library "$LIB_ASYNC" \
    --library "$LIB_WEB" \
    --library "$LIB_JSON" \
    --warnings all \
    --build-path "$ROOT/build_$size" \
    --output-dir "$staging" \
    "$SKETCH"

  #
  # arduino-cli reports size against the whole addressable space, not the
  # sketch partition table, so an image larger than the ota_0 slot slips
  # through and bricks the unit at the next flash. Enforce it here (a
  # partition change needs USB flashing anyway, see docs/source/flash.md).
  #
  bin="$staging/ats-mini.ino.bin"
  app_size=$(( $(grep -E '^app0,' "$csv" | cut -d, -f5 | tr -d ' ') ))
  bin_size=$(stat -c %s "$bin")
  if [ "$bin_size" -gt "$app_size" ]; then
    echo "ERROR: firmware is $bin_size bytes but the app0 partition is only $app_size bytes." >&2
    echo "       Shrink the firmware or grow app0/app1 in partitions_${size}.csv." >&2
    echo "       out/$size keeps the previous good build." >&2
    exit 1
  fi
  echo "firmware $bin_size / app partition $app_size bytes: OK"

  # Label the artifacts: suffix every file with the release tag b<N> so the
  # version is visible in the filename (b<N> = the build-tag above).
  cp "$bin"                         "$staging/ats-mini_${size}-b${TAG}.bin"
  cp "$staging/ats-mini.ino.merged.bin" "$staging/ats-mini_${size}.merged-b${TAG}.bin"
  cp "$staging/ats-mini.ino.bootloader.bin" "$staging/ats-mini_${size}.bootloader-b${TAG}.bin"
  cp "$staging/ats-mini.ino.partitions.bin" "$staging/ats-mini_${size}.partitions-b${TAG}.bin"
  cp "$ROOT/build_${size}/boot_app0.bin"   "$staging/ats-mini_${size}.boot_app0-b${TAG}.bin"

  # Drop the raw arduino-cli output (duplicate names, .elf, .map): keep exactly
  # the five files that are flashed, so there is never a "which one is new?".
  find "$staging" -maxdepth 1 -type f \
    ! -name "ats-mini_${size}-b${TAG}.bin" \
    ! -name "ats-mini_${size}.merged-b${TAG}.bin" \
    ! -name "ats-mini_${size}.bootloader-b${TAG}.bin" \
    ! -name "ats-mini_${size}.partitions-b${TAG}.bin" \
    ! -name "ats-mini_${size}.boot_app0-b${TAG}.bin" -delete

  # 新固件齐了，才动 out/：删旧文件、把暂存目录搬过去。
  # 全新克隆里没有 out/，先建出来，否则 mv 会因父目录不存在而失败。
  mkdir -p "$ROOT/out"
  rm -rf "$outdir"
  mv "$staging" "$outdir"
}

# fw= 里的 __TIME__ 只有在 ats-mini.ino 被重新编译时才会刷新，而 arduino-cli
# 是按文件内容做缓存的：只碰 mtime（touch）不会触发重编。所以每次编译前把
# 「// build-tag b<N>」这行的编号自增一次，文件内容变了必然重编，fw= 才是这次
# 真实的编译时间。这个编号只是缓存钥匙，不出现在固件版本号里（版本号统一是
# ats-mini-cn-net，后续发布用 -1 / -2 / -3 后缀区分）。
TAG=$(grep -oE 'build-tag b[0-9]+' "$SKETCH/ats-mini.ino" | head -1 | grep -oE '[0-9]+$')
if [ -n "$TAG" ]; then
  sed -i "s/build-tag b${TAG}/build-tag b$((TAG + 1))/" "$SKETCH/ats-mini.ino"
fi

# 编译缓存：arduino-cli 按文件内容哈希复用 .o。
# 默认保留缓存走增量编译——只重编内容变化的文件，平时改一两个文件几十秒搞定。
# build-tag 每次自增已改变 ats-mini.ino 内容，ino 必然重编，所以 fw= 的 __TIME__ 照常刷新，
# 其余未改文件复用缓存。需要全量重编时显式传 clean：./build.sh 16M clean
if [ "${2:-}" = "clean" ]; then
  echo "clean: 清掉编译缓存，全量重编"
  rm -rf "$ROOT/build_8M" "$ROOT/build_16M"
fi

# 默认只编 16M（实施规划规则 21）：./build.sh 无参 == ./build.sh 16M，
# 只有用户明确说「全部编译 / 8M 也要」才传 ./build.sh all（8M + 16M）。
# 第二个参数 clean = 全量清缓存重编（不传则增量，默认保留 build_8M/build_16M 缓存）。
VARIANTS="${1:-16M}"
if [ "$VARIANTS" = "all" ]; then
  build_variant 8M
  build_variant 16M
  sizes="8M 16M"
else
  build_variant "$VARIANTS"
  sizes="$VARIANTS"
fi
echo
echo "Artifacts in $ROOT/out:"
for size in $sizes; do
  echo "--- $size ---"
  md5sum "$ROOT/out/$size"/ats-mini_"$size"*.bin
done
