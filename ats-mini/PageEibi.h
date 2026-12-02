#ifndef PAGE_EIBI_H
#define PAGE_EIBI_H

#include <Arduino.h>

static const char pageEibiTitle[] PROGMEM = "ATS-Mini 导入 EiBi 时间表";

static const char pageEibi[] PROGMEM = R"HTML(<H1>{{title}}</H1>
{{{navigation}}}
<TABLE COLUMNS="2">
<TR><TH COLSPAN="2" CLASS="HEADING">EiBi 是做什么的</TH></TR>
<TR><TD COLSPAN="2">
EiBi 是短波广播的频率/时间表。收音机用它显示当前频率上是哪个电台、什么时段播出；
不导入也能正常收听，只是不显示台名。
<P>表放在 PSRAM（内存）里，<B>重启或断电后会清空</B>，需要重新导入或重新下载；不占用 flash。
<P>文本下载：<A HREF="http://eibispace.de/dx/eibi.txt">http://eibispace.de/dx/eibi.txt</A>
</TD></TR>
<TR><TH COLSPAN="2" CLASS="HEADING">自定义下载源</TH></TR>
<TR><TD COLSPAN="2">
<FORM METHOD="POST" ACTION="/eibi">
<INPUT TYPE="HIDDEN" NAME="action" VALUE="urls">
源1 <INPUT TYPE="TEXT" NAME="url1" VALUE="{{url1}}" MAXLENGTH="199"><BR>
源2 <INPUT TYPE="TEXT" NAME="url2" VALUE="{{url2}}" MAXLENGTH="199"><BR>
源3 <INPUT TYPE="TEXT" NAME="url3" VALUE="{{url3}}" MAXLENGTH="199"><BR>
<SMALL>http:// 或 https:// 开头，留空表示不用。下载时按 源1→源2→源3→内置 顺序尝试，屏幕上会显示当前用的地址</SMALL><BR>
<INPUT TYPE="SUBMIT" VALUE="保存下载源">
</FORM>
</TD></TR>
<TR><TH COLSPAN="2" CLASS="HEADING">导入 eibi.txt</TH></TR>
<TR><TD COLSPAN="2">
<FORM METHOD="POST" ACTION="/eibi" ENCTYPE="multipart/form-data">
<INPUT TYPE="FILE" NAME="eibi" ACCEPT=".txt" REQUIRED><BR>
<SMALL>先在手机/电脑把 eibi.txt 下载下来，再在这里选择文件。上传成功后，还要到收音机 <B>设置 → 手动 EiBi</B> 按一下，才会转换/刷新台名</SMALL><BR>
<INPUT TYPE="SUBMIT" VALUE="导入">
</FORM>
<P>{{note}}</P>
<P>当前：{{status}}
</TD></TR>
</TABLE>
)HTML";

#endif // PAGE_EIBI_H
