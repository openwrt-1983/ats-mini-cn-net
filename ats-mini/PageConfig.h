#ifndef PAGE_CONFIG_H
#define PAGE_CONFIG_H

#include <Arduino.h>

static const char pageConfigTitle[] PROGMEM = "ATS-Mini 设置";

static const char pageConfig[] PROGMEM = R"HTML(<H1>{{title}}</H1>
{{{navigation}}}
<FORM ACTION="/setconfig" METHOD="POST" ONSUBMIT="browserDateTime(true)">
  <TABLE COLUMNS="2">
    <TR><TH COLSPAN="2" CLASS="HEADING">日期时间</TH></TR>
    <TR><TD CLASS="LABEL">使用浏览器时间</TD><TD><INPUT TYPE="CHECKBOX" ID="browserdatetime" ONCHANGE="browserDateTime()"></TD></TR>
    <TR><TD CLASS="LABEL">日期时间</TD><TD><INPUT TYPE="TEXT" ID="datetime" NAME="datetime" PLACEHOLDER="YYYY-mm-dd HH:MM:SS"><BR><SMALL>按下面选择的时区填本地时间，不是 UTC；留空表示不修改</SMALL></TD></TR>
    <TR><TD CLASS="LABEL">时区</TD><TD><SELECT ID="utcoffset" NAME="utcoffset">{{{utc_options}}}</SELECT></TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">界面</TH></TR>
    <TR><TD CLASS="LABEL">界面布局</TD><TD><SELECT NAME="uilayout">{{{layout_options}}}</SELECT></TD></TR>
    <TR><TD CLASS="LABEL">主题</TD><TD><SELECT NAME="theme">{{{theme_options}}}</SELECT></TD></TR>
    <TR><TD CLASS="LABEL">反向滚动</TD><TD><INPUT TYPE="CHECKBOX" NAME="scroll" VALUE="on" {{scroll}}></TD></TR>
    <TR><TD CLASS="LABEL">放大菜单</TD><TD><INPUT TYPE="CHECKBOX" NAME="zoom" VALUE="on" {{zoom}}></TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">收音机</TH></TR>
    <TR><TD CLASS="LABEL">音量</TD><TD><INPUT TYPE="NUMBER" NAME="volume" MIN="0" MAX="63" VALUE="{{volume}}" REQUIRED><BR><SMALL>电波收音机音量 0~63（63 最响）；网络播放音量在「网络收音机」页设置</SMALL></TD></TR>
    <TR><TD CLASS="LABEL">RDS</TD><TD><SELECT NAME="rds">{{{rds_options}}}</SELECT></TD></TR>
    <TR><TD CLASS="LABEL">FM 地区</TD><TD><SELECT NAME="fmregion">{{{region_options}}}</SELECT></TD></TR>
    <TR><TD CLASS="LABEL">FM 立体声</TD><TD><SELECT NAME="fmstereo">{{{stereo_options}}}</SELECT></TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">电源</TH></TR>
    <TR><TD CLASS="LABEL">背光亮度</TD><TD><INPUT TYPE="NUMBER" NAME="brightness" MIN="10" MAX="255" STEP="5" VALUE="{{brightness}}" REQUIRED></TD></TR>
    <TR><TD CLASS="LABEL">休眠定时</TD><TD><INPUT TYPE="NUMBER" NAME="sleeptimer" MIN="0" MAX="255" STEP="5" VALUE="{{sleep_timer}}" REQUIRED><BR><SMALL>单位秒；0 表示不自动休眠</SMALL></TD></TR>
    <TR><TD CLASS="LABEL">休眠方式</TD><TD><SELECT NAME="sleepmode">{{{sleep_options}}}</SELECT></TD></TR>
    <TR><TD CLASS="LABEL">关机定时</TD><TD><INPUT TYPE="NUMBER" NAME="offtimer" MIN="0" MAX="240" STEP="5" VALUE="{{off_timer}}" REQUIRED><BR><SMALL>单位分钟；0 表示不自动关机。修改后会重新计时。到点进入与长按旋钮相同的深睡，长按旋钮即可唤醒继续收听；定时只用一次</SMALL></TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">连接</TH></TR>
    <TR><TD CLASS="LABEL">USB 模式</TD><TD><SELECT NAME="usbmode">{{{usb_options}}}</SELECT></TD></TR>
    <TR><TD CLASS="LABEL">TCP Mode</TD><TD><SELECT NAME="tcpmode">{{{tcp_options}}}</SELECT><BR><SMALL>监听 60000 端口；需要 Wi-Fi</SMALL></TD></TR>
    <TR><TD CLASS="LABEL">蓝牙模式</TD><TD><SELECT NAME="blemode">{{{ble_options}}}</SELECT></TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">硬件</TH></TR>
    <TR><TD CLASS="LABEL">音频钳位</TD><TD><INPUT TYPE="CHECKBOX" NAME="audioclamp" VALUE="on" {{audio_clamp}}><BR><SMALL>接收机带音频钳位电路时开启</SMALL></TD></TR>
    <TR><TD CLASS="LABEL">编码器半步解码</TD><TD><INPUT TYPE="CHECKBOX" NAME="encoderhalfstep" VALUE="on" {{half_step}}><BR><SMALL>30 定位点 / 15 电周期请开启；20 定位点（EC11 等）请关闭。设备设置菜单的「编码器」是同一设置</SMALL></TD></TR>
    <TR><TD CLASS="LABEL">电池校准</TD><TD><INPUT TYPE="NUMBER" NAME="battcal" MIN="1.50" MAX="3.00" STEP="0.01" VALUE="{{battcal}}" REQUIRED><BR><SMALL>电池分压系数，默认 2.05；当前读数 {{battvolts}} V。最省事的校准办法：插着充电线充到满（充电器把电芯稳在 4.20V），若读数不是 4.20，则新系数 = 当前系数 × 4.20 ÷ 当前读数。有万用表时也可以拔掉线量电池电压，按 当前系数 × 实测电压 ÷ 当前读数 调整。设备设置菜单里也有同一项</SMALL></TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING"><INPUT TYPE="SUBMIT" VALUE="保存"></TH></TR>
  </TABLE>
</FORM>
<SCRIPT>
function browserDateTime(submit) {
  const enabled = document.getElementById('browserdatetime').checked;
  const dateTime = document.getElementById('datetime');
  const utcOffset = document.getElementById('utcoffset');
  const pad = value => String(value).padStart(2, '0');
  if(enabled) {
    const now = new Date();
    dateTime.value = now.getFullYear() + '-' + pad(now.getMonth() + 1) + '-' + pad(now.getDate())
      + ' ' + pad(now.getHours()) + ':' + pad(now.getMinutes()) + ':' + pad(now.getSeconds());
    const minutes = -now.getTimezoneOffset();
    for(const option of utcOffset.options)
      if(Number(option.dataset.minutes) === minutes) utcOffset.value = option.value;
  }
  dateTime.disabled = utcOffset.disabled = enabled && !submit;
}
</SCRIPT>
<DIV CLASS="CENTER" STYLE="max-width:768px;margin-left:auto;margin-right:auto">
<H2>重启设备</H2>
<SMALL>和接收机的「主菜单 → 软重启」是同一件事：先保存配置、停掉网络播放，再重启。设置、电台列表、收藏都不会丢。</SMALL>
<FORM ACTION="/netradio" METHOD="POST"
      ONSUBMIT="return confirm('现在重启？\n\n接收机会断开约 10 秒，然后自动回来，设置不会丢。');">
  <INPUT TYPE="HIDDEN" NAME="reboot" VALUE="1">
  <INPUT TYPE="SUBMIT" VALUE="重启设备">
</FORM>
</DIV>
<H1>配置备份</H1>
<P>把收音机当前的全部设置导出成一个文本文件：音量、亮度、主题、波段、SSB 校准、VFO、全部存储的电台、Wi-Fi 与 Web 登录。重刷固件会擦掉这些数据，刷完后在这里上传该文件即可原样恢复，不用再逐项设置。</P>
<TABLE COLUMNS="2">
  <TR><TD CLASS="LABEL">导出</TD><TD><A HREF="/backup.txt">下载配置文件</A><BR><SMALL>纯文本，可直接用记事本打开修改；文件内含 Wi-Fi 与 Web 登录密码，请勿外传</SMALL></TD></TR>
</TABLE>
<FORM ACTION="/restore" METHOD="POST" ENCTYPE="multipart/form-data">
  <TABLE COLUMNS="2">
    <TR><TD CLASS="LABEL">导入</TD><TD><INPUT TYPE="FILE" NAME="backup" ACCEPT=".txt,.conf,text/plain" REQUIRED><BR><SMALL>上传后设备会写入配置并自动重启；设置项按 key 覆盖，文件里没有的项目保持当前值</SMALL></TD></TR>
    <TR><TH COLSPAN="2"><INPUT TYPE="SUBMIT" VALUE="导入并重启"></TH></TR>
  </TABLE>
</FORM>
)HTML";

static const char pageRestoreTitle[] PROGMEM = "导入配置";

static const char pageRestore[] PROGMEM = R"HTML(<H1>{{title}}</H1>
{{{navigation}}}
<P>{{message}}</P>
<P><A HREF="/config">返回设置</A></P>
)HTML";

static const char pageConfigThemeOption[] PROGMEM = R"HTML(<OPTION VALUE="{{value}}" {{selected}}>{{label}}</OPTION>)HTML";

static const char pageConfigUtcOption[] PROGMEM = R"HTML(<OPTION VALUE="{{value}}" DATA-MINUTES="{{minutes}}" {{selected}}>{{label}}</OPTION>)HTML";

#endif // PAGE_CONFIG_H
