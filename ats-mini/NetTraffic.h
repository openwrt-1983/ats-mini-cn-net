#ifndef NET_TRAFFIC_H
#define NET_TRAFFIC_H

#include <Arduino.h>

// R624（2026-12-13）：WiFi 网络收发速率统计，供 Web 页脚与 /log 显示。
// 平台 lwIP 未编 MIB2 字节计数、esp_netif/WiFi 库也无流量 API（官方头核实），
// 故在 lwIP 默认 netif 的 input(收)/linkoutput(发) 上包一层计数。
//
// 设计原则（阿龙"别埋雷"）：
//   1. 只统计字节数，绝不改动/拦截/丢弃任何包——包装函数原样透传给原指针；
//   2. 全程静态变量，零动态分配，不碰内部堆(SRAM)/外部堆(PSRAM)；
//   3. NET_TRAFFIC_ENABLE=0 时所有函数变空操作，彻底关闭；
//   4. 每秒算一次 KB/s；断开/无 netif 时速率自然归零。

#ifndef NET_TRAFFIC_ENABLE
#define NET_TRAFFIC_ENABLE 1
#endif

// setup() 里调用一次：包装默认 netif 的收发函数指针（幂等）。
void netTrafficBegin();

// loop() 里每秒调用一次：刷新 rx/tx 字节差 -> KB/s，并按低频写 /log。
void netTrafficTick();

// 读取最近一秒的速率（KB/s），Web 页脚用。
uint32_t netTrafficUpKbps();    // 上传 = 设备发出(tx)
uint32_t netTrafficDownKbps();  // 下载 = 设备收到(rx)

#endif // NET_TRAFFIC_H
