#ifndef PAGE_COMMON_H
#define PAGE_COMMON_H

#include "PageTemplate.h"

static const char pageStart[] PROGMEM = R"HTML(<!DOCTYPE HTML>
<HTML>
<HEAD>
  <META CHARSET="UTF-8">
  <META NAME="viewport" CONTENT="width=device-width, initial-scale=1.0">
  <TITLE>{{title}}</TITLE>
  <STYLE>
    /* Fixed box model everywhere: width:95% plus padding used to push inputs
       and textareas past the screen edge on phones (the "超出边框" look). */
    *, *::before, *::after { box-sizing: border-box; }
    HTML, BODY { margin: 0; padding: 0; width: 100%; max-width: 100%; }
    BODY { padding: 0 8px 8px; font-family: sans-serif; overflow-wrap: anywhere; }
    H1 { text-align: center; font-size: 1.4em; }
    /* Page-level text uses the same 768 px column as the tables, so nothing
       stretches edge-to-edge on a wide window. */
    BODY > H1, BODY > P, BODY > SMALL {
      max-width: 768px; margin-left: auto; margin-right: auto;
      padding-left: 0.6em; padding-right: 0.6em;
    }
    /* SMALL is inline by default, and max-width does not apply to inline
       boxes: the page intro then ran edge to edge (the "超纲" look). */
    BODY > SMALL { display: block; }
    BODY > P { margin-top: 0.8em; margin-bottom: 0.8em; }
    TABLE { width: 100%; max-width: 768px; border: 0px; margin-left: auto; margin-right: auto; }
    TH, TD { padding: 0.5em; word-break: break-word; overflow-wrap: anywhere; }
    .HEADING { background-color: #80A0FF; column-span: all; text-align: center; }
    TD.LABEL { text-align: right; }
    INPUT[type=text], INPUT[type=password], INPUT[type=number], SELECT {
      width: 100%; max-width: 100%; padding: 0.5em;
    }
    /* Long playlists / subscription lists use COLS=70 in the HTML; on a phone
       that is wider than the screen, so the width always follows the container. */
    TEXTAREA { width: 100%; max-width: 100%; padding: 0.5em; font-family: monospace; }
    INPUT[type=file] { max-width: 100%; }
    INPUT[type=submit], INPUT[type=button], BUTTON { max-width: 100%; }
    /* URLs and long words inside <CODE> must wrap instead of widening the page. */
    CODE { white-space: pre-wrap; word-break: break-all; }
    IMG { max-width: 100%; height: auto; }
    .CENTER { text-align: center; }
    /* 页脚信息：与正文表格同字号、同字重、同色；四行居中显示。 */
    .HEAP { text-align: center; margin: 1.5em 0.5em; overflow-wrap: anywhere; }
  </STYLE>
</HEAD>
<BODY STYLE="font-family: sans-serif;">
)HTML";

static const char pageEnd[] PROGMEM = R"HTML(
<FOOTER CLASS="HEAP">
  内部堆内存：已用 {{heap_used}} KiB / 空闲 {{heap_free}} KiB<BR>
  PSRAM：已用 {{psram_used}} KiB / 空闲 {{psram_free}} KiB<BR>
  CPU：频率 {{cpu_mhz}} MHz / 已用 {{cpu_used}} % / 空闲 {{cpu_free}} %<BR>
  网络：ssid {{net_ssid}} / 上传 {{net_up}}kb / 下载 {{net_down}}kb<BR>
  （页面生成时）
</FOOTER>
</BODY>
</HTML>
)HTML";

template<typename Out>
static void webNavigation(Out &out, const char *activePage)
{
  static const struct { const char *name; const char *path; } pages[] =
  {
    {"状态", "/"},
    {"存储电台", "/memory"},
    {"网络播放", "/netradio"},
    {"网络电视", "/nettv"},
    {"设置", "/config"},
    {"调试", "/debug"},   // R620: 堆统计钩子 + 音频输出接线集中页
    {"Wi-Fi", "/wifi"},
    {"升级", "/update"},
    {"补丁", "/patches"},
    {"导入EiBi", "/eibi"},
  };
  out += R"HTML(<P ALIGN="CENTER">)HTML";
  for(size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++)
  {
    // Plain spaces (not &nbsp;) so a narrow phone can wrap the list instead
    // of widening the page and showing a horizontal scrollbar.
    if(i) out += " | ";
    if(!strcmp(activePage, pages[i].path)) out += pages[i].name;
    else pageAppend(out, R"HTML(<A HREF="{{path}}">{{label}}</A>)HTML", {{"path", pages[i].path}, {"label", pages[i].name}});
  }
  out += "</P>";
}

#endif // PAGE_COMMON_H
