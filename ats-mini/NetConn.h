#pragma once

// 网络共享的多连接列表（Samba / WebDAV / Subsonic 各最多 9 条）。
//
// 文件 /netconn.txt、网页编辑框、配置备份三者同一格式，按协议分节，
// 名称后接逗号，其余字段用 '|' 分隔：
//
//   # ---- Samba ----
//   家里NAS,192.168.1.100|mp3|admin|admin
//   # ---- WebDAV ----
//   NAS网盘,http://192.168.1.100:8888/mp3/|admin|admin
//   数据胶囊,https://data.cstcloud.cn/dav/|user|pass|Zotero/8.0
//   # ---- Subsonic ----
//   家里音乐,http://192.168.1.100|4534|admin|admin|0|
//
// R690：WebDAV 第 4 段（密码后面再一个 |）是「连接内 UA」，可省略；
// 填了就先用它连，不通（403）自动退回内置 UA（NetShare.h NETSHARE_DAV_UA）。
//
// 旧写法（[Samba] 分节 + 全部逗号）仍能解析，便于老文件/老备份继续用。
//
// Samba 的主机一栏不能带 http:// / https:// / smb:// 前缀；
// WebDAV 按地址前缀决定 http/https（不写前缀按 http）；
// Subsonic 地址带前缀就以它为准，不带时看最后的 https 位（1 加密 / 0 明文）。
//
// 选中的连接通过 ncApply() 写进原有的单份配置（cfg.smbHost / davUrl /
// subsonic 那套），所以浏览、播放、缓存这些老代码一行都不用改。

#define NC_KIND_SMB   0
#define NC_KIND_DAV   1
#define NC_KIND_SUB   2
#define NC_KIND_COUNT 3
#define NC_PER_KIND   9
#define NC_PATH       "/netconn.txt"

// 首次启动时若 /netconn.txt 不存在，用当前单份配置生成第一条（迁移）。
void ncInit();

int  ncCount(int kind);
const char *ncName(int kind, int idx);
int  ncActive(int kind);
void ncSetActive(int kind, int idx);

// R160：把列表里等于 from 的地址原地改成 to（WebDAV 从 http 升到 https 后
// 落盘到 /netconn.txt，否则下次 ncApply() 又把 http 覆盖回来）。
// 返回改动的条数。
int  ncFixUrl(int kind, const char *from, const char *to);

// 把第 idx 条写进当前生效的配置（会顺带保存各协议自己的 cfg 文件）。
bool ncApply(int kind, int idx);

// 网页用：整段文本的导出 / 导入（导入失败 err 里带第几行的问题）。
String ncText();
bool ncSetText(const char *text, String &err);

// 整份文本（分节标题 + 竖线字段），网页框、/netconn.txt、配置备份共用。
String ncTextSections();
// R224：PSRAM 版文本生成器，返回 PSRAM 缓冲（调用方 free），零内部堆 String。
bool ncTextSectionsTo(char **out, size_t *len);

// 从 "# ---- Samba ----" 这类分节标题认出协议，认不出返回 -1。
int ncKindFromHeader(const char *line);

// 第 idx 条连接在列表里显示的副标题（主机/地址 + 共享或端口）。
String ncSubtitle(int kind, int idx);
