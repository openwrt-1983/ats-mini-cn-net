# R677：第 1 次上传快照刷新（R676 + 8M/16M b671 + README 更新）

- 源码基线：R675/R676（严格 360k/s 令牌桶限速、64KB TCP 窗口 liblwip 安装到 arduino-cli 实际链接目录）。
- 编译：`./build.sh all` 全量编 8M + 16M，双变体 b671；app 3686080 B（8M 分区 3801088 OK）。
- 固件包（Release 附件，3 个）：
  - `ats-mini-cn-net_8M_20261215_091008.zip`（MD5 `21a9c82e19f666a28da5242e1f142fb7`）
  - `ats-mini-cn-net_16M_20261215_091008.zip`（MD5 `552b7cb1c75317b16556a563f7ead022`）
  - `MD5SUMS.txt`
- 每包 5 个带烧录地址的 bin：bootloader_0x000000 / partitions_0x008000 / boot_app0_0x00e000 / app_0x010000 / merged_0x000000，另带包内 MD5SUMS。
- README 更新版本快照与清单，移除“Release 附带 fujia.zip”等过时表述；仓库仍为私有，Release 先清空后重建。
