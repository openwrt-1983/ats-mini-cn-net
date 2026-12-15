# 网络电视频道清单转换器

把「导入文件 / 手工填入的频道链接」一次导出成两份可用清单：

| 输出文件 | 给谁用 | 格式 |
|---|---|---|
| `iptv-channels.cfg.txt` | 软路由 `/opt/esp32-iptv/iptv-channels.cfg` | `key\|频道名\|源URL` |
| `nettv-list-old.txt` | 收音机网页 `/nettv` 粘贴 | `[分组]` + `频道名,http://192.168.1.100:6666/key/av` |
| `nettv-list-four.txt` | 收音机网页 `/nettv` 粘贴 | `分组\|频道名\|http://192.168.1.100:6666/key/av\|` |
| `report.txt` | 检查报告 | 改了哪些 key、重复、缺源 |

> 两种收音机格式固件都认；默认推荐 `nettv-list-old.txt`（设备 `/nettv` 回显也是这个格式）。

## 内置规则

1. **key 只准 `[A-Za-z0-9_+-]`**。这是路由器 `iptv-http.sh` 的硬校验，带点号 `.` 或中文的 key 会被判 `非法频道 key` 并返回 404，ffmpeg 根本不启动。
2. 点号、中文等非法字符 → `_`；连续 `__` 折叠；首尾 `_` 去掉。
3. 全中文名字没有 ASCII 字符时，优先用源 URL 文件名当 key（如 `cctv4.m3u8` → `cctv4`）；仍没有则用 `ch<序号>`。
4. key 重复自动加 `_2`、`_3`…；合法 key（如 `cctv1`）原样保留。
5. 收音机侧音频 URL **恒为空**，四段式末尾的 `|` 必须保留（单连接 `/av` 声音已随视频来）。
6. 输入若是板端 `/av` 地址，源 URL 无法反推，服务器行留空并在报告里提醒手工补。
7. 空行、`#` / `;` 注释、`[分组]` 行自动处理。

## 输入格式

一行一条，支持混用：

```
[央视]
cctv1,http://example.com/cctv1.m3u8
cctv2|http://example.com/cctv2.m3u8
央视|央视四套|http://example.com/cctv4.m3u8|

#EXTINF:0,山东有线IPV6
http://[2001:db8:...]/index.m3u8
```

也支持 tab / 空格分隔：`频道名 源URL`。

## 怎么用

### 已跑通的 Python 参考实现（本环境验证过）

```bash
python3 builder.py input-example.txt --output-dir out \
  --router-ip 192.168.1.100 --port 6666 --group 自定义
```

不传输入文件则读标准输入。示例输出见 `example-output/`。

### 易语言版

`易语言源码.txt` 是代码文本，用 e2txt 的【TXT转E】还原成 `.e`，或粘进易语言 5.x IDE 后编译。命令行：

```
iptv-builder.exe 输入.txt 输出目录 [路由器IP] [端口] [默认分组]
```

本环境没有易语言 IDE，无法编译 `.e`；若编译报错，把**行号和报错原文**发我，我按报错改（这就是你要的“看看哪个地方不好，再改”）。

## 与项目规则的对应

- 对应台账 `ats-mini/实施规划.md` R192。
- 非固件改动：不编译、不升 build-tag、不动 `out/` 里的固件。
- 导出的服务器文件**不会自动覆盖**路由器上的 `iptv-channels.cfg`，需要确认后再复制。
