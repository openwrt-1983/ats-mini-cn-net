# R691 第 1 次上传刷新：R690 源码快照全量同步 + 8M/16M 固件 b677

- 本地 = 远端 = 带网络版本（NetStream.cpp/.h 全部跟踪），仓库保持私有。
- 版本号重置为 `ats-mini-cn-net`（不带 -1/-2/-3；迭代号只用于以后 Git 标签 / Release 标题）。
- 全量编译 8M / 16M（b677），打包两个带时间戳的 zip：`ats-mini-cn-net_8M_20261215_142312.zip`、`ats-mini-cn-net_16M_20261215_142312.zip`，包内 5 个带烧录地址 bin + 包内 MD5SUMS；Release 先清空旧内容后重新上传 3 个附件。
- README 更新到 R690 / b677 / 新时间戳：补 R677~R690 改动（WebDAV 连接内 UA 与数据胶囊探测按钮、WiFi 最强选网、Web 调试页优化、PSRAM 动态回收、水位自适应取流、暂停立即生效等），并补充多 Wi-Fi 自动选最强说明。
