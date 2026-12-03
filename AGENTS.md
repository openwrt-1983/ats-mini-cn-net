# AGENTS.md

> **开工前必读 `ats-mini/实施规划.md`（问题台账）。** 这是用户在 2026-11-25 定下的硬流程：
> ① 任何改动前，先把你打算改的问题登记进台账（编号、现象、验收标准）；
> ② 一次只改一条，回复里说明改的是第几条；
> ③ 改完、编译完，主动问用户「第 N 条解决了吗？」；
> ④ 只有用户明确回答“解决了”，才把该条改成「已解决」并写日期/改动位置/提交号；
> ⑤ 台账末尾「已否决的方案」不得重做，也不得换个方向再做一遍。
> ⑥ **每轮回答新问题之前，先把所有「待确认」条目逐条追问「第 N 条解决了吗？」**；用户没明确回答就下一轮继续问，一轮不落，直到他回答（详见台账规则 8 与「待追问清单」）。
> ⑦ **术语约定（2026-12-03 阿龙立）**：阿龙说的「控制器」与「编码器」是同一个东西（旋钮编码器）；「控制器旋转」= 编码器旋转，「控制器点 / 按」= 编码器按下确认。详见 `ats-mini/实施规划.md` 置顶沟通规矩。
> 阅读顺序：本文件 → `ats-mini/实施规划.md` → `docs/source/development.md`。
> **每天第一次对话（2026-12-03 阿龙立，规则 31）**：先按上述顺序通读一遍规矩 + 实施规划里的进度快照/待确认清单/已解决索引/已否决方案，把要点记进当天日志，再回答或动手；同一天后续对话不必重复通读。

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
