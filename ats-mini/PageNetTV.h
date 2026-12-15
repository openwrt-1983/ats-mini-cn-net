#ifndef PAGE_NETTV_H
#define PAGE_NETTV_H

#include <Arduino.h>

static const char pageNetTVTitle[] PROGMEM = "ATS-Mini 网络电视";

// 与 /netradio 用同一套页面模板：顶部导航保持在原位，配置内容在下方表格框里。
static const char pageNetTV[] PROGMEM = R"HTML(<H1>{{title}}</H1>
{{{navigation}}}
<FORM ACTION="/nettv" METHOD="POST">
  <TABLE COLUMNS="2">
    <TR><TH COLSPAN="2" CLASS="HEADING">网络电视 · 频道列表</TH></TR>
    <TR><TD COLSPAN="2">
      <SMALL>
        每行四段，用英文竖线分隔：<CODE>分组|频道名|视频URL|音频URL</CODE>。
        声音已随 <CODE>/av</CODE> 同一条流过来，音频 URL 留空即可（末尾的 <CODE>|</CODE> 要保留）：<BR>
        <CODE>央视|央视一套|http://192.168.1.100:6666/cctv1/av|</CODE><BR>
        <CODE>央视|央视二套|http://192.168.1.100:6666/cctv2/av|</CODE><BR>
        <CODE>卫视|山东卫视|http://192.168.1.100:6666/sd/av|</CODE><BR>
        URL 是 OP 路由器推流包（源码根目录 <CODE>esp32-iptv-openwrt/</CODE>）推出的单连接 <CODE>/av</CODE> 地址。<BR>
        <B>http / https 自适应</B>：URL 写 <CODE>http://</CODE> 走明文（局域网路由器 6666），写
        <CODE>https://</CODE> 自动走 TLS（不写端口默认 443，可显式带端口）。自建服务器用自签证书也能连
        （跳过证书校验）。例：<CODE>央视|央视一套|https://tv.example.com/cctv1/av|</CODE><BR>
        结尾必须是 <CODE>/av</CODE>（不是 <CODE>/video</CODE>），http 端口按路由器实际推流端口填（v13.1 为 6666）。<BR>
        <B>画面尺寸</B>：按源视频比例自适应，<B>最宽不超过 280px、最高不超过 170px</B>（由推流端脚本控制，这里不用填）；小源不放大，播放器自动等比居中。<BR>
        接收机上「网络播放 → 网络电视」里按分组、频道两级选择，点频道后重新画一个窗口：左边菜单、右边画面；保存即时生效，不用重启。空列表恢复默认单频道。详见 <CODE>docs/网络电视-实施规划.md</CODE>。
      </SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">频道列表</TD><TD>
      <TEXTAREA NAME="list" ROWS="14" COLS="70">{{channels}}</TEXTAREA>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING"><INPUT TYPE="SUBMIT" VALUE="保存"></TH></TR>
  </TABLE>
</FORM>
)HTML";

#endif // PAGE_NETTV_H
