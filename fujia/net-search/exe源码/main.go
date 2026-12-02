package main

// 全网搜索爬虫 · Windows 独立 exe（Go Win32 原生窗口）
// 双击直接弹窗口，不弹黑命令行；内嵌 Windows Python + crawler.py + banner.jpg。
// 后台调用 python.exe 跑 crawler.py，日志回显到窗口，生成报告到「报告输出」目录。

import (
	"archive/zip"
	"bytes"
	"context"
	_ "embed"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unicode/utf8"
	"unsafe"
)

//go:embed 内嵌文件/python.zip
var pythonZip []byte

//go:embed 内嵌文件/crawler.py
var crawlerPy []byte

//go:embed 内嵌文件/banner.jpg
var bannerJpg []byte

var (
	pyDir   string
	pyExe   string
	workDir string
)

const (
	wsChild            = 0x40000000
	wsVisible          = 0x10000000
	wsBorder           = 0x00800000
	wsVScroll          = 0x00200000
	wsTabstop          = 0x00010000
	wsOverlappedWindow = 0x00CF0000

	esMultiline   = 0x0004
	esAutoVScroll = 0x0040
	esWantReturn  = 0x1000
	esReadonly    = 0x0800
	bsPushbutton  = 0x0000
	ssLeft        = 0x0000
	csHRedraw     = 0x0002
	csVRedraw     = 0x0001

	wmCreate     = 0x0001
	wmDestroy    = 0x0002
	wmCommand    = 0x0111
	wmSetFont    = 0x0030
	wmGetText    = 0x000D
	wmGetTextLen = 0x000E
	wmSetText    = 0x000C
	emSetSel     = 0x00B1 // Edit 消息：设置选中区（配合 emReplaceSel 增量追加）
	emReplaceSel = 0x00C2 // Edit 消息：替换选中区为新文本（只动末尾，不全量重写）
	emLimitText  = 0x00C5 // Edit 消息：限制最大字符数（防止用户输入/粘贴超长文本卡死）
	wmSetIcon    = 0x0080
	wmPaste      = 0x0302      // Edit 粘贴消息（Ctrl+V 和右键菜单粘贴都会触发）
	enChange     = 0x0300      // Edit 内容变化通知
	gwlpWndProc  = ^uintptr(3) // GWLP_WNDPROC = -4 的补码表示
	wmAppLog     = 0x8001      // 有日志待取（信号，内容走 channel）
	wmAppDone    = 0x8002      // 搜索完成
	wmAppStatus  = 0x8003      // 状态更新信号

	iconBig   = 1
	iconSmall = 0
	idAppIcon = 1
	bnClicked = 0
	idcArrow  = 32512
	swShow    = 5
)

// 控件 ID
const (
	idKeywords       = 1001
	idMode           = 1002
	idProxy          = 1003
	idLimit          = 1004
	idStart          = 1005
	idOpen           = 1006
	idLog            = 1007
	idStatus         = 1008
	idClear          = 1009
	idOpenTxt        = 1010
	idOpenRadioTxt   = 1011
	idOpenPodcastTxt = 1012
)

var (
	reportTxtPath        string // report.txt 合并清单
	reportRadioTxtPath   string // report-网络电台.txt
	reportPodcastTxtPath string // report-播客.txt
)

type wndClassEx struct {
	CbSize        uint32
	Style         uint32
	LpfnWndProc   uintptr
	CbClsExtra    int32
	CbWndExtra    int32
	HInstance     syscall.Handle
	HIcon         syscall.Handle
	HCursor       syscall.Handle
	HbrBackground syscall.Handle
	LpszMenuName  *uint16
	LpszClassName *uint16
	HIconSm       syscall.Handle
}

type point struct{ X, Y int32 }

type msg struct {
	Hwnd     syscall.Handle
	Message  uint32
	WParam   uintptr
	LParam   uintptr
	Time     uint32
	Pt       point
	LPrivate uint32
}

var (
	user32   = syscall.NewLazyDLL("user32.dll")
	gdi32    = syscall.NewLazyDLL("gdi32.dll")
	kernel32 = syscall.NewLazyDLL("kernel32.dll")
	shell32  = syscall.NewLazyDLL("shell32.dll")

	procRegisterClass    = user32.NewProc("RegisterClassExW")
	procCreateWindow     = user32.NewProc("CreateWindowExW")
	procShowWindow       = user32.NewProc("ShowWindow")
	procUpdateWindow     = user32.NewProc("UpdateWindow")
	procGetMessage       = user32.NewProc("GetMessageW")
	procTranslateMessage = user32.NewProc("TranslateMessage")
	procDispatchMessage  = user32.NewProc("DispatchMessageW")
	procDefWindowProc    = user32.NewProc("DefWindowProcW")
	procPostQuitMessage  = user32.NewProc("PostQuitMessage")
	procPostMessage      = user32.NewProc("PostMessageW")
	procSendMessage      = user32.NewProc("SendMessageW")
	procEnableWindow     = user32.NewProc("EnableWindow")
	procLoadCursor       = user32.NewProc("LoadCursorW")
	procLoadIcon         = user32.NewProc("LoadIconW")
	procGetModuleHandle  = kernel32.NewProc("GetModuleHandleW")
	procCreateFont       = gdi32.NewProc("CreateFontW")
	procSetWindowText    = user32.NewProc("SetWindowTextW")
	procGetWindowText    = user32.NewProc("GetWindowTextW")
	procGetWindowTextLen = user32.NewProc("GetWindowTextLengthW")
	procMessageBox       = user32.NewProc("MessageBoxW")
	procShellExecute     = shell32.NewProc("ShellExecuteW")
	// 输入框子类化：拦截大文本粘贴（照搬频道转换器 13:40 防卡修复）
	procGetWindowLongPtr = user32.NewProc("GetWindowLongPtrW")
	procSetWindowLongPtr = user32.NewProc("SetWindowLongPtrW")
	procCallWindowProc   = user32.NewProc("CallWindowProcW")
	procOpenClipboard    = user32.NewProc("OpenClipboard")
	procCloseClipboard   = user32.NewProc("CloseClipboard")
	procGetClipboardData = user32.NewProc("GetClipboardData")
	procGlobalLock       = kernel32.NewProc("GlobalLock")
	procGlobalUnlock     = kernel32.NewProc("GlobalUnlock")
	procLstrlenW         = kernel32.NewProc("lstrlenW")

	hInstance syscall.Handle
	hFont     syscall.Handle
	controls  = map[int]syscall.Handle{}
	wndProcCB = syscall.NewCallback(wndProc)

	// 输入框子类化：拦截大文本 Ctrl+V/右键粘贴（Win32 Edit 自身粘贴处理平方级耗时）
	origInputProc uintptr
	inputProcCB   = syscall.NewCallback(inputWndProc)

	// buildVer 编译时刻时间戳：显示在标题栏，用来确认运行的是不是最新 exe
	buildVer = "v1749"

	keywordsFull  string // 粘贴的大文本完整内容留这里（输入框只放预览，防卡）
	keywordsValid bool   // 粘贴后未再手动编辑

	busy       bool
	reportPath string
	logCh      = make(chan string, 1000)
	statusCh   = make(chan string, 64)
	mainHwnd   uintptr
	logBytes   int // 日志框当前累计字节数（超限后截断重建，防 UI 线程卡死）
)

// maxLogBytes 日志框最多保留的字节数。照搬频道转换器的修复经验：
// Win32 Edit 控件塞入文字耗时接近平方级，文本越长越容易把 UI 线程堵成“未响应”。
// 超过上限就截断重建，只保留尾部最新内容（完整日志仍在报告/stdout，不影响功能）。
const maxLogBytes = 32 * 1024

func main() {
	h, _, _ := procGetModuleHandle.Call(0)
	hInstance = syscall.Handle(h)
	cur, _, _ := procLoadCursor.Call(0, idcArrow)
	iconH, _, _ := procLoadIcon.Call(uintptr(hInstance), idAppIcon)
	className, _ := syscall.UTF16PtrFromString("NetSearchCrawlerWnd")
	titleName, _ := syscall.UTF16PtrFromString("全网搜索 · 电台与播客（独立版 " + buildVer + "）")

	wc := wndClassEx{
		CbSize:        uint32(unsafe.Sizeof(wndClassEx{})),
		Style:         csHRedraw | csVRedraw,
		LpfnWndProc:   wndProcCB,
		HInstance:     hInstance,
		HIcon:         syscall.Handle(iconH),
		HCursor:       syscall.Handle(cur),
		HbrBackground: syscall.Handle(6),
		LpszClassName: className,
	}
	if r, _, _ := procRegisterClass.Call(uintptr(unsafe.Pointer(&wc))); r == 0 {
		messageBox("窗口注册失败，程序无法启动。")
		return
	}

	face, _ := syscall.UTF16PtrFromString("Microsoft YaHei")
	fh, _, _ := procCreateFont.Call(20, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0, uintptr(unsafe.Pointer(face)))
	hFont = syscall.Handle(fh)

	hwnd, _, _ := procCreateWindow.Call(0,
		uintptr(unsafe.Pointer(className)),
		uintptr(unsafe.Pointer(titleName)),
		wsOverlappedWindow,
		100, 60, 780, 600,
		0, 0, uintptr(hInstance), 0)
	if hwnd == 0 {
		messageBox("窗口创建失败，程序无法启动。")
		return
	}
	mainHwnd = hwnd
	if iconH != 0 {
		procSendMessage.Call(hwnd, wmSetIcon, iconBig, iconH)
		procSendMessage.Call(hwnd, wmSetIcon, iconSmall, iconH)
	}
	procShowWindow.Call(hwnd, swShow)
	procUpdateWindow.Call(hwnd)

	// 后台静默解压 Python，界面先出来
	go func() {
		if err := ensurePython(); err != nil {
			logCh <- "[错误] 解压内置 Python 失败：" + err.Error()
			procPostMessage.Call(mainHwnd, wmAppLog, 0, 0) // 失败也要通知 UI 刷新
		} else {
			logCh <- "内置环境就绪（Python 3.12）。可以开始搜索。"
			procPostMessage.Call(mainHwnd, wmAppLog, 0, 0)
		}
	}()

	var m msg
	for {
		r, _, _ := procGetMessage.Call(uintptr(unsafe.Pointer(&m)), 0, 0, 0)
		// GetMessage 返回 -1 表示出错、0 表示 WM_QUIT；用 uintptr 接收时 -1 是个巨大值，
		// 必须转成 int32 判断，否则出错时会陷入忙循环，窗口看起来像“未响应”。
		if int32(r) <= 0 {
			break
		}
		procTranslateMessage.Call(uintptr(unsafe.Pointer(&m)))
		procDispatchMessage.Call(uintptr(unsafe.Pointer(&m)))
	}
}

func wndProc(hwnd uintptr, m uint32, wParam, lParam uintptr) uintptr {
	switch m {
	case wmCreate:
		createControls(hwnd)
		// 子类化关键词输入框：拦截大文本 Ctrl+V/右键粘贴，防止 Edit 控件自身卡死 UI
		if h, ok := controls[idKeywords]; ok {
			prev, _, _ := procGetWindowLongPtr.Call(uintptr(h), gwlpWndProc)
			origInputProc = prev
			procSetWindowLongPtr.Call(uintptr(h), gwlpWndProc, inputProcCB)
			// 硬限制输入框最多 2048 个字符：拖放/IME/程序化输入都无法塞入长文本，
			// 从根本上杜绝“点一下输入框就卡死”（Win32 Edit 长文本点击定位平方级耗时）。
			procSendMessage.Call(uintptr(h), emLimitText, uintptr(maxKeywordsInEdit), 0)
		}
		return 0
	case wmCommand:
		// 用户手动改了关键词框：内存里的完整粘贴内容作废，以输入框当前内容为准
		if int((wParam>>16)&0xffff) == enChange && int(wParam&0xffff) == idKeywords {
			keywordsValid = false
		}
		id := int(wParam & 0xffff)
		if int((wParam>>16)&0xffff) == bnClicked {
			handleClick(hwnd, id)
		}
		return 0
	case wmAppLog:
		// UI 线程：把 channel 里的日志取出来追加。
		// 加上限：极端情况下后台短时间内塞入大量日志，若不限次取空会把 UI 线程
		// 长时间占在这里（窗口看起来“未响应”）。超过上限就再投递一条消息续处理。
		for i := 0; i < 32; i++ {
			select {
			case s := <-logCh:
				appendLog(s)
			default:
				return 0
			}
		}
		if len(logCh) > 0 {
			procPostMessage.Call(hwnd, wmAppLog, 0, 0)
		}
		return 0
	case wmAppStatus:
		for {
			select {
			case s := <-statusCh:
				setStatus(s)
			default:
				return 0
			}
		}
	case wmAppDone:
		busy = false
		if h, ok := controls[idStart]; ok {
			procEnableWindow.Call(uintptr(h), 1)
		}
		if h, ok := controls[idOpen]; ok && reportPath != "" {
			procEnableWindow.Call(uintptr(h), 1)
		}
		if h, ok := controls[idOpenRadioTxt]; ok && reportRadioTxtPath != "" {
			procEnableWindow.Call(uintptr(h), 1)
		}
		if h, ok := controls[idOpenPodcastTxt]; ok && reportPodcastTxtPath != "" {
			procEnableWindow.Call(uintptr(h), 1)
		}
		return 0
	case wmDestroy:
		procPostQuitMessage.Call(0)
		return 0
	}
	r, _, _ := procDefWindowProc.Call(hwnd, uintptr(m), wParam, lParam)
	return r
}

func makeControl(parent uintptr, class, text string, style uint32, x, y, w, h, id int) syscall.Handle {
	cp, _ := syscall.UTF16PtrFromString(class)
	tp, _ := syscall.UTF16PtrFromString(text)
	hw, _, _ := procCreateWindow.Call(0,
		uintptr(unsafe.Pointer(cp)), uintptr(unsafe.Pointer(tp)),
		uintptr(style|wsChild|wsVisible),
		uintptr(x), uintptr(y), uintptr(w), uintptr(h),
		parent, uintptr(id), uintptr(hInstance), 0)
	if hFont != 0 {
		procSendMessage.Call(hw, wmSetFont, uintptr(hFont), 1)
	}
	if id > 0 {
		controls[id] = syscall.Handle(hw)
	}
	return syscall.Handle(hw)
}

func addStatic(parent uintptr, text string, x, y, w, h, id int) {
	makeControl(parent, "Static", text, ssLeft, x, y, w, h, id)
}
func addEdit(parent uintptr, text string, id, x, y, w, h int, multiline, readonly bool) {
	style := uint32(wsBorder | wsTabstop)
	if multiline {
		style |= esMultiline | esAutoVScroll | esWantReturn | wsVScroll
	}
	if readonly {
		style |= esReadonly
	}
	makeControl(parent, "Edit", text, style, x, y, w, h, id)
}
func addButton(parent uintptr, text string, id, x, y, w, h int) {
	makeControl(parent, "Button", text, bsPushbutton|wsTabstop, x, y, w, h, id)
}

func createControls(parent uintptr) {
	addStatic(parent, "关键词（每行一个）：", 14, 12, 300, 22, 0)
	addEdit(parent, "BBC\r\nJazz\r\nESP32 网络收音机", idKeywords, 14, 34, 736, 78, true, false)

	addStatic(parent, "模式：", 14, 122, 44, 22, 0)
	addEdit(parent, "all", idMode, 60, 118, 70, 24, false, false)
	addStatic(parent, "（all/radio/podcast）", 136, 122, 182, 22, 0)
	addStatic(parent, "每种条数：", 322, 122, 74, 22, 0)
	addEdit(parent, "10", idLimit, 400, 118, 54, 24, false, false)
	addStatic(parent, "代理(留空=跟随系统)：", 462, 122, 150, 22, 0)
	addEdit(parent, "", idProxy, 614, 118, 136, 24, false, false)

	addButton(parent, "开始搜索", idStart, 14, 154, 112, 34)
	addButton(parent, "打开报告", idOpen, 132, 154, 88, 34)
	addButton(parent, "电台TXT", idOpenRadioTxt, 226, 154, 88, 34)
	addButton(parent, "播客TXT", idOpenPodcastTxt, 320, 154, 88, 34)
	addButton(parent, "清空日志", idClear, 414, 154, 88, 34)
	addStatic(parent, "状态：就绪", 508, 160, 242, 24, idStatus)

	addStatic(parent, "运行日志：", 14, 198, 200, 22, 0)
	addEdit(parent, "", idLog, 14, 220, 736, 320, true, true)
	if h, ok := controls[idOpen]; ok {
		procEnableWindow.Call(uintptr(h), 0)
	}
	if h, ok := controls[idOpenRadioTxt]; ok {
		procEnableWindow.Call(uintptr(h), 0)
	}
	if h, ok := controls[idOpenPodcastTxt]; ok {
		procEnableWindow.Call(uintptr(h), 0)
	}
}

func setText(h syscall.Handle, s string) {
	p, _ := syscall.UTF16PtrFromString(s)
	procSetWindowText.Call(uintptr(h), uintptr(unsafe.Pointer(p)))
}

func getText(h syscall.Handle) string {
	n, _, _ := procGetWindowTextLen.Call(uintptr(h))
	if n == 0 {
		return ""
	}
	buf := make([]uint16, int(n)+1)
	procGetWindowText.Call(uintptr(h), uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)))
	return syscall.UTF16ToString(buf)
}

func setStatus(s string) {
	if h, ok := controls[idStatus]; ok {
		setText(h, "状态："+s)
	}
}

// maxSingleLog 单条日志进入日志框前的上限。Win32 Edit 的 EM_REPLACESEL
// 一次塞入越小越快，8KB 是毫秒级；爬虫输出再大也只显示尾部这段。
const maxSingleLog = 8 * 1024

// clipUTF8 把字符串按 UTF-8 字符边界截到不超过 limit 字节，保留尾部最新内容。
// 关键修复：返回值严格 ≤ limit（提示前缀算在 limit 内）。旧版返回“提示+32KB”，
// 长度反而超上限，使 logBytes 永远超阈值、每条日志都触发全量重写——正是未响应根源。
func clipUTF8(s string, limit int) string {
	if len(s) <= limit {
		return s
	}
	const prefix = "…（日志过长，仅显示最新部分）\r\n"
	if limit <= len(prefix) {
		return s[len(s)-limit:]
	}
	cut := s[len(s)-(limit-len(prefix)):]
	for len(cut) > 0 && !utf8.RuneStart(cut[0]) {
		cut = cut[1:]
	}
	return prefix + cut
}

// previewHead 保留头部（关键词从第一行开始），严格 ≤ limit，按 UTF-8 边界。
func previewHead(s string, limit int) string {
	if len(s) <= limit {
		return s
	}
	const suffix = "\r\n…（词太多，框内仅显示预览；搜索使用完整内容）"
	if limit <= len(suffix) {
		return s[:limit]
	}
	cut := s[:limit-len(suffix)]
	for len(cut) > 0 && !utf8.RuneStart(cut[len(cut)-1]) {
		cut = cut[:len(cut)-1]
	}
	return cut + suffix
}

// appendIncremental 把文本增量追加到 Edit 末尾（O(1)，不重写已有内容）。
func appendIncremental(h syscall.Handle, s string) {
	procSendMessage.Call(uintptr(h), emSetSel, ^uintptr(0), ^uintptr(0))
	p, _ := syscall.UTF16PtrFromString(s)
	procSendMessage.Call(uintptr(h), emReplaceSel, 0, uintptr(unsafe.Pointer(p)))
}

// appendLog 增量追加日志。
// 旧写法超限后 getText+clipUTF8+setText 全量重写整个文本框：clipUTF8 返回值超上限，
// 导致 logBytes 永远超阈值、每条日志都全量重写，日志一多 UI 线程被堵成“未响应”。
// 新写法：超限只做 setText("") 清空（O(1)），再增量写入截断后的最新一条。
func appendLog(s string) {
	h, ok := controls[idLog]
	if !ok {
		return
	}
	s = clipUTF8(s, maxSingleLog)
	if s == "" {
		return
	}
	if logBytes+len(s) > maxLogBytes {
		setText(h, "") // 清空是 O(1)，不产生平方级耗时
		logBytes = 0
	}
	appendIncremental(h, s)
	logBytes += len(s)
}

func handleClick(hwnd uintptr, id int) {
	switch id {
	case idClear:
		if h, ok := controls[idLog]; ok {
			setText(h, "")
			logBytes = 0
		}
		keywordsFull = ""
		keywordsValid = false
		reportTxtPath = ""
		reportRadioTxtPath = ""
		reportPodcastTxtPath = ""
	case idOpen:
		if reportPath != "" {
			openWithShell(reportPath)
		}
	case idOpenTxt:
		if reportTxtPath != "" {
			openWithShell(reportTxtPath)
		}
	case idOpenRadioTxt:
		if reportRadioTxtPath != "" {
			openWithShell(reportRadioTxtPath)
		}
	case idOpenPodcastTxt:
		if reportPodcastTxtPath != "" {
			openWithShell(reportPodcastTxtPath)
		}
	case idStart:
		if busy {
			return
		}
		// 粘贴大文本时用内存里的完整内容；用户手动改过则用输入框当前内容
		kw := getText(controls[idKeywords])
		if keywordsValid && keywordsFull != "" {
			kw = keywordsFull
		}
		if strings.TrimSpace(strings.ReplaceAll(kw, "\r\n", "\n")) == "" {
			messageBox("请先输入至少一个关键词")
			return
		}
		mode := strings.TrimSpace(getText(controls[idMode]))
		if mode == "" {
			mode = "all"
		}
		limit := strings.TrimSpace(getText(controls[idLimit]))
		if limit == "" {
			limit = "10"
		}
		proxy := strings.TrimSpace(getText(controls[idProxy]))
		busy = true
		reportPath = ""
		reportTxtPath = ""
		reportRadioTxtPath = ""
		reportPodcastTxtPath = ""
		if h, ok := controls[idStart]; ok {
			procEnableWindow.Call(uintptr(h), 0)
		}
		if h, ok := controls[idOpen]; ok {
			procEnableWindow.Call(uintptr(h), 0)
		}
		if h, ok := controls[idOpenRadioTxt]; ok {
			procEnableWindow.Call(uintptr(h), 0)
		}
		if h, ok := controls[idOpenPodcastTxt]; ok {
			procEnableWindow.Call(uintptr(h), 0)
		}
		setStatus("搜索中…")
		go runCrawler(hwnd, kw, mode, limit, proxy)
	}
}

func ensurePython() error {
	if pyExe != "" {
		return nil
	}
	dir := filepath.Join(os.TempDir(), "netsearch-python")
	if _, err := os.Stat(filepath.Join(dir, ".ready")); err != nil {
		if err := extractPython(dir); err != nil {
			return err
		}
	}
	// 每次启动刷新脚本与图片，保证用最新版
	_ = os.WriteFile(filepath.Join(dir, "crawler.py"), crawlerPy, 0644)
	_ = os.WriteFile(filepath.Join(dir, "banner.jpg"), bannerJpg, 0644)
	pyDir = dir
	pyExe = filepath.Join(dir, "python.exe")
	workDir = filepath.Join(dir, "work")
	return os.MkdirAll(workDir, 0755)
}

func extractPython(dir string) error {
	if err := os.MkdirAll(dir, 0755); err != nil {
		return err
	}
	zr, err := zip.NewReader(bytes.NewReader(pythonZip), int64(len(pythonZip)))
	if err != nil {
		return err
	}
	for _, f := range zr.File {
		name := filepath.Clean(f.Name)
		if filepath.IsAbs(name) || (len(name) >= 2 && name[:2] == "..") {
			continue
		}
		target := filepath.Join(dir, name)
		if f.FileInfo().IsDir() {
			_ = os.MkdirAll(target, 0755)
			continue
		}
		_ = os.MkdirAll(filepath.Dir(target), 0755)
		rc, e := f.Open()
		if e != nil {
			continue
		}
		out, e := os.Create(target)
		if e != nil {
			rc.Close()
			continue
		}
		_, _ = io.Copy(out, rc)
		out.Close()
		rc.Close()
	}
	if err := os.WriteFile(filepath.Join(dir, ".ready"), []byte("ok"), 0644); err != nil {
		return err
	}
	return nil
}

func notifyLog()    { procPostMessage.Call(mainHwnd, wmAppLog, 0, 0) }
func notifyStatus() { procPostMessage.Call(mainHwnd, wmAppStatus, 0, 0) }

func runCrawler(hwnd uintptr, keywords, mode, limit, proxy string) {
	defer procPostMessage.Call(hwnd, wmAppDone, 0, 0)

	if pyExe == "" {
		logCh <- "[错误] 内置 Python 尚未就绪，请稍后再点一次。"
		statusCh <- "环境未就绪"
		notifyLog()
		notifyStatus()
		return
	}

	lines := strings.ReplaceAll(keywords, "\r\n", "\n")
	kwFile := filepath.Join(workDir, "keywords.txt")
	if err := os.WriteFile(kwFile, []byte(lines), 0644); err != nil {
		logCh <- "[错误] 写关键词文件失败：" + err.Error()
		notifyLog()
		statusCh <- "出错"
		notifyStatus()
		return
	}

	outDir := filepath.Join(exeDir(), "报告输出")
	_ = os.MkdirAll(outDir, 0755)

	args := []string{"crawler.py", "-f", kwFile, "--mode", mode, "-n", limit,
		"--radio-limit", limit, "--fetch-max", "40", "--workers", "10", "-o", outDir}
	if proxy == "" {
		args = append(args, "--proxy", "")
	} else {
		args = append(args, "--proxy", proxy)
	}

	logCh <- "开始搜索：" + strings.ReplaceAll(strings.TrimSpace(lines), "\n", " / ")
	notifyLog()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Minute)
	defer cancel()
	cmd := exec.CommandContext(ctx, pyExe, args...)
	cmd.Dir = pyDir
	// Windows 内置 Python 默认用 GBK 输出中文，Go 按 UTF-8 读会乱码；强制子进程 UTF-8。
	cmd.Env = append(os.Environ(), "PYTHONIOENCODING=utf-8")
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: 0x08000000} // CREATE_NO_WINDOW
	combined, exErr := cmd.CombinedOutput()
	if len(combined) > 0 {
		// 源头截断：爬虫输出可能很大，限制进入 UI 消息通道的体积。
		// 用 clipUTF8 保证按字符边界截断且严格 ≤ 上限（旧版手写拼接会超上限）。
		out := clipUTF8(string(combined), maxSingleLog)
		logCh <- out
		notifyLog()
	}
	if ctx.Err() == context.DeadlineExceeded {
		logCh <- "[错误] 搜索超时（超过 5 分钟），已终止。"
		notifyLog()
		statusCh <- "超时"
		notifyStatus()
		return
	}
	if exErr != nil {
		logCh <- "[错误] Python 执行失败：" + exErr.Error()
		notifyLog()
		statusCh <- "出错"
		notifyStatus()
		return
	}

	rp := filepath.Join(outDir, "report.html")
	rt := filepath.Join(outDir, "report.txt")
	rr := filepath.Join(outDir, "report-网络电台.txt")
	rtp := filepath.Join(outDir, "report-播客.txt")
	if _, err := os.Stat(rp); err == nil {
		reportPath = rp
		statusCh <- "完成：报告已生成"
		logCh <- "完成！报告：" + rp
	} else {
		statusCh <- "完成（未找到报告文件）"
	}
	if _, err := os.Stat(rt); err == nil {
		reportTxtPath = rt
		logCh <- "合并清单：" + rt
	}
	if _, err := os.Stat(rr); err == nil {
		reportRadioTxtPath = rr
		logCh <- "网络电台清单：" + rr
	}
	if _, err := os.Stat(rtp); err == nil {
		reportPodcastTxtPath = rtp
		logCh <- "播客清单：" + rtp
	}
	notifyStatus()
	notifyLog()
}

func exeDir() string {
	p, err := os.Executable()
	if err != nil {
		return "."
	}
	return filepath.Dir(p)
}

func openWithShell(path string) {
	p, _ := syscall.UTF16PtrFromString(path)
	op, _ := syscall.UTF16PtrFromString("open")
	procShellExecute.Call(0, uintptr(unsafe.Pointer(op)), uintptr(unsafe.Pointer(p)), 0, 0, swShow)
}

// getClipboardText 读取剪贴板 Unicode 文本（拦截粘贴用）。
func getClipboardText() string {
	if r, _, _ := procOpenClipboard.Call(0); r == 0 {
		return ""
	}
	defer procCloseClipboard.Call()
	h, _, _ := procGetClipboardData.Call(13) // CF_UNICODETEXT
	if h == 0 {
		return ""
	}
	p, _, _ := procGlobalLock.Call(h)
	if p == 0 {
		return ""
	}
	defer procGlobalUnlock.Call(h)
	n, _, _ := procLstrlenW.Call(p)
	if n == 0 {
		return ""
	}
	return syscall.UTF16ToString(unsafe.Slice((*uint16)(unsafe.Pointer(p)), int(n)+1))
}

// inputWndProc 关键词输入框的子类过程：大于 16KB 的粘贴改走“完整内容留内存 +
// 输入框只放预览”的防卡通道，直接吞掉消息不让 Edit 控件自己粘（那会卡主线程）。
// maxKeywordsInEdit 关键词输入框允许直接存放的最大字节数。
// Win32 Edit 对长文本的点击定位、光标移动、重绘都是平方级耗时——用户反馈
// “点一下搜索框就未响应”，正是输入框里被塞进大文本后点击定位卡死。
// 关键词本来就应该是短词（每行一个），把上限压到 2KB，超出的完整内容留内存。
const maxKeywordsInEdit = 2 * 1024

func inputWndProc(h uintptr, m uint32, w, l uintptr) uintptr {
	if m == wmPaste {
		txt := getClipboardText()
		if len(txt) > maxKeywordsInEdit {
			if len(txt) > 2*1024*1024 {
				setStatus("剪贴板内容过大（超过 2MB），已拒绝粘贴以防卡死。")
				return 0
			}
			keywordsFull = txt
			// setText 会触发 EN_CHANGE 清掉 keywordsValid，所以之后置回。
			// 预览压到 1KB：关键词框只放极短预览，点击/编辑不可能卡。
			setText(syscall.Handle(h), previewHead(txt, 1024))
			keywordsValid = true
			setStatus(fmt.Sprintf("已粘贴大文本（%d 字节）：完整内容参与搜索，输入框仅显示短预览。", len(txt)))
			return 0 // 吞掉消息，不让 Edit 控件自己粘长文本（那会卡主线程）
		}
	}
	r, _, _ := procCallWindowProc.Call(origInputProc, h, uintptr(m), w, l)
	return r
}

func messageBox(text string) {
	t, _ := syscall.UTF16PtrFromString(text)
	c, _ := syscall.UTF16PtrFromString("提示")
	procMessageBox.Call(0, uintptr(unsafe.Pointer(t)), uintptr(unsafe.Pointer(c)), 0x40)
}
