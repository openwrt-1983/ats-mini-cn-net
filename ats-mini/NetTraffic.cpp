// R624（2026-12-13）NetTraffic.cpp — 见 NetTraffic.h 说明。
// R625：按阿龙要求去掉 /log 里的网速日志输出，只保留网页页脚显示与速率统计。
#include "NetTraffic.h"

#if NET_TRAFFIC_ENABLE

// lwIP 头自带 extern "C" 保护，C++ 里可直接包含。
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/err.h"

// 默认 netif（WiFi STA/AP 走它）。可能为 nullptr（尚未联网），需判空。
extern "C" struct netif *netif_default;

namespace {

volatile uint32_t s_rxBytes = 0;   // 累计收到字节（下载）
volatile uint32_t s_txBytes = 0;   // 累计发出字节（上传）

uint32_t s_lastRx = 0, s_lastTx = 0, s_lastMs = 0;
uint32_t s_rxKbps = 0, s_txKbps = 0;

// 原函数指针（保存后透传）
netif_input_fn      s_origInput = nullptr;
netif_linkoutput_fn s_origLinkOutput = nullptr;
struct netif       *s_hookedNetif = nullptr;  // 当前已 hook 的 netif（幂等 + 换网卡检测）
bool                s_begun = false;

// 收包：所有进入协议栈的 IP 包（含 TCP/UDP/ICMP），p->tot_len 是全包字节。
err_t wrappedInput(struct pbuf *p, struct netif *inp)
{
  if(p) __sync_add_and_fetch(&s_rxBytes, (uint32_t)p->tot_len);
  if(s_origInput) return s_origInput(p, inp);
  return ERR_IF;
}

// 发包：所有送到底层驱动的帧字节。
err_t wrappedLinkOutput(struct netif *netif, struct pbuf *p)
{
  if(p) __sync_add_and_fetch(&s_txBytes, (uint32_t)p->tot_len);
  if(s_origLinkOutput) return s_origLinkOutput(netif, p);
  return ERR_IF;
}

} // namespace

void netTrafficBegin()
{
  if(s_begun) return;
  s_begun = true;
  s_lastMs = millis();
  // 首次可能还没建 netif（联网前），留到 tick 里重试挂接。
}

void netTrafficTick()
{
  const uint32_t now = millis();

  // 挂接 / 换网卡检测：netif 重建后指针会变，重新 hook 新的默认网卡。
  struct netif *n = netif_default;
  if(n && n != s_hookedNetif)
  {
    // R647 审查修复：L19 —— netif 重建/复活场景的防自递归保护。WiFi 重启时
    // netif_default 会短暂变 NULL，上面释放分支把 s_hookedNetif 清空；但同一块
    // esp_netif 结构可能带着我们已装好的 wrapper 复活（input 仍是 wrappedInput）。
    // 此时若照常把它存进 s_origInput 再包一层，wrappedInput 调 s_origInput
    // (=它自己) 就成无限递归爆栈。挂钩前先检查：指针已是我们的 wrapper 就不再
    // 包，只刷新登记（原 s_origInput 里存着真正的原始回调，不能覆盖丢失）。
    if(n->input == wrappedInput || n->linkoutput == wrappedLinkOutput)
    {
      s_hookedNetif = n;   // 已是挂钩态：不重包、不覆盖已保存的原函数指针
    }
    else
    {
      s_origInput      = n->input;
      s_origLinkOutput = n->linkoutput;
      // 只在原指针有效时才包，避免链式重复包装。
      if(s_origInput && s_origLinkOutput)
      {
        n->input      = wrappedInput;
        n->linkoutput = wrappedLinkOutput;
        s_hookedNetif = n;
      }
    }
  }
  else if(!n && s_hookedNetif)
  {
    // 网卡被释放：停止在那块卡上统计，防止 use-after-free。
    s_hookedNetif = nullptr;
  }

  // 每秒算一次 KB/s（字节差 / 1024 / 秒数）。
  uint32_t dt = now - s_lastMs;
  if(dt >= 1000)
  {
    uint32_t rx = __sync_add_and_fetch(&s_rxBytes, 0);
    uint32_t tx = __sync_add_and_fetch(&s_txBytes, 0);
    uint32_t drx = rx - s_lastRx;   // 无符号减法天然防回绕
    uint32_t dtx = tx - s_lastTx;
    s_rxKbps = (drx / 1024U) * 1000U / dt;
    s_txKbps = (dtx / 1024U) * 1000U / dt;
    s_lastRx = rx;
    s_lastTx = tx;
    s_lastMs = now;
  }

  // R625: 不再往 /log 写网速（阿龙要求，抓数据不靠日志看）。
  // 速率仍每秒更新，供 netTrafficUpKbps()/netTrafficDownKbps() 给网页页脚显示。
}

uint32_t netTrafficUpKbps()   { return s_txKbps; }
uint32_t netTrafficDownKbps() { return s_rxKbps; }

#else // NET_TRAFFIC_ENABLE == 0

void netTrafficBegin() {}
void netTrafficTick() {}
uint32_t netTrafficUpKbps()   { return 0; }
uint32_t netTrafficDownKbps() { return 0; }

#endif // NET_TRAFFIC_ENABLE
