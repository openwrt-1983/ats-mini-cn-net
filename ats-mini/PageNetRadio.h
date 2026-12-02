#ifndef PAGE_NETRADIO_H
#define PAGE_NETRADIO_H

#include <Arduino.h>

static const char pageNetRadioTitle[] PROGMEM = "ATS-Mini 网络播放";

static const char pageNetRadio[] PROGMEM = R"HTML(<H1>{{title}}</H1>
{{{navigation}}}
<SMALL>本页保存的是<B>网络播放</B>这套配置：播放列表、我的收藏、I2S 接线、网络音量、屏幕亮度、播放顺序、熄屏/休眠定时、Samba / WebDAV、Subsonic。它和收音机（SI4732）那套配置各自独立保存、互不影响；接收机上「长按编码器 → 收音机」会关掉网络播放并套用收音机配置，进入「网络播放」则套用本页这套。导出配置文件时两套都会写进同一份文件。</SMALL>
<FORM ACTION="/netradio" METHOD="POST">
  <TABLE COLUMNS="2">
    <TR><TH COLSPAN="2" CLASS="HEADING">网络收音机播放列表</TH></TR>
    <TR><TD COLSPAN="2">
      <SMALL><B>格式说明</B>：每行一台电台，格式为 <CODE>名称,URL</CODE>（英文逗号分隔）。空行和以 # 开头的行会被忽略。URL 支持 mp3 / aac 等直播流直链和 m3u8（HLS）。<BR>
      <B>分组</B>：单独一行写 <CODE>[分组名]</CODE>，它下面的电台就归入这个分组；可以写很多个分组，没有分组的电台归入「未分组」。<BR>
      示例：<BR>
      <CODE>[新闻]</CODE><BR>
      <CODE>中国之声,http://ngcdn001.cnr.cn/live/zgzs/index.m3u8</CODE><BR>
      <CODE>[音乐]</CODE><BR>
      <CODE>厦门音乐,http://lhttp.qingting.fm/live/1739/64k.mp3</CODE><BR>
      保存后在接收机的 菜单 → 网络播放 → 网络收音机 里，先选分组、点进去再选电台；最多 10 个分组、每组最多 100 台、总共最多 1000 台（超过任意一项网页会提示，并且不会保存）。
      </SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">添加分组</TD><TD>
      <INPUT TYPE="TEXT" ID="grp-name" PLACEHOLDER="分组名称，例如 新闻"><BR>
      <TEXTAREA ID="grp-links" ROWS="3" PLACEHOLDER="每行一个电台：名称,URL；只写 URL 时用分组名当电台名"></TEXTAREA><BR>
      <INPUT TYPE="BUTTON" VALUE="+ 添加分组" ONCLICK="addStationGroup()">
      <SMALL>&nbsp;会插入到下面播放列表的末尾。</SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">播放列表</TD><TD>
      <TEXTAREA NAME="playlist" ROWS="14" COLS="70">{{playlist}}</TEXTAREA><BR>
      <SMALL ID="playlist-count"></SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">我的收藏</TH></TR>
    <TR><TD COLSPAN="2">
      <SMALL>接收机上<B>播放时按住旋钮 1.5 秒</B>，点「<B>收藏当前</B>」就会把正在放的电台 / 在线曲目 / Samba 文件加到这里，存在 <CODE>/fav.txt</CODE>。<BR>
      <B>格式</B>：每行 <CODE>名称,路径</CODE>（英文逗号）。<B>路径</B>两种写法：<BR>
      · <CODE>http://</CODE> 或 <CODE>https://</CODE> 开头——电台直链、播客单集、Subsonic 曲目、WebDAV 文件地址都可以；<BR>
      · <CODE>smb:/目录/文件.mp3</CODE>——Samba 共享里的文件（按本页下面填的 Samba 设置连接），例如 <CODE>晴天,smb:/Music/晴天.mp3</CODE>。<BR>
      最多 99 条，最新的在最上面；在设备上 菜单 → 网络播放 → 我的收藏 里可以直接点播。改完和其它设置一起点页面最下面的「保存」。</SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">收藏列表</TD><TD>
      <TEXTAREA NAME="favs" ROWS="10" COLS="70">{{favs}}</TEXTAREA><BR>
      <SMALL>整块留空保存 = 清空收藏；删掉某一行就删掉那一条收藏。</SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">蜻蜓FM（独立分类）</TH></TR>
    <TR><TD COLSPAN="2">
      <SMALL><B>这是蜻蜓FM 自己的电台列表</B>，和上面的网络收音机播放列表<B>各自独立</B>：它存在 <CODE>/qtfm.txt</CODE>，不会出现在网络收音机的分组里，网络收音机那边也改不到它。<BR>
      <B>格式说明</B>：和上面的网络收音机播放列表一样——单独一行写 <CODE>[分组名]</CODE>，下面每行一台电台 <CODE>名称,URL</CODE>（英文逗号分隔）。URL 必须是蜻蜓直播流直链，格式为 <CODE>http://lhttp.qingting.fm/live/&lt;content_id&gt;/64k.mp3</CODE>（content_id 是蜻蜓的频道号，纯数字）。以 # 开头的行会被忽略。<BR>
      示例：<BR>
      <CODE>[资讯台]</CODE><BR>
      <CODE>河北新闻广播,http://lhttp.qingting.fm/live/1644/64k.mp3</CODE><BR>
      最多 16 个组名、1400 台；组名相同的台自动归成一组，接收机 菜单 → 网络播放 → 蜻蜓FM 里就按这个分组显示。点「下载电台列表」会整表重下、覆盖这里的内容。
    </SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">电台列表</TD><TD>
      <TEXTAREA NAME="qtfmtabs" ROWS="10" COLS="70">{{qtfmtabs}}</TEXTAREA><BR>
      <SMALL>整块留空保存不会清掉已下载的电台列表；改完和其它设置一起点页面最下面的「保存」。</SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">播客</TH></TR>
    <TR><TD COLSPAN="2">
      <SMALL><B>格式</B>：每一行是一个订阅（也就是一个分组），格式为 <CODE>组名,URL</CODE>（英文逗号）；最多 99 个订阅。URL 必须是 http:// 或 https:// 的 RSS 2.0 源。<BR>
      示例：<CODE>科技,http://example.com/feed.xml</CODE></SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">添加分组</TD><TD>
      <INPUT TYPE="TEXT" ID="pod-name" PLACEHOLDER="分组名称，例如 科技"><BR>
      <INPUT TYPE="TEXT" ID="pod-url" PLACEHOLDER="RSS 地址，http:// 或 https://"><BR>
      <INPUT TYPE="BUTTON" VALUE="+ 添加分组" ONCLICK="addPodcastFeed()">
      <SMALL>&nbsp;会插入到下面订阅列表的末尾。</SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">订阅列表</TD><TD>
      <TEXTAREA NAME="podfeeds" ROWS="6" COLS="70">{{podfeeds}}</TEXTAREA><BR>
      <SMALL ID="pod-count"></SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">音频输出接线</TH></TR>
    <TR><TD CLASS="LABEL">I2S 引脚</TD><TD>
      <SMALL>三个信号线接到主板预留焊盘上。若网络电台显示播放中却没有声音，多半是三根线的顺序接反了——对照实物接线把下面的 GPIO 号改一下，保存后接收机自动重启生效，不用重新刷机。<BR>
      另外务必接好：<B>VCC → 3V3</B>（或 5V），<B>GND → GND</B>（与主板共地，否则必定无声或有杂音）；MAX98357 的 SD 和 GAIN 悬空即可。</SMALL><BR>
      BCLK=GPIO <INPUT TYPE="NUMBER" NAME="bclk" MIN="1" MAX="48" SIZE="2" VALUE="{{bclk}}">
      &nbsp;LRC=GPIO <INPUT TYPE="NUMBER" NAME="lrc" MIN="1" MAX="48" SIZE="2" VALUE="{{lrc}}">
      &nbsp;DIN=GPIO <INPUT TYPE="NUMBER" NAME="dout" MIN="1" MAX="48" SIZE="2" VALUE="{{dout}}">
    </TD></TR>
    <!-- 音频输出板型：两种板子的 I2S 三根线通用，这里选的是电源那一段。
         选 MAX98357 时不驱动 GPIO14/3/10（某些板子驱动它们会有底噪），
         选 PCM5102+NS4160 时按顺序供电、解静音、开功放。 -->
    <TR><TD CLASS="LABEL">音频输出板型</TD><TD>
      <SELECT NAME="netboard">
        <OPTION{{board0}} VALUE="0">MAX98357</OPTION>
        <OPTION{{board1}} VALUE="1">PCM5102+NS4160</OPTION>
      </SELECT>
      <SMALL><BR>上面三根 I2S 线两种板型通用，这里选的是<b>电源那一段</b>：<BR>
      · <B>MAX98357</B>：I2S 数字功放，本机默认，三根线直推，SD/GAIN 悬空；<BR>
      · <B>PCM5102+NS4160</B>：多波段+网络二合一 v2.2 板，播放时先给 PCM5102 供电（<CODE>GPIO14</CODE> 拉高）等 50 ms，再解除静音（<CODE>GPIO3</CODE> 拉低）、开功放（<CODE>GPIO10</CODE> 拉高），停止/暂停反序断电，避免底噪和爆音。<BR>
      选 MAX98357 时这几个脚完全不驱动，和以前一样。保存立即生效；接收机长按设置里的「音频输出」是同一个值。</SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">网络播放音量</TH></TR>
    <TR><TD CLASS="LABEL">音量</TD><TD>
      <INPUT TYPE="NUMBER" NAME="volume" MIN="0" MAX="60" STEP="1" SIZE="3" VALUE="{{volume}}"> / 60
      <SMALL><BR>每档 1dB（60 = 满输出 0dB，0 = 静音 -60dB），出厂默认 30。独立于收音机音量旋钮（旋钮只影响 SI4732 模拟收音，也是约 1dB/格）。保存后立即生效，不用重启。</SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">屏幕亮度</TD><TD>
      <INPUT TYPE="NUMBER" NAME="brightness" MIN="0" MAX="255" STEP="5" SIZE="4" VALUE="{{brightness}}">
      <SMALL><BR>10~255，网络播放界面自己的亮度；填 0 表示跟随收音机设置。只在网络播放界面生效，退回收音机时自动恢复收音机自己的亮度。存在 <CODE>/netradio.cfg</CODE> 的 <CODE>bri,</CODE> 行，重新进入网络播放时生效；接收机长按设置里的「亮度」是同一个值。</SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">界面主题</TD><TD>
      <SELECT NAME="nettheme">
        <OPTION{{theme0}} VALUE="0">赤（红）</OPTION>
        <OPTION{{theme1}} VALUE="1">橙</OPTION>
        <OPTION{{theme2}} VALUE="2">黄</OPTION>
        <OPTION{{theme3}} VALUE="3">绿</OPTION>
        <OPTION{{theme4}} VALUE="4">青</OPTION>
        <OPTION{{theme5}} VALUE="5">蓝</OPTION>
        <OPTION{{theme6}} VALUE="6">紫</OPTION>
      </SELECT>
      <SMALL><BR>网络播放界面的边框颜色，赤橙黄绿青蓝紫。存在 <CODE>/netradio.cfg</CODE> 的 <CODE>theme,</CODE> 行；接收机长按设置里的「主题」是同一个值，收音机那边的颜色不受影响。</SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">播放顺序</TH></TR>
    <TR><TD CLASS="LABEL">文件播放循环</TD><TD>
      <SELECT NAME="loop">
        <OPTION{{loop0}} VALUE="0">一直循环</OPTION>
        <OPTION{{loop1}} VALUE="1">单曲循环</OPTION>
        <OPTION{{loop2}} VALUE="2">随机播放</OPTION>
        <OPTION{{loop3}} VALUE="3">顺序播放</OPTION>
      </SELECT>
      <SMALL><BR>Samba / WebDAV 文件播完后的接续方式，也保存在网络播放这套配置里，接收机长按菜单的「循环」项会同步显示。</SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">熄屏与休眠定时</TH></TR>
    <TR><TD CLASS="LABEL">熄屏</TD><TD>
      <INPUT TYPE="NUMBER" NAME="blank" MIN="0" MAX="90" STEP="5" SIZE="3" VALUE="{{blank}}"> 秒
      <SMALL><BR>网络播放时无操作达到这个秒数就关闭屏幕与背光，<B>串流照常播放</B>；转一下编码器或点一下即恢复（这一次操作只唤醒屏幕）。0 = 关闭此功能。可选 5～90 秒，5 秒一档。与接收机上「长按编码器 → 设置 → 熄屏」是同一个值，两边改都生效。</SMALL>
    </TD></TR>
    <TR><TD CLASS="LABEL">休眠</TD><TD>
      <INPUT TYPE="NUMBER" NAME="sleep" MIN="0" MAX="300" STEP="1" SIZE="3" VALUE="{{sleep}}"> 分钟
      <SMALL><BR>无操作达到这个分钟数就<B>停止网络播放</B>并切到收音机设置里的「CPU 睡眠」（最低功耗，长按编码器 2 秒唤醒）。0 = 关闭此功能；填 1 表示 1 分钟，其余按 5 分钟一档（5、10…300）。同样与「设置 → 休眠」共用一个值。</SMALL>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING">网络共享（Samba / WebDAV / Subsonic）</TH></TR>
    <TR><TD COLSPAN="2">
      <SMALL>
        三个协议共用一个框，按 <CODE># ---- 协议 ----</CODE> 分节；一行一条连接，<B>名称</B>后面接逗号，
        其余字段用竖线 <CODE>|</CODE> 分隔。每类最多 <B>9</B> 条，名称可以写中文，<CODE>#</CODE> 开头的行
        （分节标题除外）会被忽略。<BR>
        接收机左侧菜单仍是 Samba / WebDAV / Subsonic 三行，光标一停上去右侧就直接列出该协议的账号
        （行首 <CODE>&gt;</CODE> 为当前）；点一下先进分组列表（只有一条也先进），再点一次某个账号才连进去。<BR>
        <B>协议自动识别</B>：WebDAV / Subsonic 没写 <CODE>https://</CODE> 时先按 <CODE>http</CODE> 访问，
        连不上（超时 / 400 / 跳转）就自动再试 <CODE>https</CODE>，试通后地址自动改成 https 保存，下次直接用，
        日志里会有「改试 https」。401 / 403 这类说明 http 通了只是账号不对，不会再改协议。<BR><BR>
        <B># ---- Samba ----</B> 每行：<CODE>名称,主机或IP|共享名|用户|密码</CODE><BR>
        · 主机一栏<B>只填 IP 或主机名</B>，例如 <CODE>192.168.1.2</CODE>；<B>不能写</B> <CODE>http://</CODE>、<CODE>https://</CODE>、<CODE>smb://</CODE>，也不能带路径；共享名单独一个字段（例如 <CODE>mp3</CODE>）；匿名访问把用户、密码留空。<BR>
        例：<CODE>家里NAS,192.168.1.2|mp3|admin|admin</CODE><BR><BR>
        <B># ---- WebDAV ----</B> 每行：<CODE>名称,地址|用户|密码</CODE><BR>
        · 地址写<B>到目录为止</B>，以 <CODE>http://</CODE> 或 <CODE>https://</CODE> 开头；不写前缀按 <CODE>http://</CODE> 处理，<B>HTTPS 必须显式写</B> <CODE>https://</CODE>（端口不写按协议自动补 443 / 80）。<BR>
        例：<CODE>NAS网盘,http://192.168.1.2:8888/mp3/|admin|admin</CODE><BR><BR>
        <B># ---- Subsonic ----</B> 每行：<CODE>名称,地址|端口|用户|密码|https|路径</CODE><BR>
        · 地址可以写成 <CODE>http://192.168.1.2</CODE> 或 <CODE>https://192.168.1.2</CODE>，带前缀时<B>以地址为准</B>（第 5 位忽略）；不带前缀时看第 5 位：<CODE>1</CODE> 加密、<CODE>0</CODE> 明文。<BR>
        · 最后一位是反向代理的子路径，一般留空（行尾保留那个 <CODE>|</CODE> 即可）。<BR>
        例：<CODE>家里音乐,192.168.1.2|4534|admin|admin|0|</CODE><BR><BR>
        整块留空保存 = 三个协议全部清空（等于停用）。格式有误时不会保存，会提示第几行错在哪。
      </SMALL><BR>
      <TEXTAREA NAME="netconn" ROWS="10" COLS="78" STYLE="width:96%">{{netconn}}</TEXTAREA>
    </TD></TR>
    <TR><TH COLSPAN="2" CLASS="HEADING"><INPUT TYPE="SUBMIT" VALUE="保存"></TH></TR>
  </TABLE>
</FORM>
<SCRIPT>
function addStationGroup(){
  var nameEl = document.getElementById('grp-name');
  var linkEl = document.getElementById('grp-links');
  var t = document.querySelector('TEXTAREA[name=playlist]');
  if(!nameEl || !linkEl || !t) return;
  var name = nameEl.value.replace(/[\[\]\r\n]/g, '');
  name = name.replace(/^\s+|\s+$/g, '');
  if(!name){ window.alert('请先填分组名称。'); nameEl.focus(); return; }
  var lines = linkEl.value.split(/\r?\n/), out = [];
  for(var i = 0; i < lines.length; i++){
    var s = lines[i].replace(/^\s+|\s+$/g, '');
    if(!s) continue;
    if(s.indexOf(',') < 0) s = name + ',' + s;   // 只给 URL：用分组名当电台名
    out.push(s);
  }
  if(!out.length){ window.alert('请至少填一个电台链接。'); linkEl.focus(); return; }
  insertAtCursor(t, '\n[' + name + ']\n' + out.join('\n') + '\n');
  nameEl.value = '';
  linkEl.value = '';
  updateStationCount();
}
function addPodcastFeed(){
  var nameEl = document.getElementById('pod-name');
  var urlEl = document.getElementById('pod-url');
  var t = document.querySelector('TEXTAREA[name=podfeeds]');
  if(!nameEl || !urlEl || !t) return;
  var name = nameEl.value.replace(/[,\r\n]/g, '');
  name = name.replace(/^\s+|\s+$/g, '');
  var url = urlEl.value.replace(/[\r\n]/g, '');
  url = url.replace(/^\s+|\s+$/g, '');
  if(!name){ window.alert('请先填分组名称。'); nameEl.focus(); return; }
  if(url.indexOf('http://') !== 0 && url.indexOf('https://') !== 0){
    window.alert('RSS 地址必须以 http:// 或 https:// 开头。');
    urlEl.focus();
    return;
  }
  insertAtCursor(t, '\n' + name + ',' + url + '\n');
  nameEl.value = '';
  urlEl.value = '';
  updatePodCount();
}
function insertAtCursor(t, text){
  var s = t.selectionStart, e = t.selectionEnd;
  if(typeof s !== 'number'){ t.value += text; return; }
  t.value = t.value.slice(0, s) + text + t.value.slice(e);
  t.selectionStart = t.selectionEnd = s + text.length;
  t.focus();
}
// 电台统计：空行、# 注释和 [组名] 行都不算电台；分组按 [组名] 归属统计。
function analyzeStations(text){
  var lines = text.split(/\r?\n/);
  var total = 0, gname = '未分组', names = [], counts = [];
  for(var i = 0; i < lines.length; i++){
    var s = lines[i].replace(/^\s+|\s+$/g, '');
    if(!s || s.charAt(0) === '#') continue;
    if(s.charAt(0) === '[' && s.charAt(s.length - 1) === ']'){
      gname = s.slice(1, -1).replace(/^\s+|\s+$/g, '') || '未分组';
      continue;
    }
    if(s.indexOf(',') < 0) continue;
    total++;
    var k = names.indexOf(gname);
    if(k < 0){ names.push(gname); counts.push(0); k = names.length - 1; }
    counts[k]++;
  }
  var maxPer = 0;
  for(var j = 0; j < counts.length; j++)
    if(counts[j] > maxPer) maxPer = counts[j];
  return { total: total, groups: names.length, maxPer: maxPer };
}
function updateStationCount(){
  var t = document.querySelector('TEXTAREA[name=playlist]');
  var el = document.getElementById('playlist-count');
  if(!t || !el) return;
  var a = analyzeStations(t.value);
  var bad = a.total > 1000 || a.groups > 10 || a.maxPer > 100;
  el.textContent = '当前 ' + a.total + ' 台 / 最多 1000 台 · ' + a.groups +
                   ' 组 / 最多 10 组 · 最大一组 ' + a.maxPer + ' 台 / 最多 100' +
                   (bad ? '（已超限，保存会被拒绝）' : '');
  el.style.color = bad ? '#C00000' : '';
}
// 播客订阅数量：每行一个有效的 "组名,URL"。
function countFeeds(text){
  var lines = text.split(/\r?\n/), n = 0;
  for(var i = 0; i < lines.length; i++){
    var s = lines[i].replace(/^\s+|\s+$/g, '');
    if(!s || s.charAt(0) === '#' || s.indexOf(',') <= 0) continue;
    var url = s.slice(s.indexOf(',') + 1).replace(/^\s+|\s+$/g, '');
    if(url.indexOf('http://') !== 0 && url.indexOf('https://') !== 0) continue;
    n++;
  }
  return n;
}
function updatePodCount(){
  var t = document.querySelector('TEXTAREA[name=podfeeds]');
  var el = document.getElementById('pod-count');
  if(!t || !el) return;
  var n = countFeeds(t.value);
  el.textContent = '当前 ' + n + ' 个订阅 / 最多 99 个' +
                   (n > 99 ? '（已超过 99 个，保存会被拒绝）' : '');
  el.style.color = n > 99 ? '#C00000' : '';
}
(function(){
  var t = document.querySelector('TEXTAREA[name=playlist]');
  var p = document.querySelector('TEXTAREA[name=podfeeds]');
  if(t){
    t.addEventListener('input', updateStationCount);
    updateStationCount();
  }
  if(p){
    p.addEventListener('input', updatePodCount);
    updatePodCount();
  }
  var f = document.querySelector('FORM[ACTION="/netradio"]');
  if(f) f.addEventListener('submit', function(e){
    var a = t ? analyzeStations(t.value) : { total:0, groups:0, maxPer:0 };
    var feeds = p ? countFeeds(p.value) : 0;
    var msg = '';
    if(a.total > 1000)
      msg = '电台太多了：当前 ' + a.total + ' 台，最多 1000 台。';
    else if(a.groups > 10)
      msg = '分组太多了：当前 ' + a.groups + ' 组，最多 10 组。';
    else if(a.maxPer > 100)
      msg = '某个分组超过 100 台（最大 ' + a.maxPer + ' 台），请拆分。';
    else if(feeds > 99)
      msg = '播客订阅太多了：当前 ' + feeds + ' 个，最多 99 个。';
    if(msg){
      e.preventDefault();
      window.alert(msg + ' 请先精简再保存。');
    }
  });
})();
</SCRIPT>
)HTML";

static const char pageNetRadioSaved[] PROGMEM = R"HTML(<H1>设置已保存</H1>
<P>引脚接线配置已写入（BCLK={{bclk}} LRC={{lrc}} DIN={{dout}}），音量设置也已同时保存。接收机将在几秒内自动重启使引脚生效。</P>
<P>重启完成后（约 15 秒），<A HREF="/netradio">点击这里返回本页</A>。然后在接收机菜单切到「网络播放 → 网络收音机」选一个电台试听，响了说明接线正确。</P>
<P>仍无声时请按顺序检查：① VCC/GND 是否接好（必须与主板共地）；② 三根信号线是否接在同一排预留焊盘上；③ 音量是否拉满（本页「网络播放音量」）。</P>
)HTML";

#endif // PAGE_NETRADIO_H
