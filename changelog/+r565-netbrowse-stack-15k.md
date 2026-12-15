# R565 — netbrowse 任务栈 10KB→15KB（WebDAV 握手保稳定）

- **背景**：阿龙问 WebDAV 那个 netbrowse 栈（列目录）设 15KB 行不行。
- **为什么动**：netbrowse 列目录走 HTTPS WebDAV 时 `WiFiClientSecure` + mbedTLS 握手吃栈很深，R313 实证（NetStream.cpp:1566）10KB 撑不住握手会 panic 重启。之前 R247 把 20KB→10KB 的依据是"实测只用 2.6KB"，但那条数据是 Samba（smbList）场景，不是 HTTPS 握手，不能证明 WebDAV 安全。
- **改动**：`NetShare.cpp:1441` `browseWorker` 创建栈 10240→15360（15KB）。
- **代价**：多占 5KB 内部堆，与近期"省内部堆"目标相反——按阿龙明确要求执行，优先 WebDAV 稳定。
- **栈仍放内部 RAM**：不能挪 PSRAM（nsCacheSave 写 LittleFS 关 cache 会切断 PSRAM 栈 → panic，R102/R247）。
- **待办**：编译 + 刷机后压测 HTTPS WebDAV 列目录/读文件不 panic。
