# R561 — /heap 增加逐任务栈高水位（板子实测）

- 背景：阿龙质疑内部堆 177KB 的源码推算清单加起来才 60KB，对不上。根因是板子 /heap 未对内部堆打 tag，任务栈这块大头只能推算。
- 关键事实：CONFIG_FREERTOS_USE_TRACE_FACILITY=y、USE_STATS_FORMATTING_FUNCTIONS=y，vTaskList() 可用；本核心 StackType_t=uint8_t，故 vTaskList 输出的剩余栈数字即字节数。
- 改法：HeapTrace.cpp include freertos/task.h，htReport() 末尾用独立 PSRAM 缓冲调 vTaskList() 追加 [逐任务栈] 段，输出每个任务名字/状态/优先级/剩余栈/序号，板子实测。
- 只加统计展示，不改任何播放/握手/内存布局逻辑。
