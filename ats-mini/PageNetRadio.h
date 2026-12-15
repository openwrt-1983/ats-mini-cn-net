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
      保存后在接收机的 菜单 → 网络播放 → 网络收音机 里，先选分组、点进去再选电台；最多 20 个分组、每组最多 300 台、总共最多 6000 台（超过任意一项网页会提示，并且不会保存）。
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
      最多 20 个分组、每组最多 300 台、总共最多 6000 台；组名相同的台自动归成一组，接收机 菜单 → 网络播放 → 蜻蜓FM 里就按这个分组显示。点「下载电台列表」会整表重下、覆盖这里的内容。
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
        · 主机一栏<B>只填 IP 或主机名</B>，例如 <CODE>192.168.1.100</CODE>；<B>不能写</B> <CODE>http://</CODE>、<CODE>https://</CODE>、<CODE>smb://</CODE>，也不能带路径；共享名单独一个字段（例如 <CODE>mp3</CODE>）；匿名访问把用户、密码留空。<BR>
        例：<CODE>家里NAS,192.168.1.100|mp3|admin|admin</CODE><BR><BR>
        <B># ---- WebDAV ----</B> 每行：<CODE>名称,地址|用户|密码</CODE>，末尾可再加一段 <CODE>|UA</CODE>（可省略）：<CODE>名称,地址|用户|密码|UA</CODE><BR>
        · 地址写<B>到目录为止</B>，以 <CODE>http://</CODE> 或 <CODE>https://</CODE> 开头；不写前缀按 <CODE>http://</CODE> 处理，<B>HTTPS 必须显式写</B> <CODE>https://</CODE>（端口不写按协议自动补 443 / 80）。<BR>
        · <B>UA（可选）</B>：在密码后面再写一个 <CODE>|</CODE>，后面填这个连接专用的 User-Agent（最长 63 字）。填了以后，读取这个连接时会先用它探测通不通：通了就列目录/取流一直用它；不通（例如 403）就自动改用内置 UA <CODE>Zotero/6.0.30</CODE>，内置值不会被改。空着就直接用内置 UA。<BR>
        例：<CODE>NAS网盘,http://192.168.1.100:8888/mp3/|admin|admin</CODE><BR><BR>
        <B># ---- 数据胶囊（中国科技云 data.cstcloud.cn）单独说明 ----</B><BR>
        · 地址固定写 <CODE>https://data.cstcloud.cn/dav/</CODE>（必须带 <CODE>https://</CODE>，末尾斜杠不能少）。<BR>
        · 数据胶囊会按「客户端类型」校验 User-Agent，WebDAV 只认 Zotero 类型；普通浏览器/网盘 UA 会被 403 <CODE>Client type mismatch</CODE> 拒绝。<BR>
        · 每行格式：<CODE>数据胶囊,https://data.cstcloud.cn/dav/|用户名|密码|UA</CODE>，例如 <CODE>数据胶囊,https://data.cstcloud.cn/dav/|你的用户名|你的密码|Zotero/8.0</CODE>；最后的 <CODE>|UA</CODE> 不写就只用内置 UA <CODE>Zotero/6.0.30</CODE>。<BR>
        · 写了 UA 时：先用连接里的 UA 测试，能用就列目录/取流都用它；不能用自动退回内置 UA（内置不动）。<BR>
        · 不知道填什么 UA：把下面框里数据胶囊那一行的地址/用户名/密码填好，点「<B>探测数据胶囊 UA</B>」按钮，设备会用这几个候选 UA 实际试一遍，把能用的 UA 显示在结果框里；点结果框全选复制，粘到数据胶囊那行最后一个 <CODE>|</CODE> 后面，再点下面「保存」即可。<BR><BR>
        <B># ---- Subsonic ----</B> 每行：<CODE>名称,地址|端口|用户|密码|https|路径</CODE><BR>
        · 地址可以写成 <CODE>http://192.168.1.100</CODE> 或 <CODE>https://192.168.1.100</CODE>，带前缀时<B>以地址为准</B>（第 5 位忽略）；不带前缀时看第 5 位：<CODE>1</CODE> 加密、<CODE>0</CODE> 明文。<BR>
        · 最后一位是反向转发的子路径，一般留空（行尾保留那个 <CODE>|</CODE> 即可）。<BR>
        例：<CODE>家里音乐,192.168.1.100|4534|admin|admin|0|</CODE><BR><BR>
        整块留空保存 = 三个协议全部清空（等于停用）。格式有误时不会保存，会提示第几行错在哪。
      </SMALL><BR>
      <TEXTAREA NAME="netconn" ROWS="10" COLS="78" STYLE="width:96%">{{netconn}}</TEXTAREA><BR>
      <INPUT TYPE="BUTTON" VALUE="探测数据胶囊 UA" ONCLICK="probeDavUa()">
      <SMALL ID="davua-status">&nbsp;用上面 WebDAV 段里 data.cstcloud.cn 那行的地址/用户名/密码试几个候选 UA（只读探测，不改配置）</SMALL><BR>
      <SMALL>探测结果（点一下结果框全选，复制后粘到数据胶囊那行最后一个 <CODE>|</CODE> 后面再保存）：</SMALL><BR>
      <INPUT TYPE="TEXT" ID="davua-out" SIZE="64" READONLY STYLE="width:96%" ONCLICK="this.select()">
      <DIV><SMALL ID="davua-detail" STYLE="white-space:pre-line"></SMALL></DIV>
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
  var bad = a.total > 6000 || a.groups > 20 || a.maxPer > 300;
  el.textContent = '当前 ' + a.total + ' 台 / 最多 6000 台 · ' + a.groups +
                   ' 组 / 最多 20 组 · 最大一组 ' + a.maxPer + ' 台 / 最多 300' +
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
// R690: 从网络共享框里找 WebDAV 段中 data.cstcloud.cn 那一行
function findCapsuleDavLine(){
  var t = document.querySelector('TEXTAREA[name=netconn]');
  if(!t) return null;
  var lines = t.value.split(/\r?\n/), inDav = false;
  for(var i = 0; i < lines.length; i++){
    var s = lines[i].replace(/^\s+|\s+$/g, '');
    if(!s) continue;
    if(s.charAt(0) === '#'){
      var m = s.match(/^#\s*-+\s*([A-Za-z]+)\s*-+/);
      if(m) inDav = (m[1].toLowerCase() === 'webdav');
      continue;
    }
    if(s.charAt(0) === '['){
      var g = s.replace(/^\[|\]$/g, '').replace(/^\s+|\s+$/g, '').toLowerCase();
      inDav = (g === 'webdav' || g === 'dav');
      continue;
    }
    if(!inDav) continue;
    var c = s.indexOf(',');
    if(c < 0) continue;
    var f = s.slice(c + 1).split('|');
    if(f.length < 3) continue;
    if(f[0].toLowerCase().indexOf('cstcloud.cn') < 0) continue;
    return {
      url:  f[0].replace(/^\s+|\s+$/g, ''),
      user: f[1].replace(/^\s+|\s+$/g, ''),
      pass: f[2].replace(/^\s+|\s+$/g, ''),
      ua:   f.length > 3 ? f[3].replace(/^\s+|\s+$/g, '') : ''
    };
  }
  return null;
}
function probeDavUa(){
  var out = document.getElementById('davua-out');
  var st = document.getElementById('davua-status');
  var dt = document.getElementById('davua-detail');
  if(!out || !st || !dt) return;
  var c = findCapsuleDavLine();
  if(!c){
    window.alert('上面网络共享框的 WebDAV 段里没找到 data.cstcloud.cn 的连接行。格式：数据胶囊,https://data.cstcloud.cn/dav/|用户名|密码|UA（UA 可先留空）。');
    return;
  }
  out.value = '';
  dt.textContent = '';
  st.textContent = '正在探测，请稍候（最多约 30 秒）…';
  var body = 'url=' + encodeURIComponent(c.url) +
             '&user=' + encodeURIComponent(c.user) +
             '&pass=' + encodeURIComponent(c.pass) +
             '&ua=' + encodeURIComponent(c.ua);
  fetch('/davua', {
    method: 'POST',
    headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
    body: body
  }).then(function(r){
    if(!r.ok) return r.text().then(function(t){ throw new Error(t || ('HTTP ' + r.status)); });
    return r.text();
  }).then(function(){
    pollDavUa(0);
  }).catch(function(e){
    st.textContent = '探测没有开始：' + (e && e.message ? e.message : e);
  });
}
function pollDavUa(n){
  var out = document.getElementById('davua-out');
  var st = document.getElementById('davua-status');
  var dt = document.getElementById('davua-detail');
  if(!out || !st || !dt) return;
  if(n > 80){ st.textContent = '探测超时，请稍后重试。'; return; }
  fetch('/davua?t=' + Date.now(), { cache: 'no-store' })
    .then(function(r){ return r.text(); })
    .then(function(txt){
      if(txt === 'RUNNING'){
        setTimeout(function(){ pollDavUa(n + 1); }, 700);
        return;
      }
      if(txt === 'IDLE'){
        st.textContent = '探测没有在运行（可能被重启打断），请再点一次。';
        return;
      }
      if(txt.indexOf('DONE\n') === 0){
        var rest = txt.slice(5);
        var lines = rest.split('\n');
        var ua = '';
        for(var i = 0; i < lines.length; i++){
          if(lines[i].indexOf('UA: ') === 0)
            ua = lines[i].slice(4).replace(/^\s+|\s+$/g, '');
        }
        dt.textContent = rest;
        if(ua){
          out.value = ua;
          st.textContent = '探测完成：下面结果框里的 UA 可用，点一下全选复制，粘到数据胶囊那行最后一个 | 后面，再点「保存」。';
        } else {
          st.textContent = '探测完成：没有候选 UA 能通过，请看下面每条的返回结果。';
        }
        return;
      }
      st.textContent = '探测返回异常：' + txt.slice(0, 80);
    }).catch(function(e){
      st.textContent = '探测状态读取失败：' + (e && e.message ? e.message : e);
    });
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
    if(a.total > 6000)
      msg = '电台太多了：当前 ' + a.total + ' 台，最多 6000 台。';
    else if(a.groups > 20)
      msg = '分组太多了：当前 ' + a.groups + ' 组，最多 20 组。';
    else if(a.maxPer > 300)
      msg = '某个分组超过 300 台（最大 ' + a.maxPer + ' 台），请拆分。';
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
