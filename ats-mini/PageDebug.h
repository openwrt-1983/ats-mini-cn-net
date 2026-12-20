#ifndef PAGE_DEBUG_H
#define PAGE_DEBUG_H

#include <Arduino.h>

static const char pageDebugTitle[] PROGMEM = "ATS-Mini 调试";

// R620: 独立调试页，集中两样排障用的设置：堆统计调试钩子 + 音频输出接线。
// 原件（设置页的钩子、网络播放页的接线）都保留，本页是集中入口，不删原处。
static const char pageDebug[] PROGMEM = R"HTML(<H1>{{title}}</H1>
{{{navigation}}}
<DIV CLASS="CENTER" STYLE="max-width:768px;margin-left:auto;margin-right:auto">
<H2>重启设备</H2>
<SMALL>和接收机的「主菜单 → 软重启」是同一件事：先保存配置、停掉网络播放，再重启。设置、电台列表、收藏都不会丢。</SMALL>
<FORM ACTION="/netradio" METHOD="POST"
      ONSUBMIT="return confirm('现在重启？\n\n接收机会断开约 10 秒，然后自动回来，设置不会丢。');">
  <INPUT TYPE="HIDDEN" NAME="reboot" VALUE="1">
  <INPUT TYPE="SUBMIT" VALUE="重启设备">
</FORM>
</DIV>
<P>本页把排查问题最常用的两项设置放在一起：<B>堆统计调试钩子</B>和<B>音频输出接线</B>。改完点最下面的「保存并重启」，设置先写好，约 2 秒后接收机自动软件重启生效，约 10 秒后回来。</P>
<HR STYLE="border:2px solid #0066cc;margin:20px 0">
<FORM ACTION="/debug" METHOD="POST">
  <TABLE COLUMNS="2">
    <TR><TH COLSPAN="2" CLASS="HEADING">堆统计调试钩子</TH></TR>
    <TR><TD CLASS="LABEL">堆统计</TD><TD><INPUT TYPE="CHECKBOX" NAME="heaptrace" VALUE="on" {{heaptrace}}><BR><SMALL>
<B>仅供排查内存占用，平时能不勾就不要勾。</B><BR>
<B>能看什么：</B>启用后浏览器访问 <CODE>http://设备IP/heap</CODE>，可看到内部 SRAM 与 PSRAM 各自的已用/空闲/最大连续块/最低空闲水位、各打 tag 模块的当前值与峰值、以及逐任务栈高水位（剩余栈越接近 0 越危险）。未启用时该页只返回一句提示。<BR>
<B>使用步骤（两步）：</B>①在这里打勾（要关闭时取消勾选） → ②点本页最下方的<B>「保存并重启」</B>：设置先写进设备，约 2 秒后自动软件重启，约 10 秒后回来 → 然后浏览器打开 <CODE>http://设备IP/heap</CODE>（弹出登录框时用设置页同一账号密码）。看到「内部堆」「PSRAM」两行数据就是成功。<BR>
<B>务必软件重启，不要断电：</B>开关只存 RTC 临时区，断电/拔电源、重刷固件都会丢，这是刻意设计，避免调试开关常驻。<BR>
<B>代价：</B>勾选后从内部 SRAM 多占约 7KB 登记簿；不勾一分不占，与正常固件完全相同。<B>不写配置文件、不进备份</B>，不影响播放和取流。<BR>
<B>排查时想看运行日志</B>（与本页同一账号登录）：<A HREF="/log">运行日志</A>。 <A HREF="/heap">钩子日志</A>。
</SMALL></TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">CPU 频率设置（仅网络播放）</TH></TR>
    <TR><TD CLASS="LABEL">变频模式</TD><TD>
      <INPUT TYPE="RADIO" NAME="cpumode" ID="cm0" VALUE="0"{{mode0}} onchange="cpuModeUI()"> 内部设定（按占用率自动变频）<BR>
      <INPUT TYPE="RADIO" NAME="cpumode" ID="cm80" VALUE="80"{{mode80}} onchange="cpuModeUI()"> 锁定 80 MHz<BR>
      <INPUT TYPE="RADIO" NAME="cpumode" ID="cm160" VALUE="160"{{mode160}} onchange="cpuModeUI()"> 锁定 160 MHz<BR>
      <INPUT TYPE="RADIO" NAME="cpumode" ID="cm240" VALUE="240"{{mode240}} onchange="cpuModeUI()"> 锁定 240 MHz<BR>
    </TD></TR>
    <TR><TD CLASS="LABEL">自定义阈值</TD><TD>
      <SMALL><B>不懂就别瞎改！</B>下面的百分比是 CPU 占用率门限，只有选中底部的「自定义设置」时可填；选「内部设定」或任一「锁定」时，这些输入框会<B>自动变灰、不能设置</B>，提交了也按默认/锁定处理。范围只能填 5~95。<BR><B>选「内部设定」时，下面 4 个框会直接显示当前全自动正在执行的门限</B>（灰显只读），一看就知道现在按什么阈值变频。</SMALL><BR>
      80 MHz：高于 <INPUT TYPE="NUMBER" NAME="cpth80up" ID="th80up" MIN="5" MAX="95" SIZE="4" STYLE="width:6em" VALUE="{{th80up}}"{{thdis}}> % 升到 160 MHz<BR>
      160 MHz：低于 <INPUT TYPE="NUMBER" NAME="cpth160dn" ID="th160dn" MIN="5" MAX="95" SIZE="4" STYLE="width:6em" VALUE="{{th160dn}}"{{thdis}}> % 降到 80 MHz，高于 <INPUT TYPE="NUMBER" NAME="cpth160up" ID="th160up" MIN="5" MAX="95" SIZE="4" STYLE="width:6em" VALUE="{{th160up}}"{{thdis}}> % 升到 240 MHz<BR>
      240 MHz：低于 <INPUT TYPE="NUMBER" NAME="cpth240dn" ID="th240dn" MIN="5" MAX="95" SIZE="4" STYLE="width:6em" VALUE="{{th240dn}}"{{thdis}}> % 降到 160 MHz<BR>
      <DIV ID="cpuModeHint" STYLE="margin:6px 0;padding:5px 8px;border:1px solid #0066cc;background:#eef5ff;color:#003366;font-weight:bold;line-height:1.5"></DIV>
      <INPUT TYPE="RADIO" NAME="cpumode" ID="cm1" VALUE="1"{{mode1}} onchange="cpuModeUI()"> 自定义设置（用上面填的阈值）<BR>
      <SMALL>内部设定的固定门限：80 高于 <B>{{def80up}}</B>% 升；160 低于 <B>{{def160dn}}</B>% 降、高于 <B>{{def160up}}</B>% 升；240 低于 <B>{{def240dn}}</B>% 降。自定义就是替换这 4 个数。</SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">说明</TD><TD>
      <SMALL><B>这是一项正式功能，不是临时测试开关。</B>所有设置（变频模式 + 4 个自定义阈值）<B>全部写进网络播放的配置文件 netradio.cfg</B>，和接线、音量、开机启动等设置放在一起，掉电/重刷固件都保留，随「导出配置 / 导入配置」一起备份恢复。<BR>
      <B>本功能只支持网络播放部分</B>：收音机状态下 CPU 固定 80 MHz，这里的锁定档位和自定义阈值<B>都不起作用</B>，不会影响收音机。<BR>
      选「内部设定」= 按占用率自动变频（默认门限 {{def80up}}/{{def160dn}}/{{def160up}}/{{def240dn}}，上面 4 个框会显示这组正在执行的值）；选「自定义设置」= 用上面自填的 4 个门限自动变频；选某一档「锁定」= CPU 固定在该档，不再自动升降。改完点本页最下方「保存并重启」，约 2 秒后自动重启生效。</SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">音频输出接线</TH></TR>
    <TR><TD CLASS="LABEL">I2S 引脚</TD><TD>
      <SMALL>三个信号线接到主板预留焊盘上。若网络电台显示播放中却没有声音，多半是三根线的顺序接反了——对照实物接线把下面的 GPIO 号改一下，保存后接收机自动重启生效，不用重新刷机。<BR>
      另外务必接好：<B>VCC → 3V3</B>（或 5V），<B>GND → GND</B>（与主板共地，否则必定无声或有杂音）；MAX98357 的 SD 和 GAIN 悬空即可。</SMALL><BR>
      BCLK=GPIO <INPUT TYPE="NUMBER" NAME="bclk" MIN="1" MAX="48" SIZE="2" VALUE="{{bclk}}">
      &nbsp;LRC=GPIO <INPUT TYPE="NUMBER" NAME="lrc" MIN="1" MAX="48" SIZE="2" VALUE="{{lrc}}">
      &nbsp;DIN=GPIO <INPUT TYPE="NUMBER" NAME="dout" MIN="1" MAX="48" SIZE="2" VALUE="{{dout}}">
    </TD></TR>
    <TR><TD CLASS="LABEL">音频输出板型</TD><TD>
      <SELECT NAME="netboard">
        <OPTION{{board0}} VALUE="0">MAX98357</OPTION>
        <OPTION{{board1}} VALUE="1">PCM5102+NS4160</OPTION>
      </SELECT>
      <SMALL><BR>三根 I2S 线两种板型通用，这里选的是<B>电源那一段</B>：<BR>
      · <B>MAX98357</B>：本机默认，三根线直推，SD/GAIN 悬空；<BR>
      · <B>PCM5102+NS4160</B>：二合一 v2.2 板，播放时先给 PCM5102 供电（<CODE>GPIO14</CODE> 拉高）等 50 ms，再解除静音（<CODE>GPIO3</CODE> 拉低）、开功放（<CODE>GPIO10</CODE> 拉高）。<BR>
      与网络播放页、接收机菜单里的「音频输出」是同一个值。</SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING"><INPUT TYPE="SUBMIT" VALUE="保存并重启"></TH></TR>
  </TABLE>
</FORM>
<HR STYLE="border:2px solid #0066cc;margin:20px 0">
<FORM ACTION="/debug" METHOD="POST">
  <TABLE COLUMNS="2">
    <TR><TH COLSPAN="2" CLASS="HEADING">web控制</TH></TR>
    <TR><TD CLASS="LABEL">网络播放控制</TD><TD>
      <SMALL>控制的是<B>网络播放的音量</B>（和设备播放网歌时同一个音量，0～60），不是收音机的音量：<B>拖动下面的拉条直接设定音量</B，松手立即生效并解除静音（拉到 0 即静音，再拉回恢复）。播放、暂停、停止对应网络播放菜单里的动作。下面的状态（音量/播放状态/歌名）每 2 秒自动更新，不用刷新页面。</SMALL><BR>
      <DIV STYLE="margin:8px 0">
        <SPAN STYLE="font-size:18px">音量</SPAN>
        <INPUT ID="volSlider" TYPE="RANGE" NAME="vol" MIN="0" MAX="60" STEP="1" VALUE="{{netvol}}" STYLE="width:320px;vertical-align:middle" ONINPUT="volInput(this.value)" ONCHANGE="volCommit(this.value)">
        <SPAN ID="volLabel" STYLE="font-size:18px">{{netvol}} / 60</SPAN>
      </DIV>
      <INPUT TYPE="SUBMIT" NAME="radioui" VALUE="播放" STYLE="margin:4px">
      <INPUT TYPE="SUBMIT" NAME="radioui" VALUE="暂停" STYLE="margin:4px">
      <INPUT TYPE="SUBMIT" NAME="radioui" VALUE="停止" STYLE="margin:4px">
      <DIV ID="radiostate" STYLE="text-align:center;font-size:20px;font-weight:bold;margin:12px 0 4px 0;color:#0066cc;line-height:1.4;white-space:pre-line;overflow-wrap:anywhere;word-break:break-all;max-width:100%;box-sizing:border-box;padding:0 8px">{{radiostate}}</DIV>
    </TD></TR>
  </TABLE>
</FORM>
<SCRIPT>
// R714: cpuDefTh = 内部设定(mode 0)真正在执行的 4 个默认门限，由服务端从
// NetRadio.cpp 的 CPU_TH_DEFAULT_* 渲染，与变频判据同源；cpuSavedTh = 用户
// 保存在 netradio.cfg 里的自定义值。选中/勾选「内部设定」时把灰显输入框
// 切成执行值并显示状态行，一眼能看出当前全自动按什么阈值跑。
var cpuDefTh   = [{{def80up}},{{def160dn}},{{def160up}},{{def240dn}}];
var cpuSavedTh = [{{th80up}},{{th160dn}},{{th160up}},{{th240dn}}];
var cpuThIds   = ['th80up','th160dn','th160up','th240dn'];
function cpuModeUI(){
  var r=document.getElementsByName('cpumode'), v='0';
  for(var i=0;i<r.length;i++) if(r[i].checked) v=r[i].value;
  for(var i=0;i<cpuThIds.length;i++){
    var e=document.getElementById(cpuThIds[i]);
    if(!e) continue;
    e.disabled = (v!=='1');
    e.value = (v==='0') ? cpuDefTh[i] : cpuSavedTh[i];
  }
  var h=document.getElementById('cpuModeHint');
  if(h) h.textContent = (v==='0')
    ? '当前全自动正在执行：80 高于 '+cpuDefTh[0]+'% 升；160 低于 '+cpuDefTh[1]+'% 降、高于 '+cpuDefTh[2]+'% 升；240 低于 '+cpuDefTh[3]+'% 降'
    : (v==='1' ? '自定义设置：下面 4 个框可填（5~95），保存后按你填的门限自动变频。'
               : '锁定 '+v+' MHz：CPU 固定不升降，下面 4 个门限不生效。');
}
cpuModeUI();
// R661: web控制状态行每 2 秒局部刷新——播放开始/切歌后网页不用手动刷新即可
// 看到音量、静音、播放状态和正在播放的歌名。只拉一行纯文本，不动其他表单。
function refreshRadioState(){
  fetch('/radiostate').then(function(r){return r.text();}).then(function(t){
    var e=document.getElementById('radiostate');
    if(e && t) e.textContent=t;
  }).catch(function(){});
}
setInterval(refreshRadioState, 2000);
// R686: 音量拉条拖动即时反馈——本地数字立即跟着变，同时限频(150ms)把新值
// 发给板子（POST /debug 的 vol 参数，板子 async 线程只记目标值、主循环执行，
// 返回 303 用 redirect:'manual' 不下载整页）。松手 ONCHANGE 立即补发最终值。
var volTimer=null, volPending=null, volLastSent=-1;
function volSend(v){
  if(v===volLastSent) return;
  volLastSent=v;
  fetch('/debug',{method:'POST',redirect:'manual',
    headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'vol='+v}).catch(function(){});
}
function volPush(v){
  if(volTimer) return;
  volSend(v);
  volTimer=setTimeout(function(){
    volTimer=null;
    if(volPending!==null){ var p=volPending; volPending=null; volSend(p); }
  },150);
}
function volInput(v){
  var s=document.getElementById('volLabel');
  if(s) s.textContent=v+' / 60';
  volPending=v;
  volPush(v);
}
function volCommit(v){
  var s=document.getElementById('volLabel');
  if(s) s.textContent=v+' / 60';
  volPending=null;
  volSend(v);
}
</SCRIPT>
)HTML";

#endif // PAGE_DEBUG_H
