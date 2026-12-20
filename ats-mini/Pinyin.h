#ifndef PINYIN_H
#define PINYIN_H

#include <stddef.h>

//
// Toneless pinyin for the station names, used by the 电台搜索 page.
//
// Names are UTF-8. Hanzi are looked up in the GB2312 table generated into
// PinyinData.h; ASCII letters pass through in lower case, everything else
// (digits, punctuation, spaces) is dropped, so the two forms stay aligned
// with the on-screen names.
//

// Full pinyin, syllables concatenated: 北京音乐广播 -> "beijingyinyueguangbo".
void pinyinOfName(const char *utf8, char *out, size_t outLen);

// First letter of every character: 北京音乐广播 -> "bjyygb".
void pinyinHeads(const char *utf8, char *out, size_t outLen);

// Pinyin of the first character only: 日照交通广播 -> "ri",
// 北京音乐广播 -> "bei". ASCII letters/digits pass through as one char.
// Returns an empty string when the first character is not translatable.
void pinyinFirstName(const char *utf8, char *out, size_t outLen);

// 第一个字的另一种常见读音（多音字），没有则返回空串：
// 厦 -> "xia"（厦门）、重 -> "chong"（重庆）……搜索时主读音和异读任一命中即可。
void pinyinFirstAlt(const char *utf8, char *out, size_t outLen);

#endif // PINYIN_H

// g16: 拼音音节 -> 最多 4 个候选汉字（GB2312 同音节，按表序）。
void pinyinCandidates(const char *syl, char *out, size_t outLen, int offset = 0);  // g21: offset=分页起点
bool pinyinCandidatesHasMore(const char *syl, int offset);   // g76: 分页专用——offset 处还有候选吗
// g79: 按页取候选（全局去重后切片），返回该拼音的候选总数；页号越界时 out 为空。
int  pinyinCandidatesPage(const char *syl, int page, char *out, size_t outLen);

// g16 联想：末字开头 → 最多 4 个双字词组（山东/山西…）。
void pinyinAssocFor(const char *firstUtf8, char *out, size_t outLen);

// g51：电台名字序联想——末字 → 常连的下一个字（最多 4 个，全国台名 bigram）。
void stationNextChars(const char *lastCharUtf8, char *out, size_t outLen);
