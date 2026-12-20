#ifndef PAGE_TEMPLATE_H
#define PAGE_TEMPLATE_H

#include <Arduino.h>
#include <initializer_list>
#include <esp_heap_caps.h>

// R222（阿龙长期规矩：能放 PSRAM 的就放 PSRAM）：整页 HTML 渲染缓冲。
// 原 String page 在内部堆反复 realloc，大配置页（6 个大 textarea + 整页模板）
// 一次能向内部堆申请几百 KB，播放时把音频链路的干净块吃光 -> 卡。
// PsPageBuf 全程 PSRAM 翻倍扩容，渲染零内部堆分配。
struct PsPageBuf
{
  char *p = nullptr;
  size_t len = 0, cap = 0;
  bool fail = false;
  // R706: true from render start until the asynchronous HTTP response is
  // destroyed. A busy slot must never be reused by another refresh.
  bool inUse = false;
  ~PsPageBuf() { if(p) free(p); }
  void reserve(size_t need)
  {
    if(fail || need <= cap) return;
    size_t nc = cap ? cap : 4096;
    while(nc < need) nc *= 2;
    char *np = (char *)heap_caps_realloc(p, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!np) { fail = true; return; }
    p = np; cap = nc;
  }
  void add(const char *s, size_t n)
  {
    if(fail || !n) return;
    reserve(len + n + 1);
    if(fail) return;
    memcpy(p + len, s, n);
    len += n; p[len] = 0;
  }
  void add(const char *s) { add(s, strlen(s)); }
  void add(char c) { add(&c, 1); }
  // R224: fragment 回调统一写 PsPageBuf，补齐 String 常用的 += 语法，
  // 这样片段渲染不再先攒一份内部堆 String 再拷进 PSRAM。
  void operator+=(const char *s) { add(s); }
  void operator+=(const __FlashStringHelper *s)
  {
    const char *q = reinterpret_cast<const char *>(s);
    add(q, strlen_P(q));
  }
  void operator+=(const String &s) { add(s.c_str(), s.length()); }
  void operator+=(char c) { add(c); }
  void operator+=(int v) { char b[16]; snprintf(b, sizeof(b), "%d", v); add(b); }
  void operator+=(unsigned v) { char b[16]; snprintf(b, sizeof(b), "%u", v); add(b); }
  void operator+=(long v) { char b[24]; snprintf(b, sizeof(b), "%ld", v); add(b); }
  void operator+=(unsigned long v) { char b[24]; snprintf(b, sizeof(b), "%lu", v); add(b); }
  void concat(const char *s, size_t n) { add(s, n); }
  size_t length() const { return len; }
  const char *c_str() const { return p ? p : ""; }
};

struct PageValue
{
  const char *name;
  // Borrowed for the synchronous render call; never retain these references.
  const String *value;      // 小值：借用 String
  const char *raw;          // R222 大值：借用 PSRAM 缓冲
  size_t rawLen;
  PageValue(const char *n, const String &v) : name(n), value(&v), raw(nullptr), rawLen(0) {}
  PageValue(const char *n, const char *r, size_t l) : name(n), value(nullptr), raw(r), rawLen(l) {}
  size_t length() const { return value ? value->length() : rawLen; }
  char at(size_t i) const { return value ? (*value)[i] : raw[i]; }
};

// A borrowed callback, invoked synchronously at a triple-brace placeholder.
// Like PageValue, use this only within the render call; it owns no captured data.
struct PageFragment
{
  const char *name;
  const void *context;
  // R224: 片段回调直接写 PSRAM 缓冲。旧版写 String tmp，每个 fragment
  // （/memory 的 99 行 × 波段/模式选项）都在内部堆重新分配+搬迁一次。
  void (*append)(PsPageBuf &, const void *);

  template<typename Render>
  PageFragment(const char *name, const Render &render) :
    name(name), context(&render), append([](PsPageBuf &out, const void *context) {
      (*static_cast<const Render *>(context))(out);
    }) {}
};

static void pageReserve(String &out, size_t additional)
{
  // Leave room for adjacent fragments instead of reallocating for every option.
  size_t capacity = out.length() + additional;
  out.reserve((capacity + 1023) & ~size_t(1023));
}

static void pageReserve(PsPageBuf &out, size_t additional)
{
  out.reserve(out.length() + additional + 1024);
}

// R222: emit 重载 —— 模板渲染对 String / PsPageBuf 用同一套代码
static inline void pageEmit(String &out, const char *s, size_t n) { out.concat(s, n); }
static inline void pageEmit(PsPageBuf &out, const char *s, size_t n) { out.add(s, n); }
static inline void pageEmit1(String &out, char c) { out += c; }
static inline void pageEmit1(PsPageBuf &out, char c) { out.add(c); }

// Values are escaped for HTML text and quoted attributes. Triple braces are
// reserved for trusted HTML fragments, never for unescaped user input.
// R222: templated so the exact same logic renders into internal-String (small
// pages) or PSRAM PsPageBuf (large config pages), no duplicated renderer.
template<typename Out>
static void pageAppend(Out &out, const char *text, std::initializer_list<PageValue> values = {},
                       std::initializer_list<PageFragment> fragments = {})
{
  size_t additional = strlen(text);
  for(const auto &item : values) additional += item.length();
  pageReserve(out, additional);

  auto emit = [&](const char *s, size_t n) { pageEmit(out, s, n); };
  auto emit1 = [&](char c) { pageEmit1(out, c); };

  while(*text)
  {
    const char *open = strstr(text, "{{");
    if(!open) { emit(text, strlen(text)); break; }
    emit(text, open - text);
    bool raw = open[2] == '{';
    const char *name = open + (raw? 3 : 2);
    const char *close = strstr(name, raw? "}}}" : "}}");
    if(!close) { emit(open, strlen(open)); break; }
    text = close + (raw? 3 : 2);

    auto matches = [&](const char *key) {
      return(strlen(key) == (size_t)(close - name) && !strncmp(key, name, close - name));
    };
    const PageFragment *fragment = nullptr;
    if(raw)
      for(const auto &item : fragments)
        if(matches(item.name)) { fragment = &item; break; }
    if(fragment)
    {
      // R224: 直接渲染进目标缓冲（PSRAM 或 String），不再经过内部堆临时 String。
      fragment->append(out, fragment->context);
      continue;
    }

    const PageValue *value = nullptr;
    for(const auto &item : values)
      if(matches(item.name))
      {
        value = &item;
        break;
      }
    // Leave unknown placeholders visible to make template mistakes apparent.
    if(!value) { emit(open, text - open); continue; }
    if(raw) { emit(value->raw ? value->raw : value->value->c_str(), value->length()); continue; }
    for(size_t i=0 ; i<value->length() ; i++)
    {
      switch(value->at(i))
      {
        case '&': emit("&amp;", 5); break;
        case '<': emit("&lt;", 4); break;
        case '>': emit("&gt;", 4); break;
        case '"': emit("&quot;", 6); break;
        case '\'': emit("&#39;", 5); break;
        default: emit1(value->at(i)); break;
      }
    }
  }
}

#endif // PAGE_TEMPLATE_H
