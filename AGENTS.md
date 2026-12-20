# AGENTS.md

Arduino firmware for the ATS Mini ESP32-S3/SI4732 receiver (国内直连网络播放版).

- Firmware lives in `ats-mini/`; Sphinx documentation in `docs/source/`.
- Read `docs/source/development.md` before making changes.
- For receiver screenshots, follow [the screenshot skill](.agents/skills/ats-mini-screenshot/SKILL.md).
- Follow surrounding C++ style; avoid unrelated reformatting.
- Internal DRAM/heap is scarce; PSRAM is plentiful. Balance memory savings with performance, safety, and simplicity.
- Build firmware changes with `./build.sh` from the repository root. It pins the
  board options (OPI PSRAM, 8 MB flash, custom partition table) and gives the
  bundled SI4732 fork in `ats-mini/libraries/` priority over the official
  library. Calling `arduino-cli` directly is not equivalent: `sketch.yaml` is
  deliberately kept disabled in this repository, so a plain
  `arduino-cli compile ats-mini` would use the default board options (no OPI
  PSRAM, wrong flash size, wrong partition table) and drop the fork.
- Do not compile anything unless asked.
- Do not create new unit tests unless explicitly asked.
- Run repository checks: `uv run prek run --all-files`.
- The FQBN in `build.sh` is the single source of truth for board settings; keep
  it consistent with `ats-mini/partitions.csv` and `ats-mini/build_opt.h`.
- Update documentation when user-facing behavior changes. Stay brief, use the
  existing writing style, avoid describing the implementation details.
- Report validation performed and any behavior needing hardware testing.
- 改动前先把原文件复制到 `ats-mini/backup_pre_<标记>_<日期_时分>/` 备份；改后
  做确认（git diff / 编译），并写明动的是内部堆(SRAM) 还是外部堆(PSRAM)、
  动的哪个模块；用户说「堆/内存」未明确时先问清内部还是外部。

## 编译命令（必须走本机 SSH）

本项目编译**必须走本机 SSH**——内置沙箱命令工具跑 arduino-cli 会假死（日志停第一行、
永远编不完）。下面是实测成功的**完整命令**，逐字照抄即可，`REMOTE_EXIT=0` 就是成功，
产物在 `out/16M/`：

```bash
printf '#!/bin/sh\necho 1234\n' > /tmp/wb_askpass.sh && chmod +x /tmp/wb_askpass.sh && \
export SSH_ASKPASS=/tmp/wb_askpass.sh SSH_ASKPASS_REQUIRE=force DISPLAY=:0 && \
ssh -o PreferredAuthentications=password -o PubkeyAuthentication=no \
    -o StrictHostKeyChecking=no -o ConnectTimeout=8 mima1234@127.0.0.1 \
    'cd /mnt/sdb1/esp32/ym/ats-mini-cn-net && \
     export TMPDIR="$HOME/build-tmp" && mkdir -p "$TMPDIR" && \
     env -u http_proxy -u https_proxy -u HTTP_PROXY -u HTTPS_PROXY \
         -u ALL_PROXY -u all_proxy timeout -k 5 180 ./build.sh 16M'
```

要点：①凭据 `mima1234@127.0.0.1` / `1234`（阿龙本人授权）；②`env -u` 去掉所有
代理环境变量，否则 arduino-cli 下载卡住；③`TMPDIR` 指到 `$HOME/build-tmp`；
④默认**只编 16M**（`./build.sh 16M`），只有阿龙明说"全部编译/8M 也要"才跑全量；
⑤编好后默认复制**一个** 16M merged 到 `/mnt/sdb1/esp32/bin/`（只删旧 `ats-mini*.bin`），
并报固件内嵌版本号（以刷机后板子 `/log` 的 `fw=` 为准，不用 strings 抓）。宏改动
（如 HeapTrace 开关）才需要加 `clean`。

## 编译超时自查

编译启动后**超过 3 分钟**没有实质进展（日志停在第一行、无新输出）即判定为**异常**，
不许继续干等；必须立刻查问题——先看编译日志卡在哪一行、进程是否假死，重点核对**是不是
又没走上面的 SSH 通道而在沙箱里直接跑 arduino-cli**（这正是假死根因）。查清后停掉异常
任务、按上面的 SSH 通道重来，不许当作"编译慢"糊弄过去。

> AI生成
