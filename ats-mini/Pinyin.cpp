#include "Pinyin.h"
#include "PinyinData.h"

#include <ctype.h>
#include <string.h>

// Binary search the generated GB2312 table; -1 = not found.
static int pinyinLookup(uint16_t cp)
{
  int lo = 0;
  int hi = (int)pinyinCharCount - 1;
  while(lo <= hi)
  {
    const int mid = (lo + hi) >> 1;
    const uint16_t v = pinyinCharTable[mid].cp;
    if(v == cp) return((int)pinyinCharTable[mid].syl);
    if(v < cp) lo = mid + 1;
    else hi = mid - 1;
  }
  return(-1);
}

// Decode one UTF-8 character; returns its byte length (1 on a broken byte).
static int utf8Decode(const unsigned char *s, uint16_t *cp)
{
  if(s[0] < 0x80)
  {
    *cp = s[0];
    return(1);
  }
  if((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80)
  {
    *cp = (uint16_t)(((s[0] & 0x1F) << 6) | (s[1] & 0x3F));
    return(2);
  }
  if((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80)
  {
    *cp = (uint16_t)(((s[0] & 0x0F) << 12) |
                     ((s[1] & 0x3F) << 6) | (s[2] & 0x3F));
    return(3);
  }
  *cp = 0xFFFD;
  return(1);
}

static void pinyinBuild(const char *utf8, char *out, size_t outLen, bool heads)
{
  size_t n = 0;
  const unsigned char *p = (const unsigned char *)utf8;

  if(outLen == 0) return;

  while(p && *p)
  {
    uint16_t cp;
    const int len = utf8Decode(p, &cp);
    p += len;

    if(cp < 0x80)
    {
      if(isalpha((int)cp))
      {
        if(n + 1 >= outLen) break;
        out[n++] = (char)tolower((int)cp);
      }
      else if(isdigit((int)cp))
      {
        // 台名里的数字（958、993…）也保留，数字键盘才能搜到。
        if(n + 1 >= outLen) break;
        out[n++] = (char)cp;
      }
      continue;
    }

    const int syl = pinyinLookup(cp);
    if(syl < 0 || syl >= (int)pinyinSyllableCount) continue;
    const char *s = pinyinSyllableTable[syl];
    if(heads)
    {
      if(n + 1 >= outLen) break;
      out[n++] = s[0];
      continue;
    }
    const size_t slen = strlen(s);
    if(n + slen >= outLen) break;
    memcpy(out + n, s, slen);
    n += slen;
  }

  out[n] = '\0';
}

void pinyinOfName(const char *utf8, char *out, size_t outLen)
{
  pinyinBuild(utf8, out, outLen, false);
}

void pinyinHeads(const char *utf8, char *out, size_t outLen)
{
  pinyinBuild(utf8, out, outLen, true);
}

// 只取第一个字的完整拼音。台名开头是字母/数字时取这一整段（如 "RTI…"
// -> "rti"、"958…" -> "958"），输入 r / rt / 958 都能命中。
void pinyinFirstName(const char *utf8, char *out, size_t outLen)
{
  if(out == nullptr || outLen == 0) return;
  out[0] = '\0';
  if(utf8 == nullptr || !*utf8) return;

  uint16_t cp;
  utf8Decode((const unsigned char *)utf8, &cp);

  if(cp < 0x80)
  {
    if(isalnum((int)cp))
    {
      const char *p = utf8;
      size_t n = 0;
      while(*p && (unsigned char)*p < 0x80 && isalnum((int)*p) && n + 1 < outLen)
        out[n++] = (char)tolower((int)*p++);
      out[n] = '\0';
    }
    return;
  }

  const int syl = pinyinLookup(cp);
  if(syl < 0 || syl >= (int)pinyinSyllableCount) return;
  const char *s = pinyinSyllableTable[syl];
  size_t i = 0;
  while(i + 1 < outLen && s[i]) { out[i] = s[i]; i++; }
  out[i] = '\0';
}

// 多音字异读表：只收地名/台名里常见的几种。主读音仍由 PinyinData.h 决定，
// 这张表只在搜索时作为"第二种读音"参与匹配，不影响列表显示和其它调用。
static const struct { uint16_t cp; const char *syl; } kPolyphoneAlt[] = {
  {0x53A6, "xia"},    // 厦：厦门
  {0x91CD, "chong"},  // 重：重庆
  {0x516D, "lu"},     // 六：六安、六合
  {0x5355, "shan"},   // 单：单县
  {0x756A, "pan"},    // 番：番禺
  {0x94C5, "yan"},    // 铅：铅山
  {0x851A, "yu"},     // 蔚：蔚县
  {0x725F, "mu"},     // 牟：牟平
  {0x6DA1, "guo"},    // 涡：涡阳
  {0x4F1A, "kuai"},   // 会：会稽
};

void pinyinFirstAlt(const char *utf8, char *out, size_t outLen)
{
  if(out == nullptr || outLen == 0) return;
  out[0] = '\0';
  if(utf8 == nullptr || !*utf8) return;

  uint16_t cp;
  utf8Decode((const unsigned char *)utf8, &cp);
  for(size_t i = 0; i < sizeof(kPolyphoneAlt) / sizeof(kPolyphoneAlt[0]); i++)
  {
    if(kPolyphoneAlt[i].cp == cp)
    {
      const char *s = kPolyphoneAlt[i].syl;
      size_t n = 0;
      while(n + 1 < outLen && s[n]) { out[n] = s[n]; n++; }
      out[n] = '\0';
      return;
    }
  }
}
