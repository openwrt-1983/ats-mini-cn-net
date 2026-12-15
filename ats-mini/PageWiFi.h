#ifndef PAGE_WIFI_H
#define PAGE_WIFI_H

#include <Arduino.h>

static const char pageWiFiTitle[] PROGMEM = "ATS-Mini Wi-Fi";

// R539: 单个 Wi-Fi 网络配置行模板，webWiFiPage 按实际个数循环渲染。
static const char pageWiFiNetwork[] PROGMEM = R"HTML(    <TR><TH COLSPAN="2" CLASS="HEADING">Wi-Fi 网络 {{idx}}</TH></TR>
    <TR><TD CLASS="LABEL">SSID</TD><TD><INPUT TYPE="TEXT" NAME="wifissid{{idx}}" VALUE="{{ssid}}"></TD></TR>
    <TR><TD CLASS="LABEL">Password</TD><TD><INPUT TYPE="PASSWORD" NAME="wifipass{{idx}}" VALUE="{{pass}}"></TD></TR>
)HTML";

static const char pageWiFi[] PROGMEM = R"HTML(<H1>{{title}}</H1>
{{{navigation}}}
<FORM ACTION="/wifi" METHOD="POST">
  <TABLE COLUMNS="2">
    <TR><TH COLSPAN="2" CLASS="HEADING">连接</TH></TR>
    <TR><TD CLASS="LABEL">Wi-Fi 模式</TD><TD><SELECT NAME="wifimode">{{{wifi_options}}}</SELECT><BR><SMALL>切换模式可能导致本页面断开。“关”和“仅对时”会停用网页界面。</SMALL></TD></TR>
    <TR><TD CLASS="LABEL">扫描隐藏 SSID</TD><TD><INPUT TYPE="CHECKBOX" NAME="wifiscanhidden" VALUE="on" {{scan_hidden}}></TD></TR>
    <TR><TD CLASS="LABEL">扫描附近 WiFi</TD><TD>
      <BUTTON TYPE="BUTTON" ID="wifiscanbtn" ONCLICK="wifiScan()" STYLE="margin:4px">扫描附近 WiFi</BUTTON>
      <DIV ID="wifiscanlist" STYLE="margin-top:6px"></DIV>
      <SMALL>点「扫描附近 WiFi」等几秒，下面列出周围能收到的 WiFi 名字；点某个名字就填到下面第一个空的 SSID 框里。已经填过的名字会自动跳过，不会重复。</SMALL>
    </TD></TR>
    {{{wifi_networks}}}
    <TR><TH COLSPAN="2" CLASS="HEADING">网页界面登录凭据</TH></TR>
    <TR><TD CLASS="LABEL">用户名</TD><TD><INPUT TYPE="TEXT" NAME="username" VALUE="{{username}}"></TD></TR>
    <TR><TD CLASS="LABEL">Password</TD><TD><INPUT TYPE="PASSWORD" NAME="password" VALUE="{{password}}"></TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING"><INPUT TYPE="SUBMIT" VALUE="保存"></TH></TR>
  </TABLE>
</FORM>
<SCRIPT>
// R662: 扫描附近 WiFi，结果列出可点击的按钮；点某个 SSID 填到最上面一个空的
// SSID 输入框；若该 SSID 已在任意一个框里（重复）则忽略、不动。
function wifiScan(){
  var box = document.getElementById('wifiscanlist');
  if(!box) return;
  box.textContent = '扫描中…';
  fetch('/wifiscan').then(function(r){ return r.text(); }).then(function(t){
    box.textContent = '';
    var lines = t.split('\n');
    var found = 0;
    for(var i=0; i<lines.length; ++i){
      var line = lines[i];
      if(!line) continue;
      var tab = line.indexOf('\t');
      var ssid = tab < 0 ? line : line.substring(0, tab);
      var rssi = tab < 0 ? '' : line.substring(tab + 1);
      if(!ssid) continue;
      found++;
      var b = document.createElement('BUTTON');
      b.type = 'button';
      b.textContent = ssid + (rssi ? ' (' + rssi + ' dBm)' : '');
      b.style.margin = '3px';
      (function(s){
        b.onclick = function(){ fillWifiSsid(s); };
      })(ssid);
      box.appendChild(b);
      box.appendChild(document.createTextNode(' '));
    }
    if(!found) box.textContent = '没扫到 WiFi，稍后重试。';
  }).catch(function(){ box.textContent = '扫描失败，重试。'; });
}
function fillWifiSsid(ssid){
  var inputs = [];
  for(var i=1; i<=9; ++i){
    var e = document.getElementsByName('wifissid' + i)[0];
    if(e) inputs.push(e);
  }
  // 重复则忽略：该 SSID 已填在任意一个框里就不动。
  for(var i=0; i<inputs.length; ++i) if(inputs[i].value === ssid) return;
  // 填到最上面一个空的框。
  for(var i=0; i<inputs.length; ++i) if(inputs[i].value === ''){ inputs[i].value = ssid; return; }
}
</SCRIPT>
)HTML";

#endif // PAGE_WIFI_H
