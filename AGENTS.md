# AGENTS.md

> **开工前必读 `ats-mini/实施规划.md`（问题台账）。** 这是用户在 2026-11-25 定下的硬流程：
> ① 任何改动前，先把你打算改的问题登记进台账（编号、现象、验收标准）；
> ② 一次只改一条，回复里说明改的是第几条；
> ③ 改完、编译完，主动问用户「第 N 条解决了吗？」；
> ④ 只有用户明确回答“解决了”，才把该条改成「已解决」并写日期/改动位置/提交号；
> ⑤ 台账末尾「已否决的方案」不得重做，也不得换个方向再做一遍。
> ⑥ **每轮回答新问题之前，先把所有「待确认」条目逐条追问「第 N 条解决了吗？」**；用户没明确回答就下一轮继续问，一轮不落，直到他回答（详见台账规则 8 与「待追问清单」）。
> ⑦ **术语约定（2026-12-03 阿龙立）**：阿龙说的「控制器」与「编码器」是同一个东西（旋钮编码器）；「控制器旋转」= 编码器旋转，「控制器点 / 按」= 编码器按下确认。详见 `ats-mini/实施规划.md` 置顶沟通规矩。
> ⑧ **改动台账 + 可回退（2026-12-12 阿龙立，最高优先级）**：任何源码/库/配置改动——
> ①改前先把原文件复制到 `ats-mini/backup_pre_<标记>_<日期_时分>/`，并在 `ats-mini/修改台账.md` 记一行「计划改动」；
> ②改后做确认（git diff / 编译 / MD5），把台账该行补上「改后确认 + commit + 固件版本 + 回退方法」；
> ③撤销时在台账记一行「已撤销」并注明新 commit/固件；
> ④记录必须写明改的是**内部堆(SRAM) 还是 外部堆(PSRAM)**、动的哪个模块，不许只写"调小/优化"；
> ⑤用户说"堆/内存"未明确时，先问清内部还是外部，不自作主张。详见 `ats-mini/修改台账.md` 顶部规矩。
> 阅读顺序：本文件 → `ats-mini/实施规划.md` → `docs/source/development.md`。
> **每天第一次对话（2026-12-03 阿龙立，规则 31）**：先按上述顺序通读一遍规矩 + 实施规划里的进度快照/待确认清单/已解决索引/已否决方案，把要点记进当天日志，再回答或动手；同一天后续对话不必重复通读。
> ⑨ **编译命令（2026-12-12 阿龙立，照抄这条，别自己瞎试）**：本项目编译**必须走本机 SSH**——内置沙箱命令工具跑 arduino-cli 会假死（日志停第一行、永远编不完）。下面是 2026-12-12 实测成功的**完整命令**，逐字照抄即可，`REMOTE_EXIT=0` 就是成功，产物在 `out/16M/`：
> ```bash
> printf '#!/bin/sh\necho 1234\n' > /tmp/wb_askpass.sh && chmod +x /tmp/wb_askpass.sh && \
> export SSH_ASKPASS=/tmp/wb_askpass.sh SSH_ASKPASS_REQUIRE=force DISPLAY=:0 && \
> ssh -o PreferredAuthentications=password -o PubkeyAuthentication=no \
>     -o StrictHostKeyChecking=no -o ConnectTimeout=8 mima1234@127.0.0.1 \
>     'cd /mnt/sdb1/esp32/WorkBuddy/esp32/ats-mini-cn-net/ats-mini-cn-net && \
>      export TMPDIR="$HOME/build-tmp" && mkdir -p "$TMPDIR" && \
>      env -u http_proxy -u https_proxy -u HTTP_PROXY -u HTTPS_PROXY \
>          -u ALL_PROXY -u all_proxy timeout -k 5 180 ./build.sh 16M'
> ```
> 要点：①凭据 `mima1234@127.0.0.1` / `1234`（阿龙本人授权）；②`env -u` 去掉所有连接变量，否则 arduino-cli 下载卡住；③`TMPDIR` 指到 `$HOME/build-tmp`；④默认**只编 16M**（`./build.sh 16M`），只有阿龙明说"全部编译/8M 也要"才跑全量；⑤编好后默认复制**一个** 16M merged 到 `/mnt/sdb1/esp32/bin/`（只删旧 `ats-mini*.bin`，别碰 `cn_ip.txt` 等），并报固件内嵌版本号（以刷机后板子 `/log` 的 `fw=` 为准，不用 strings 抓）。宏改动（如 HeapTrace 开关）才需要加 `clean`。详见 `ats-mini/实施规划.md` 第二十一节"SSH 编译通道"。

Arduino firmware for the ATS Mini ESP32-S3/SI4732 receiver.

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
- For user-visible firmware changes, edit an existing unreleased Towncrier fragment for the same feature in `changelog/`, or create one if none exists. Skip documentation changes, dependency bumps, and internal changes with no user-visible effect. See `pyproject.toml` for categories.
- Update documentation when user-facing behavior changes. Stay brief, use the existing writing style, avoid describing the implementation details.
- Report validation performed and any behavior needing hardware testing.
