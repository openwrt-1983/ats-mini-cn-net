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
