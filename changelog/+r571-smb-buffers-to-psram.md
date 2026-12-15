# R571 (2026-12-12) SMB 客户端缓冲从内部堆挪到外部堆 PSRAM

## 背景
阿龙要求：内部堆（SRAM）能挪到外部堆（PSRAM）的缓冲全都挪走，尽量少占内部堆。
查证三条播放路径后确认：WebDAV 正文、推流 TLS、电视帧/延迟队列、台表等大块
在 R191/R221/R505 早已钉死 PSRAM；唯一漏网的是 **SMB 网盘**——它走独立库
TinySMB，收发缓冲用普通 `std::vector`（默认分配器=内部堆），播完还全局常驻。

## 改动（2 个库头文件，内部堆 SRAM → 外部堆 PSRAM，均非任务栈）
- `libraries/TinySMB/src/smb-client/SMBClient.h`：成员 `req/rx`、`Handle` 的
  `rbuf/wbuf/entries`，以及局部 `resp/data/token` 等 `std::vector` → 库自带
  `PsramVector`（`PsramAllocator`，底层 `heap_caps_malloc(MALLOC_CAP_SPIRAM)`）。
- `libraries/TinySMB/src/smb-client/SMBNtlmClient.h`：`negotiateMsg/challengeMsg`
  及局部/返回 vector → `PsramVector`；补 `extern` 包含 `SMBAlloc.h`。
- 编译修复：`field()` / `writeVersion()` 的 `Writer<>&` 改为模板 `Writer<Vec>&`，
  否则 NTLM 缓冲换成 PsramVector 后 Writer 类型不匹配（首次编译报 301 行错）。

## 安全边界
- 库作者已备好 `PsramAllocator`（注释 R224「严禁回退内部堆」），Writer 也是
  模板化、注释明写支持非默认分配器——改造路径是库作者预留的。
- 挪的是纯**数据缓冲**，非任务栈。项目血泪教训 R496：任务栈挪 PSRAM 在写
  Flash 关 cache 时会 panic；数据缓冲不受此限（台表/sRestoreChunk 早钉 PSRAM）。
- `PsramAllocator` 分配失败会 abort（不回退内部堆）。当前 PSRAM 空闲充足，
  缓冲总量约 280KB，风险不存在。
- 保留 `PsramVector<std::string>` 的元素内部小字符串仍走内部堆；只搬 backing
  storage，收益来自大块 uint8_t 收发缓冲。

## 编译/分发
- 本机 SSH clean 全量重编 16M（改库头必须 clean），REMOTE_EXIT=0，2m40s，
  仅项目原有 Web.cpp:2185 warning。Sketch 3740027B，Global vars 139844B（不变，
  缓冲在 PSRAM 不占内部堆）。
- 产物 **b544**：merged MD5 `a3ba022eb2598deaa162b144f8c37924`，16,777,216B；
  复制 `/mnt/sdb1/esp32/bin/ats-mini_16M-b544-smb2psram.merged.bin` 两端一致。
- 钩子保持开（HeapTrace.h 的 HEAP_TRACE_ENABLED=1），刷机后可用 /heap 验证。
- 固件内嵌版本戳以刷机后板子 /log 的 fw= 为准，本次未上机不报具体值。
- 源码 commit：f1446e6（改动）+ a017b94（编译修复）+ build-tag b545。

## 待阿龙刷机验证
1. 刷 b544 → /log 确认 fw 正常启动、无 panic。
2. 播一首 SMB 网盘文件（伍佰-爱你一万年.mp3），对比内部堆空闲：
   R571 前应掉到 ~32KB（SMB 缓冲压内部堆），R571 后应明显少掉。
3. /heap 看内部堆"未归类"是否减少；播放/换台/停止全流程无崩溃无破音。
