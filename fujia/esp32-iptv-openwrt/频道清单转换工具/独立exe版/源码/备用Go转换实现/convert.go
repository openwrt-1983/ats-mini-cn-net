package main

// 与 Python 版 builder.py 完全一致的转换规则：
// key 只允许 [A-Za-z0-9_+-]，汉字转拼音首字母小写，重复加 _2/_3，
// 输出四份中文标注的清单。

import (
	"fmt"
	"regexp"
	"strconv"
	"strings"
)

const maxKeyLen = 8 // key 最长 8 位（含重复后缀 _2 也保证不超 8）

var (
	keyRe     = regexp.MustCompile(`^[A-Za-z0-9_+\-]+$`)
	avKeyRe   = regexp.MustCompile(`/([A-Za-z0-9_+\-]+)/av(?:[?#]|$)`)
	httpRe    = regexp.MustCompile(`(?i)^https?://`)
	avTailRe  = regexp.MustCompile(`(?i)/av(?:[?#]|$)`)
	extRe     = regexp.MustCompile(`(?i)\.(m3u8?|mp4|ts)$`)
	spaceRe   = regexp.MustCompile(`\s+`)
)

func allowedByte(b byte) bool {
	return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') ||
		(b >= '0' && b <= '9') || b == '_' || b == '+' || b == '-'
}

// slugify 汉字转拼音首字母小写；空格直接去掉（不占 key 位数）；
// 其它非法字符转下划线；折叠、去首尾、截 8 位。
func slugify(text string) string {
	var b strings.Builder
	for _, r := range text {
		// 空格（半角/全角/制表符）直接去掉，不占 key 位数
		if r == ' ' || r == '\t' || r == '　' {
			continue
		}
		if r < 128 {
			c := byte(r)
			if allowedByte(c) {
				b.WriteByte(c)
			} else {
				b.WriteByte('_')
			}
			continue
		}
		if letter := firstLetter(r); letter != "" {
			b.WriteString(letter)
		} else {
			b.WriteByte('_')
		}
	}
	s := b.String()
	for strings.Contains(s, "__") {
		s = strings.ReplaceAll(s, "__", "_")
	}
	s = strings.Trim(s, "_")
	if len(s) > maxKeyLen {
		s = s[:maxKeyLen]
	}
	return strings.TrimRight(s, "_")
}

// makeKey 返回 (key, 说明)。说明为空表示原样保留。
// cleanName 名称只保留 group-title= 之前的部分（网页属性残渣去掉），与 Python 版规则一致。
func cleanName(s string) string {
	if i := strings.Index(strings.ToLower(s), "group-title="); i >= 0 {
		s = s[:i]
	}
	return strings.TrimSpace(s)

}

func makeKey(name string, index int, used map[string]bool, url string) (string, string) {
	var base, reason string
	if name != "" && keyRe.MatchString(name) {
		base = name
		if len(base) > maxKeyLen {
			base = base[:maxKeyLen]
		}
	} else {
		base = slugify(name)
		reason = "原名字含非法字符，已生成 key"
		if base == "" && url != "" {
			last := url
			if i := strings.LastIndex(last, "/"); i >= 0 {
				last = last[i+1:]
			}
			if i := strings.Index(last, "?"); i >= 0 {
				last = last[:i]
			}
			stem := extRe.ReplaceAllString(last, "")
			base = slugify(stem)
			if base != "" {
				reason = "名字无 ASCII 字符，已改用 URL 文件名生成 key"
			}
		}
		if base == "" {
			base = "ch" + strconv.Itoa(index)
		}
	}
	key := base
	if used[key] {
		for n := 2; ; n++ {
			suffix := "_" + strconv.Itoa(n)
			candidate := base
			if len(base) > maxKeyLen-len(suffix) {
				candidate = base[:maxKeyLen-len(suffix)]
			}
			candidate += suffix
			if !used[candidate] {
				key = candidate
				break
			}
		}
		reason = "key 重复，已改为 " + key
	}
	used[key] = true
	return key, reason
}

type Entry struct {
	Group string
	Name  string
	URL   string
}

func trimParts(line, sep string) []string {
	parts := strings.Split(line, sep)
	for i := range parts {
		parts[i] = strings.TrimSpace(parts[i])
	}
	return parts
}

// parseInput 解析 txt / m3u / 频道表，规则与 Python 版一致。
func parseInput(text, defaultGroup string) []Entry {
	var entries []Entry
	group := defaultGroup
	pendingName := ""

	text = strings.TrimPrefix(text, "\ufeff")
	lines := strings.Split(strings.ReplaceAll(text, "\r\n", "\n"), "\n")
	for _, raw := range lines {
		line := strings.TrimSpace(raw)
		line = strings.TrimPrefix(line, "\ufeff")
		if line == "" {
			continue
		}
		if strings.HasPrefix(line, "#EXTINF:") {
			rest := strings.TrimPrefix(line, "#EXTINF:")
			if i := strings.Index(rest, ","); i >= 0 {
				pendingName = strings.TrimSpace(rest[i+1:])
			} else {
				pendingName = strings.TrimSpace(rest)
			}
			continue
		}
		if strings.HasPrefix(line, "#") || strings.HasPrefix(line, ";") {
			continue
		}
		if strings.HasPrefix(line, "[") && strings.HasSuffix(line, "]") {
			g := strings.TrimSpace(line[1 : len(line)-1])
			if g == "" {
				g = defaultGroup
			}
			group = g
			continue
		}
		if httpRe.MatchString(line) && pendingName != "" {
			entries = append(entries, Entry{Group: group, Name: cleanName(pendingName), URL: line})
			pendingName = ""
			continue
		}

		var g, name, url string
		switch {
		case strings.Contains(line, "|"):
			parts := trimParts(line, "|")
			switch {
			case len(parts) >= 4:
				g, name, url = parts[0], parts[1], parts[2]
			case len(parts) == 3:
				g, name, url = group, parts[0], parts[1]
			default:
				g, name, url = group, parts[0], ""
				if len(parts) > 1 {
					url = parts[1]
				}
			}
		case strings.Contains(line, ","):
			parts := trimParts(line, ",")
			g, name, url = group, parts[0], ""
			if len(parts) > 1 {
				url = parts[1]
			}
		case strings.Contains(line, "\t"):
			parts := []string{}
			for _, p := range strings.Split(line, "\t") {
				if strings.TrimSpace(p) != "" {
					parts = append(parts, strings.TrimSpace(p))
				}
			}
			g = group
			if len(parts) > 0 {
				name = parts[0]
			}
			if len(parts) > 1 {
				url = parts[1]
			}
		default:
			parts := spaceRe.Split(strings.TrimSpace(line), 2)
			g = group
			if len(parts) > 0 {
				name = strings.TrimSpace(parts[0])
			}
			if len(parts) > 1 {
				url = strings.TrimSpace(parts[1])
			}
		}
		if g == "" {
			g = group
		}
		entries = append(entries, Entry{Group: g, Name: cleanName(name), URL: url})
	}
	return entries
}

// build 生成四份清单，返回 服务端配置 / 收音机两段式 / 收音机四段式 / 检查报告。
func build(entries []Entry, routerIP, port string) (string, string, string, string) {
	used := make(map[string]bool)
	serverLines := []string{
		"# 【服务端配置文件】上传到路由器的 /opt/esp32-iptv/iptv-channels.cfg",
		"# 每行格式：频道key | 频道名称 | 视频源地址",
		"# 频道key 只能用 英文字母/数字/下划线/加号/减号，含点号或中文会被路由器判为非法、返回404",
		"#",
	}
	var oldLines, fourLines, warnings []string
	lastGroup := ""

	for i, entry := range entries {
		idx := i + 1
		name := strings.TrimSpace(entry.Name)
		url := strings.TrimSpace(entry.URL)
		group := strings.TrimSpace(entry.Group)
		if group == "" {
			group = "自定义"
		}
		if url == "" {
			warnings = append(warnings, fmt.Sprintf("第 %d 条 [%s] 没有 URL，已跳过。", idx, name))
			continue
		}

		key, reason := "", ""
		if m := avKeyRe.FindStringSubmatch(url); len(m) >= 2 && keyRe.MatchString(m[1]) && !used[m[1]] {
			key = m[1]
			used[key] = true
		} else {
			nm := name
			if nm == "" {
				nm = "ch" + strconv.Itoa(idx)
			}
			key, reason = makeKey(nm, idx, used, url)
			if avKeyRe.MatchString(url) && reason == "" {
				reason = "URL 里的 key 非法，已改为 " + key
			}
		}
		if reason != "" {
			warnings = append(warnings, fmt.Sprintf("第 %d 条 [%s] %s。", idx, name, reason))
		}

		var source string
		if avTailRe.MatchString(url) {
			warnings = append(warnings, fmt.Sprintf("第 %d 条 [%s] 输入的是板端 /av 地址，源 URL 未知，服务器行留空，请手工补源。", idx, name))
		} else {
			source = url
		}

		display := name
		if display == "" {
			display = key
		}
		if source != "" {
			serverLines = append(serverLines, fmt.Sprintf("%s|%s|%s", key, display, source))
		} else {
			serverLines = append(serverLines, fmt.Sprintf("%s|%s|", key, display))
		}

		if group != lastGroup {
			oldLines = append(oldLines, "["+group+"]")
			lastGroup = group
		}
		radioURL := fmt.Sprintf("http://%s:%s/%s/av", routerIP, port, key)
		oldLines = append(oldLines, fmt.Sprintf("%s,%s", display, radioURL))
		fourLines = append(fourLines, fmt.Sprintf("%s|%s|%s|", group, display, radioURL))
	}

	if len(warnings) == 0 {
		warnings = append(warnings, "检查通过：没有发现非法 / 重复的 key，也没有缺源条目。")
	}
	oldLines = append([]string{
		"# 【收音机列表·两段式（当前使用）】粘贴到板子 http://192.168.1.65/nettv 保存；你板子现在的列表就是这个格式",
		"# 每行格式：[分组] 下一行 频道名称,http://路由器IP:端口/频道key/av",
		"#",
	}, oldLines...)
	fourLines = append([]string{
		"# 【收音机列表·四段式（板子也支持）】粘贴到板子 http://192.168.1.65/nettv 保存；板子两种都认，可混用",
		"# 每行格式：分组 | 频道名称 | http://路由器IP:端口/频道key/av | 音频地址(留空)",
		"#",
	}, fourLines...)
	warnings = append([]string{
		"# 【检查报告】列出被自动改名的频道、重名 key、缺少地址的频道",
		"#",
	}, warnings...)

	return strings.Join(serverLines, "\n") + "\n",
		strings.Join(oldLines, "\n") + "\n",
		strings.Join(fourLines, "\n") + "\n",
		strings.Join(warnings, "\n") + "\n"
}
