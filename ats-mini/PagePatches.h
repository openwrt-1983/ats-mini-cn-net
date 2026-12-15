#ifndef PAGE_PATCHES_H
#define PAGE_PATCHES_H

#include <Arduino.h>

static const char pagePatchesTitle[] PROGMEM = "ATS-Mini SI4732 补丁（实验性）";

static const char pagePatches[] PROGMEM = R"HTML(<H1>{{title}}</H1>
{{{navigation}}}
{{{busy}}}
<FORM METHOD="POST" ACTION="/patches">
  <INPUT TYPE="HIDDEN" NAME="action" VALUE="select">
  <TABLE COLUMNS="2">
    <TR><TH COLSPAN="2" CLASS="HEADING">当前补丁组</TH></TR>
    <TR><TD CLASS="LABEL"><LABEL FOR="patchslot">补丁组</LABEL></TD><TD><SELECT ID="patchslot" NAME="slot" {{disabled}}>{{{options}}}</SELECT></TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING"><INPUT TYPE="SUBMIT" VALUE="应用" {{disabled}}></TH></TR>
  </TABLE>
</FORM>
{{{sets}}}
{{{ipwhite}}}
)HTML";

static const char pagePatchesBusy[] PROGMEM = R"HTML(<TABLE COLUMNS="1"><TR><TD CLASS="CENTER">补丁请求正在处理中。</TD></TR></TABLE>)HTML";

static const char pagePatchSet[] PROGMEM = R"HTML(<FORM METHOD="POST" ACTION="/patches" ENCTYPE="multipart/form-data">
  <!-- Slot and action must precede the file for upload callbacks. -->
  <INPUT TYPE="HIDDEN" NAME="slot" VALUE="{{slot}}">
  <INPUT TYPE="HIDDEN" NAME="action" VALUE="upload">
  <TABLE COLUMNS="2">
    <TR><TH COLSPAN="2" CLASS="HEADING">{{name}}</TH></TR>
    <TR><TD CLASS="LABEL">已安装补丁</TD><TD>{{installed}}</TD></TR>
    <TR><TD CLASS="LABEL"><LABEL FOR="patchmode{{slot}}">模式</LABEL></TD><TD><SELECT ID="patchmode{{slot}}" NAME="mode" {{disabled}}>{{{options}}}</SELECT></TD></TR>
    <TR>
      <TD CLASS="LABEL"><LABEL FOR="patchfile{{slot}}">上传补丁</LABEL></TD>
      <TD><INPUT TYPE="FILE" ID="patchfile{{slot}}" NAME="patch" ACCEPT=".bin" {{disabled}}><BR><SMALL>每次一个 .bin 文件；最大 32 KiB</SMALL></TD>
    </TR>
    {{{delete}}}
    <TR><TH COLSPAN="2" CLASS="HEADING"><INPUT TYPE="SUBMIT" VALUE="保存" {{disabled}}></TH></TR>
  </TABLE>
</FORM>
)HTML";

static const char pagePatchDelete[] PROGMEM = R"HTML(<TR><TD CLASS="LABEL"><LABEL FOR="patchdelete{{slot}}">删除补丁组</LABEL></TD><TD><INPUT TYPE="CHECKBOX" ID="patchdelete{{slot}}" NAME="delete" VALUE="on" {{disabled}}></TD></TR>)HTML";

static const char pagePatchOption[] PROGMEM = R"HTML(<OPTION VALUE="{{value}}" {{selected}}>{{label}}</OPTION>)HTML";

// R462: 删除补丁组下方的国内 IP 白名单管理（上传 / 删除 / 条数显示）
static const char pagePatchIpWhite[] PROGMEM = R"HTML(<FORM METHOD="POST" ACTION="/patches" ENCTYPE="multipart/form-data">
  <INPUT TYPE="HIDDEN" NAME="action" VALUE="ipwhite">
  <TABLE COLUMNS="2">
    <TR><TH COLSPAN="2" CLASS="HEADING">国内 IP 白名单</TH></TR>
    <TR><TD CLASS="LABEL">已上传 IP 组</TD><TD>{{count}}</TD></TR>
    <TR><TD CLASS="LABEL"><LABEL FOR="ipfile">上传 IP 白名单</LABEL></TD>
      <TD><INPUT TYPE="FILE" ID="ipfile" NAME="ipfile" ACCEPT=".txt"><BR><SMALL>每行一条 CIDR（如 1.1.8.0/24），最大 256 KiB</SMALL></TD></TR>
    {{{delete}}}
    <TR><TH COLSPAN="2" CLASS="HEADING"><INPUT TYPE="SUBMIT" VALUE="上传"></TH></TR>
  </TABLE>
</FORM>
<TABLE COLUMNS="2">
  <TR><TH COLSPAN="2" CLASS="HEADING">白名单下载源（长期更新，下载后自己上传）</TH></TR>
  <TR><TD CLASS="LABEL">gaoyifan 运营商表<BR><SMALL>BGP · 每天更新 · 纯 CIDR · 与你样例同源</SMALL></TD>
    <TD><A HREF="https://raw.githubusercontent.com/gaoyifan/china-operator-ip/ip-lists/china.txt" TARGET="_blank">GitHub 原链</A><BR>
        <A HREF="https://cdn.jsdelivr.net/gh/gaoyifan/china-operator-ip@ip-lists/china.txt" TARGET="_blank">jsDelivr 国内镜像</A></TD></TR>
  <TR><TD CLASS="LABEL">fcshark 路由表<BR><SMALL>每天 06:00 更新 · 纯 CIDR</SMALL></TD>
    <TD><A HREF="https://cdn.jsdelivr.net/gh/fcshark-org/route-list@release/china_ipv4.txt" TARGET="_blank">jsDelivr（国内快）</A><BR>
        <A HREF="https://raw.githubusercontent.com/fcshark-org/route-list/release/china_ipv4.txt" TARGET="_blank">GitHub 原链</A></TD></TR>
  <TR><TD CLASS="LABEL">chnroutes2<BR><SMALL>BGP · 每小时更新 · 前两行 # 注释要删掉</SMALL></TD>
    <TD><A HREF="https://cdn.jsdelivr.net/gh/misakaio/chnroutes2@master/chnroutes.txt" TARGET="_blank">jsDelivr 国内镜像</A><BR>
        <A HREF="https://raw.githubusercontent.com/misakaio/chnroutes2/master/chnroutes.txt" TARGET="_blank">GitHub 原链</A></TD></TR>
</TABLE>)HTML";

static const char pagePatchIpWhiteDelete[] PROGMEM = R"HTML(<TR><TD CLASS="LABEL"><LABEL FOR="ipdelete">删除 IP 组</LABEL></TD><TD><INPUT TYPE="CHECKBOX" ID="ipdelete" NAME="ipdelete" VALUE="on"></TD></TR>)HTML";

#endif // PAGE_PATCHES_H
