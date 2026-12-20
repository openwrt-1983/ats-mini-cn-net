#ifndef PSRAM_BUDGET_H
#define PSRAM_BUDGET_H

#include <stddef.h>
#include <esp_heap_caps.h>

// R682(2026-12-15) 外部堆(PSRAM)弹性分配的统一预算判断。
// 目的：大块缓冲不再开机写死占用，而是"用到才分、退出就还"；每次分配前
// 先看当前空闲/最大连续块，并强制留出安全余量，避免把 PSRAM 吃光导致
// 后续 TLS/AAC/解码器/Web 页面分配失败（那才是真会出问题的）。
// 注意：这里只做"能不能分"的判断，实际分配仍由调用方用 htMalloc/ps_malloc 做。

static constexpr size_t PSRAM_SAFETY_RESERVE = 512u * 1024u;   // 分完至少留给系统的余量

static inline size_t psramFreeBytes()
{
  return heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static inline size_t psramLargestBlockBytes()
{
  return heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

// 能否安全分配 bytes：空闲够、最大连续块够，且分完剩余 >= reserve。
static inline bool psramCanAlloc(size_t bytes, size_t reserve = PSRAM_SAFETY_RESERVE)
{
  if(bytes == 0) return false;
  const size_t freeB = psramFreeBytes();
  if(freeB < bytes || (freeB - bytes) < reserve) return false;
  return psramLargestBlockBytes() >= bytes;
}

// 在 [minBytes, wantBytes] 内按当前可用 PSRAM 夹出能安全分配的字节数
// （向下 4KB 对齐）。连 minBytes 都放不下返回 0，由调用方走降级/跳过分支。
static inline size_t psramClampSize(size_t wantBytes, size_t minBytes,
                                    size_t reserve = PSRAM_SAFETY_RESERVE)
{
  if(wantBytes < minBytes) wantBytes = minBytes;
  const size_t freeB = psramFreeBytes();
  size_t avail = (freeB > reserve) ? (freeB - reserve) : 0;
  const size_t largest = psramLargestBlockBytes();
  if(avail > largest) avail = largest;
  size_t want = (wantBytes < avail) ? wantBytes : avail;
  want &= ~(size_t)0xFFFu;                 // 4KB 对齐
  if(want < minBytes) return 0;
  return psramCanAlloc(want, reserve) ? want : 0;
}

#endif // PSRAM_BUDGET_H
