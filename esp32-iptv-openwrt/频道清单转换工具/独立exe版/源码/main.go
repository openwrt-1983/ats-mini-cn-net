package main

// 真正的独立窗口程序：双击 exe 直接弹出 Win32 原生窗口，
// 不启动本地服务、不打开浏览器、不依赖 Python。

import (
	"archive/zip"
	"bytes"
	"context"
	"embed"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
	"unicode/utf8"
	"unsafe"
)

// 内嵌 Windows Python 解释器与真正的 Python 转换源码
//go:embed 内嵌文件/python.zip
var pythonZip []byte

//go:embed 内嵌文件/builder.py
var builderPy []byte

var _ embed.FS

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

	esMultiline    = 0x0004
	esAutoVScroll  = 0x0040
	esWantReturn   = 0x1000
	esReadonly     = 0x0800
	bsPushbutton   = 0x0000
	ssLeft         = 0x0000
	csHRedraw      = 0x0002
	csVRedraw      = 0x0001

	wmCreate        = 0x0001
	wmDestroy       = 0x0002
	wmCommand       = 0x0111
	wmSetFont       = 0x0030
	wmGetText       = 0x000D
	wmGetTextLength = 0x000E
	wmSetText       = 0x000C
	wmSize          = 0x0005
	wmSetIcon       = 0x0080
	wmAppConvertDone = 0x8001 // 自定义：后台转换完成通知（WM_APP+1）
	wmAppSetStatus   = 0x8002 // 自定义：后台线程更新状态栏

	iconBig    = 1 // ICON_BIG
	iconSmall  = 0 // ICON_SMALL
	idAppIcon  = 1 // 资源图标 ID（go-winres 默认第一个图标为 1）

	bnClicked = 0
	enChange  = 0x0300 // Edit 内容变化通知
	wmPaste   = 0x0302 // Edit 粘贴消息（Ctrl+V 和右键菜单粘贴都会触发）
	// GWLP_WNDPROC = -4，用 ^uintptr(3) 表示补码（避免常量溢出）
	gwlpWndProc = ^uintptr(3)
	swShow      = 5

	ofnExplorer      = 0x00080000
	ofnFileMustExist = 0x00001000
	ofnHideReadOnly  = 0x00000004
	bifReturnFSDirs  = 0x00000001
	idcArrow         = 32512
)

const (
	idInput   = 1001
	idIP      = 1002
	idPort    = 1003
	idGroup   = 1004
	idImport  = 1005
	idConvert = 1006
	idClear   = 1007
	idPaste   = 1008 // 粘贴：剪贴板内容粘进输入框
	idCopy    = 1009 // 复制：当前标签结果完整复制到剪贴板
	idTab1    = 1101
	idTab2    = 1102
	idTab3    = 1103
	idTab4    = 1104
	idOutView = 1105
	idSave    = 1106
	idStatus  = 1107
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

type point struct {
	X int32
	Y int32
}

type msg struct {
	Hwnd     syscall.Handle
	Message  uint32
	WParam   uintptr
	LParam   uintptr
	Time     uint32
	Pt       point
	LPrivate uint32
}

type openFileName struct {
	LStructSize       uint32
	HwndOwner         syscall.Handle
	HInstance         syscall.Handle
	LpstrFilter       *uint16
	LpstrCustomFilter *uint16
	NMaxCustFilter    uint32
	NFilterIndex      uint32
	LpstrFile         *uint16
	NMaxFile          uint32
	LpstrFileTitle    *uint16
	NMaxFileTitle     uint32
	LpstrInitialDir   *uint16
	LpstrTitle        *uint16
	Flags             uint32
	NFileOffset       uint16
	NFileExtension    uint16
	LpstrDefExt       *uint16
	LCustData         uintptr
	LpfnHook          uintptr
	LpTemplateName    *uint16
}

type browseInfo struct {
	HwndOwner       syscall.Handle
	PidlRoot        uintptr
	LpszDisplayName *uint16
	LpszTitle       *uint16
	UlFlags         uint32
	LpfnCallback    uintptr
	LParam          uintptr
	IImage          int32
}

var (
	user32   = syscall.NewLazyDLL("user32.dll")
	gdi32    = syscall.NewLazyDLL("gdi32.dll")
	kernel32 = syscall.NewLazyDLL("kernel32.dll")
	comdlg32 = syscall.NewLazyDLL("comdlg32.dll")
	shell32  = syscall.NewLazyDLL("shell32.dll")
	ole32    = syscall.NewLazyDLL("ole32.dll")

	procRegisterClass       = user32.NewProc("RegisterClassExW")
	procCreateWindow        = user32.NewProc("CreateWindowExW")
	procShowWindow          = user32.NewProc("ShowWindow")
	procUpdateWindow        = user32.NewProc("UpdateWindow")
	procGetMessage          = user32.NewProc("GetMessageW")
	procTranslateMessage    = user32.NewProc("TranslateMessage")
	procDispatchMessage     = user32.NewProc("DispatchMessageW")
	procDefWindowProc       = user32.NewProc("DefWindowProcW")
	procPostQuitMessage     = user32.NewProc("PostQuitMessage")
	procPostMessage         = user32.NewProc("PostMessageW")
	procSendMessage         = user32.NewProc("SendMessageW")
	procEnableWindow        = user32.NewProc("EnableWindow")
	procOpenClipboard       = user32.NewProc("OpenClipboard")
	procCloseClipboard      = user32.NewProc("CloseClipboard")
	procEmptyClipboard      = user32.NewProc("EmptyClipboard")
	procSetClipboardData    = user32.NewProc("SetClipboardData")
	procGetClipboardData    = user32.NewProc("GetClipboardData")
	procGlobalAlloc         = kernel32.NewProc("GlobalAlloc")
	procGlobalLock          = kernel32.NewProc("GlobalLock")
	procGlobalUnlock        = kernel32.NewProc("GlobalUnlock")
	procLstrlenW            = kernel32.NewProc("lstrlenW")
	procGetWindowLongPtr    = user32.NewProc("GetWindowLongPtrW")
	procSetWindowLongPtr    = user32.NewProc("SetWindowLongPtrW")
	procCallWindowProc      = user32.NewProc("CallWindowProcW")
	procSetWindowText       = user32.NewProc("SetWindowTextW")
	procGetWindowText       = user32.NewProc("GetWindowTextW")
	procGetWindowTextLength = user32.NewProc("GetWindowTextLengthW")
	procLoadCursor          = user32.NewProc("LoadCursorW")
	procLoadIcon            = user32.NewProc("LoadIconW")
	procMessageBox          = user32.NewProc("MessageBoxW")
	procGetModuleHandle     = kernel32.NewProc("GetModuleHandleW")
	procCreateFont          = gdi32.NewProc("CreateFontW")
	procGetOpenFileName     = comdlg32.NewProc("GetOpenFileNameW")
	procSHBrowseForFolder   = shell32.NewProc("SHBrowseForFolderW")
	procSHGetPathFromIDList = shell32.NewProc("SHGetPathFromIDListW")
	procCoTaskMemFree       = ole32.NewProc("CoTaskMemFree")

	hInstance syscall.Handle
	hFont     syscall.Handle
	controls  = map[int]syscall.Handle{}
	wndProcCB = syscall.NewCallback(wndProc)

	// R199：输入框控件子类化，拦截大文本 Ctrl+V/右键粘贴。
	// Windows Edit 控件自身的粘贴处理是平方级耗时，粘几 MB 会把 UI
	// 主线程堵死几秒到几十秒（表现为“未响应”）。大文本一律改走
	// “完整内容留内存 + 输入框只放预览”的防卡通道。
	origInputProc uintptr
	inputProcCB   = syscall.NewCallback(inputWndProc)

	// buildVer 版本号：显示在标题栏和状态栏，用于确认运行的是新版 exe
	buildVer = "v1338"

	results     [4]string // 四份转换结果：服务端 / 两段式 / 四段式 / 报告
	curTab      = 0       // 当前显示的标签
	convertBusy bool     // 是否正在后台转换，防重复点击
	// R195：导入的完整清单留在内存里，界面只放前 200KB 预览。
	// Win32 Edit 控件塞几百 KB～2MB 文字时 SetWindowText 耗时接近平方级，
	// 会把 UI 主线程堵住几秒以上，Windows 就判“未响应”。
	importedFull  string // 导入文件的完整内容（参与转换）
	importedValid bool   // 导入后用户是否没有再手动编辑过输入框
	bgMu          sync.Mutex
	bgStatus      string   // 后台线程写、UI 线程读的状态文字
	bgResult      [4]string
	bgErr         string
)

// maxDisplayBytes 界面文本框单次最多显示的字节数（按 UTF-8 截断到字符边界）。
// 注意：Win32 Edit 控件 SetWindowText 的耗时随文本长度接近平方级增长，
// 200KB 在部分电脑上仍会卡 UI 主线程好几秒（表现为“未响应”），
// 所以预览上限压到 32KB（实测毫秒级）；完整内容始终留在内存，保存时才写盘。
const maxDisplayBytes = 32 * 1024

// previewOf 返回适合放进文本框的预览版本；过长时截断并附提示。
func previewOf(s string) string {
	if len(s) <= maxDisplayBytes {
		return s
	}
	cut := s[:maxDisplayBytes]
	// 回退到 UTF-8 字符边界，避免截出半个汉字
	for len(cut) > 0 && !utf8.RuneStart(cut[len(cut)-1]) {
		cut = cut[:len(cut)-1]
	}
	cut = strings.TrimSuffix(cut, string([]byte{0xEF, 0xBF, 0xBD})) // 兜底去 U+FFFD
	return cut + "\r\n\r\n……（内容过长，此处仅显示前 32KB；" +
		"转换与保存仍使用完整内容，点“保存全部结果到文件夹”写完整文件）"
}

func main() {
	// 快速探测：内置 Python 已解压好就直接用；
	// 没解压过则推迟到点“开始转换”时在后台解压。
	// 关键：首次解压（几百个文件）绝不能堵在窗口出现之前，否则双击 exe
	// 后窗口迟迟不弹出、或刚弹出就被 Windows 判“未响应”。
	pyDir = filepath.Join(os.TempDir(), "iptv-builder-python")
	if _, err := os.Stat(filepath.Join(pyDir, ".ready")); err == nil {
		_ = os.WriteFile(filepath.Join(pyDir, "builder.py"), builderPy, 0644)
		pyExe = filepath.Join(pyDir, "python.exe")
		workDir = filepath.Join(pyDir, "work")
		_ = os.MkdirAll(workDir, 0755)
	} else {
		pyDir = "" // 需要后台解压，见 ensurePython()
	}

	h, _, _ := procGetModuleHandle.Call(0)
	hInstance = syscall.Handle(h)

	cur, _, _ := procLoadCursor.Call(0, idcArrow)
	iconH, _, _ := procLoadIcon.Call(uintptr(hInstance), idAppIcon) // 收音机图标
	className, _ := syscall.UTF16PtrFromString("ATSIPTVBuilderWnd")
	titleName, _ := syscall.UTF16PtrFromString("ATS-Mini 频道清单转换器（独立版 " + buildVer + "）")

	wc := wndClassEx{
		CbSize:        uint32(unsafe.Sizeof(wndClassEx{})),
		Style:         csHRedraw | csVRedraw,
		LpfnWndProc:   wndProcCB,
		HInstance:     hInstance,
		HIcon:         syscall.Handle(iconH),
		HCursor:       syscall.Handle(cur),
		HbrBackground: syscall.Handle(6), // COLOR_WINDOW + 1
		LpszClassName: className,
	}
	r, _, _ := procRegisterClass.Call(uintptr(unsafe.Pointer(&wc)))
	if r == 0 {
		messageBox("窗口注册失败，程序无法启动。")
		return
	}

	face, _ := syscall.UTF16PtrFromString("Microsoft YaHei")
	fh, _, _ := procCreateFont.Call(
		20, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
		uintptr(unsafe.Pointer(face)),
	)
	hFont = syscall.Handle(fh)

	hwnd, _, _ := procCreateWindow.Call(
		0,
		uintptr(unsafe.Pointer(className)),
		uintptr(unsafe.Pointer(titleName)),
		wsOverlappedWindow,
		120, 80, 700, 500,
		0, 0, uintptr(hInstance), 0,
	)
	if hwnd == 0 {
		messageBox("窗口创建失败，程序无法启动。")
		return
	}
	if iconH != 0 {
		procSendMessage.Call(hwnd, wmSetIcon, iconBig, iconH)
		procSendMessage.Call(hwnd, wmSetIcon, iconSmall, iconH)
	}
	procShowWindow.Call(hwnd, swShow)
	procUpdateWindow.Call(hwnd)

	var m msg
	for {
		ret, _, _ := procGetMessage.Call(uintptr(unsafe.Pointer(&m)), 0, 0, 0)
		if int32(ret) <= 0 {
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
		// 子类化输入框：拦截 Ctrl+V / 右键粘贴的大文本
		if h, ok := controls[idInput]; ok {
			prev, _, _ := procGetWindowLongPtr.Call(uintptr(h), uintptr(gwlpWndProc))
			origInputProc = prev
			procSetWindowLongPtr.Call(uintptr(h), uintptr(gwlpWndProc), uintptr(inputProcCB))
		}
		return 0
	case wmCommand:
		id := int(wParam & 0xffff)
		code := int((wParam >> 16) & 0xffff)
		if code == bnClicked {
			handleClick(hwnd, id)
		} else if code == enChange && id == idInput {
			// 用户在输入框里手动改了内容：导入的“完整原文”作废，
			// 之后转换以输入框当前内容为准。
			importedValid = false
		}
		return 0
	case wmAppSetStatus:
		// 后台线程请求更新状态栏（在 UI 线程执行，安全）
		bgMu.Lock()
		s := bgStatus
		bgMu.Unlock()
		setStatus(s)
		return 0
	case wmAppConvertDone:
		// 后台线程转换完成（在 UI 线程执行，安全）
		bgMu.Lock()
		errMsg := bgErr
		r := bgResult
		bgMu.Unlock()
		convertBusy = false
		// 恢复被禁用的按钮
		if h, ok := controls[idConvert]; ok {
			procEnableWindow.Call(uintptr(h), 1)
		}
		if h, ok := controls[idImport]; ok {
			procEnableWindow.Call(uintptr(h), 1)
		}
		if errMsg != "" {
			setStatus("转换失败：" + errMsg)
			return 0
		}
		results = r
		curTab = 0
		showResult()
		setStatus("转换完成：点①②③④标签查看四份结果。")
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
	hw, _, _ := procCreateWindow.Call(
		0,
		uintptr(unsafe.Pointer(cp)),
		uintptr(unsafe.Pointer(tp)),
		uintptr(style|wsChild|wsVisible),
		uintptr(x), uintptr(y), uintptr(w), uintptr(h),
		parent, uintptr(id), uintptr(hInstance), 0,
	)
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
	// 第一行：IP / 端口 / 分组（700 宽一行放得下）
	addStatic(parent, "服务器IP：", 12, 12, 92, 24, 0)
	addEdit(parent, "192.168.1.2", idIP, 104, 8, 140, 26, false, false)
	addStatic(parent, "端口：", 252, 12, 50, 24, 0)
	addEdit(parent, "6666", idPort, 302, 8, 70, 26, false, false)
	addStatic(parent, "默认分组：", 380, 12, 92, 24, 0)
	addEdit(parent, "自定义", idGroup, 472, 8, 200, 26, false, false)

	// 输入区
	addStatic(parent, "原始频道清单（粘贴或导入）：", 12, 42, 320, 24, 0)
	addEdit(parent, "", idInput, 12, 68, 660, 100, true, false)

	// 按钮行
	addButton(parent, "导入文件", idImport, 12, 174, 110, 30)
	addButton(parent, "粘贴", idPaste, 128, 174, 90, 30)
	addButton(parent, "开始转换", idConvert, 224, 174, 120, 30)
	addButton(parent, "复制结果", idCopy, 350, 174, 110, 30)
	addButton(parent, "清空", idClear, 466, 174, 100, 30)

	// 结果区：四个标签 + 一个大框
	addStatic(parent, "转换结果（点标签切换）：", 12, 210, 320, 24, 0)
	addButton(parent, "①服务端", idTab1, 12, 236, 160, 28)
	addButton(parent, "②两段式", idTab2, 180, 236, 160, 28)
	addButton(parent, "③四段式", idTab3, 348, 236, 160, 28)
	addButton(parent, "④报告", idTab4, 516, 236, 156, 28)
	addEdit(parent, "", idOutView, 12, 270, 660, 128, true, true)

	// 保存 + 状态（同一行）
	addButton(parent, "保存全部结果到文件夹", idSave, 12, 406, 220, 32)
	addStatic(parent, "状态：就绪（版本 "+buildVer+"）", 244, 412, 428, 24, idStatus)
}

func setText(h syscall.Handle, s string) {
	p, _ := syscall.UTF16PtrFromString(s)
	procSetWindowText.Call(uintptr(h), uintptr(unsafe.Pointer(p)))
}

func getText(h syscall.Handle) string {
	n, _, _ := procGetWindowTextLength.Call(uintptr(h))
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

// cfUnicodeText = 13（CF_UNICODETEXT）
func setClipboardText(s string) bool {
	if r, _, _ := procOpenClipboard.Call(0); r == 0 {
		return false
	}
	defer procCloseClipboard.Call()
	procEmptyClipboard.Call()
	u16, err := syscall.UTF16FromString(s)
	if err != nil {
		return false
	}
	h, _, _ := procGlobalAlloc.Call(0x0002 /*GMEM_MOVEABLE*/, uintptr(len(u16))*2)
	if h == 0 {
		return false
	}
	p, _, _ := procGlobalLock.Call(h)
	if p == 0 {
		return false
	}
	copy(unsafe.Slice((*uint16)(unsafe.Pointer(p)), len(u16)), u16)
	procGlobalUnlock.Call(h)
	r, _, _ := procSetClipboardData.Call(13, h)
	return r != 0
}

func getClipboardText() string {
	if r, _, _ := procOpenClipboard.Call(0); r == 0 {
		return ""
	}
	defer procCloseClipboard.Call()
	h, _, _ := procGetClipboardData.Call(13)
	if h == 0 {
		return ""
	}
	p, _, _ := procGlobalLock.Call(h)
	if p == 0 {
		return ""
	}
	defer procGlobalUnlock.Call(h)
	n, _, _ := procLstrlenW.Call(p) // 不含结尾 0 的字符数
	if n == 0 {
		return ""
	}
	return syscall.UTF16ToString(unsafe.Slice((*uint16)(unsafe.Pointer(p)), int(n)+1))
}

// showResult 按当前标签显示对应的一份结果。
// 结果可能很大：界面只放预览，保存时才写完整内容（防主线程卡死）。
func showResult() {
	if curTab < 0 || curTab > 3 {
		curTab = 0
	}
	if h, ok := controls[idOutView]; ok {
		setText(h, previewOf(results[curTab]))
	}
}

func handleClick(owner uintptr, id int) {
	switch id {
	case idImport:
		path := openFileDialog(owner)
		if path == "" {
			return
		}
		b, err := os.ReadFile(path)
		if err != nil {
			setStatus("读取失败：" + err.Error())
			return
		}
		b = bytes.TrimPrefix(b, []byte{0xEF, 0xBB, 0xBF})
		// 防止超大文件一次性塞进 Edit 控件把 UI 线程卡死
		if len(b) > 2*1024*1024 {
			setStatus("文件过大（超过 2MB），为防止程序卡住已拒绝导入。")
			return
		}
		importedFull = string(b)
		// 界面只放预览，避免 SetWindowText 卡住主线程；
		// setText 会触发 EN_CHANGE 把 importedValid 清掉，所以要在它之后置回。
		setText(controls[idInput], previewOf(importedFull))
		importedValid = true
		setStatus(fmt.Sprintf("已导入：%s（%d 字节，完整内容参与转换，输入框仅显示预览）",
			filepath.Base(path), len(b)))

	case idConvert:
		// 防重复点击：正在转换时直接忽略
		if convertBusy {
			return
		}
		// 导入后未编辑 → 用完整原文；用户改过 → 以输入框当前内容为准
		var input string
		if importedValid && importedFull != "" {
			input = importedFull
		} else {
			input = getText(controls[idInput])
		}
		ip := strings.TrimSpace(getText(controls[idIP]))
		if ip == "" {
			ip = "192.168.1.2"
		}
		port := strings.TrimSpace(getText(controls[idPort]))
		if port == "" {
			port = "6666"
		}
		group := strings.TrimSpace(getText(controls[idGroup]))
		if group == "" {
			group = "自定义"
		}
		convertBusy = true
		setStatus("正在转换，请稍候……")
		// 转换期间禁用按钮，给出明确的“正在忙”反馈，
		// 避免用户以为卡死而反复点击。
		procEnableWindow.Call(uintptr(controls[idConvert]), 0)
		procEnableWindow.Call(uintptr(controls[idImport]), 0)
		// 关键：放后台线程执行，绝不阻塞 UI 消息循环，否则窗口会“无响应”。
		go runConvertAsync(owner, input, ip, port, group)

	case idPaste:
		// 从剪贴板粘贴清单。与导入同样走“完整内容留内存 + 界面只放预览”，
		// 防止大文本粘进文本框把 UI 主线程卡死。
		txt := getClipboardText()
		if txt == "" {
			setStatus("剪贴板里没有可用的文本内容，请先在别处复制清单。")
			return
		}
		if len(txt) > 2*1024*1024 {
			setStatus("剪贴板内容过大（超过 2MB），为防止程序卡住已拒绝。")
			return
		}
		importedFull = txt
		// setText 会触发 EN_CHANGE 把 importedValid 清掉，所以要在它之后置回。
		setText(controls[idInput], previewOf(importedFull))
		importedValid = true
		setStatus(fmt.Sprintf("已粘贴剪贴板内容（%d 字节，完整内容参与转换，输入框仅显示预览）", len(txt)))

	case idCopy:
		// 把当前标签那份结果的完整内容复制到剪贴板（不是只复制预览）。
		if results[curTab] == "" {
			setStatus("还没有可复制的结果，请先点“开始转换”。")
			return
		}
		tabNames := [4]string{"①服务端", "②两段式", "③四段式", "④报告"}
		if setClipboardText(results[curTab]) {
			setStatus(fmt.Sprintf("已复制「%s」完整内容（%d 字节）到剪贴板，可直接去别处粘贴。", tabNames[curTab], len(results[curTab])))
		} else {
			setStatus("复制失败：剪贴板被其他程序占用，请稍后再试。")
		}

	case idTab1, idTab2, idTab3, idTab4:
		curTab = id - idTab1
		showResult()

	case idClear:
		setText(controls[idInput], "")
		importedFull = ""
		importedValid = false
		for i := range results {
			results[i] = ""
		}
		curTab = 0
		showResult()
		setStatus("已清空")

	case idSave:
		dir := browseFolder(owner)
		if dir == "" {
			return
		}
		files := []struct{ name, content string }{
			{"iptv-channels.cfg.txt", results[0]},
			{"nettv-list-two.txt", results[1]},
			{"nettv-list-four.txt", results[2]},
			{"report.txt", results[3]},
		}
		for _, f := range files {
			if err := os.WriteFile(filepath.Join(dir, f.name), []byte(f.content), 0644); err != nil {
				setStatus("保存失败：" + err.Error())
				return
			}
		}
		setStatus("已保存到：" + dir)
	}
}

// postStatus 由后台线程调用：把状态文字交给 UI 线程更新。
func postStatus(hwnd uintptr, s string) {
	bgMu.Lock()
	bgStatus = s
	bgMu.Unlock()
	procPostMessage.Call(hwnd, wmAppSetStatus, 0, 0)
}

// runConvertAsync 在后台线程执行 Python 转换，完成后 PostMessage 通知 UI 线程刷新。
// 注意：本函数内绝不直接操作任何窗口控件（跨线程操作 Win32 控件不安全）。
func runConvertAsync(hwnd uintptr, input, ip, port, group string) {
	// 首次运行时在后台解压内置 Python，窗口在此之前早已正常响应
	if err := ensurePython(); err != nil {
		bgMu.Lock()
		bgErr = "准备内置 Python 失败：" + err.Error()
		bgMu.Unlock()
		procPostMessage.Call(hwnd, wmAppConvertDone, 0, 0)
		return
	}

	// 通知 UI：真正开始调用 Python
	postStatus(hwnd, "正在调用内置 Python 转换，请稍候……")

	a, b, c, msgText, err := runPythonConvert(input, ip, port, group)

	bgMu.Lock()
	if err != nil {
		bgErr = err.Error()
	} else {
		bgErr = ""
		bgResult[0], bgResult[1], bgResult[2], bgResult[3] = a, b, c, msgText
	}
	bgMu.Unlock()

	// 通知 UI 线程读取结果并刷新界面
	procPostMessage.Call(hwnd, wmAppConvertDone, 0, 0)
}

// inputWndProc 输入框的子类过程：只拦大文本粘贴，其余全部交回原过程。
func inputWndProc(h uintptr, m uint32, w, l uintptr) uintptr {
	if m == wmPaste {
		txt := getClipboardText()
		if len(txt) > 16*1024 {
			if len(txt) > 2*1024*1024 {
				setStatus("剪贴板内容过大（超过 2MB），为防止程序卡住已拒绝粘贴。")
				return 0
			}
			importedFull = txt
			// 输入框只放预览（防卡），完整内容留在内存参与转换。
			// setText 触发的 EN_CHANGE 会清 importedValid，所以之后置回。
			setText(controls[idInput], previewOf(importedFull))
			importedValid = true
			setStatus(fmt.Sprintf("已粘贴大文本（%d 字节）：完整内容参与转换，输入框仅显示预览。", len(txt)))
			return 0 // 吞掉消息，不让 Edit 控件自己粘（那会卡主线程）
		}
	}
	r, _, _ := procCallWindowProc.Call(origInputProc, h, uintptr(m), w, l)
	return r
}

func openFileDialog(owner uintptr) string {
	filter, _ := syscall.UTF16PtrFromString("频道清单 (*.txt;*.m3u;*.m3u8)\x00*.txt;*.m3u;*.m3u8\x00所有文件 (*.*)\x00*.*\x00\x00")
	title, _ := syscall.UTF16PtrFromString("选择频道清单文件")
	buf := make([]uint16, 4096)
	ofn := openFileName{
		LStructSize: uint32(unsafe.Sizeof(openFileName{})),
		HwndOwner:   syscall.Handle(owner),
		LpstrFilter: filter,
		LpstrFile:   &buf[0],
		NMaxFile:    uint32(len(buf)),
		LpstrTitle:  title,
		Flags:       ofnExplorer | ofnFileMustExist | ofnHideReadOnly,
	}
	r, _, _ := procGetOpenFileName.Call(uintptr(unsafe.Pointer(&ofn)))
	if r == 0 {
		return ""
	}
	return syscall.UTF16ToString(buf)
}

func browseFolder(owner uintptr) string {
	display := make([]uint16, 260)
	title, _ := syscall.UTF16PtrFromString("选择保存结果的文件夹")
	bi := browseInfo{
		HwndOwner:       syscall.Handle(owner),
		LpszDisplayName: &display[0],
		LpszTitle:       title,
		UlFlags:         bifReturnFSDirs,
	}
	pidl, _, _ := procSHBrowseForFolder.Call(uintptr(unsafe.Pointer(&bi)))
	if pidl == 0 {
		return ""
	}
	defer procCoTaskMemFree.Call(pidl)
	path := make([]uint16, 260)
	r, _, _ := procSHGetPathFromIDList.Call(pidl, uintptr(unsafe.Pointer(&path[0])))
	if r == 0 {
		return ""
	}
	return syscall.UTF16ToString(path)
}

// ensurePython 确保内置 Python 已解压就绪（仅由后台转换线程调用）。
func ensurePython() error {
	if pyExe != "" {
		return nil
	}
	dir := filepath.Join(os.TempDir(), "iptv-builder-python")
	if _, err := os.Stat(filepath.Join(dir, ".ready")); err != nil {
		if err := extractPython(dir); err != nil {
			return err
		}
	}
	_ = os.WriteFile(filepath.Join(dir, "builder.py"), builderPy, 0644)
	pyDir = dir
	pyExe = filepath.Join(dir, "python.exe")
	workDir = filepath.Join(dir, "work")
	return os.MkdirAll(workDir, 0755)
}

// extractPython 把内嵌的 Windows Python 解压到指定目录。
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
		rc, err := f.Open()
		if err != nil {
			continue
		}
		out, err := os.Create(target)
		if err != nil {
			rc.Close()
			continue
		}
		_, _ = io.Copy(out, rc)
		out.Close()
		rc.Close()
	}
	if err := os.WriteFile(filepath.Join(dir, "builder.py"), builderPy, 0644); err != nil {
		return err
	}
	// 全部就绪后才写完成标记（防解压中途被打断残留半套文件）
	if err := os.WriteFile(filepath.Join(dir, ".ready"), []byte("ok"), 0644); err != nil {
		return err
	}
	return nil
}

// runPythonConvert 调用内置 python.exe 真正执行 builder.py，读回四份中文结果。
func runPythonConvert(input, ip, port, group string) (server, old, four, report string, err error) {
	inFile := filepath.Join(workDir, "input.txt")
	if err = os.WriteFile(inFile, []byte(input), 0644); err != nil {
		return "", "", "", "", fmt.Errorf("写输入失败：%w", err)
	}
	if ip == "" {
		ip = "192.168.1.2"
	}
	if port == "" {
		port = "6666"
	}
	if group == "" {
		group = "自定义"
	}
	outDir := filepath.Join(workDir, "output")
	_ = os.RemoveAll(outDir)
	_ = os.MkdirAll(outDir, 0755)

	// 超时保护：30 秒内必须完成，防止子进程异常挂起导致后台线程永不返回。
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, pyExe, "builder.py", inFile,
		"--output-dir", outDir,
		"--router-ip", ip,
		"--port", port,
		"--group", group)
	cmd.Dir = pyDir
	// CREATE_NO_WINDOW：后台执行 Python，不闪黑色控制台窗口
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: 0x08000000}
	combined, exErr := cmd.CombinedOutput()
	if ctx.Err() == context.DeadlineExceeded {
		return "", "", "", "", fmt.Errorf("Python 执行超时（超过 30 秒），已终止。请检查清单内容是否过大。")
	}
	if exErr != nil {
		return "", "", "", "", fmt.Errorf("Python 执行失败：%v\n%s", exErr, string(combined))
	}
	files := []string{"iptv-channels.cfg.txt", "nettv-list-two.txt", "nettv-list-four.txt", "report.txt"}
	results := make([]string, 4)
	for i, name := range files {
		b, e := os.ReadFile(filepath.Join(outDir, name))
		if e != nil {
			return "", "", "", "", fmt.Errorf("读取 %s 失败：%w", name, e)
		}
		results[i] = string(b)
	}
	return results[0], results[1], results[2], results[3], nil
}

func messageBox(text string) {
	t, _ := syscall.UTF16PtrFromString(text)
	c, _ := syscall.UTF16PtrFromString("提示")
	procMessageBox.Call(0, uintptr(unsafe.Pointer(t)), uintptr(unsafe.Pointer(c)), 0x40)
}
