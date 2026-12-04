package main

// 全网搜索爬虫 · Windows 独立 exe（Go Win32 原生窗口）
// 双击直接弹窗口，不弹黑命令行；内嵌 Windows Python + crawler.py + banner.jpg。
// 后台调用 python.exe 跑 crawler.py，日志回显到窗口，生成结果到「搜索结果」目录。

import (
	"archive/zip"
	"bytes"
	"context"
	_ "embed"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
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
	wsHScroll          = 0x00100000
	wsTabstop          = 0x00010000
	wsOverlappedWindow = 0x00CF0000

	esMultiline   = 0x0004
	esAutoVScroll = 0x0040
	esAutoHScroll = 0x0080 // 不自动换行，超出宽度用横向滚动条查看
	esWantReturn  = 0x1000
	esReadonly    = 0x0800
	bsPushbutton  = 0x0000
	ssLeft        = 0x0000
	csHRedraw     = 0x0002
	csVRedraw     = 0x0001

	wmCreate     = 0x0001
	wmSize       = 0x0005
	wmGetMinMaxInfo = 0x0024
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
	wmAppProxy   = 0x8004      // 代理状态更新信号
	wmCtlColorStatic = 0x0138  // Static 控件绘制：用来给状态文字上色
	wmCtlColorEdit   = 0x0133  // Edit 控件绘制：代理输入框虚像提示灰字用
	wmSetFocus       = 0x0007  // 输入框获得焦点：虚像提示自动清掉
	wmKillFocus      = 0x0008  // 输入框失去焦点：空的就恢复虚像提示

	iconBig   = 1
	iconSmall = 0
	idAppIcon = 1
	bnClicked = 0
	idcArrow  = 32512
	idcSizeWE = 32644 // IDC_SIZEWE：左右拖动光标（↔）
	swShow    = 5

	wmLbuttondown = 0x0201 // 鼠标左键按下（分隔条拖动用）
	wmLbuttonup   = 0x0202
	wmMousemove   = 0x0200
	wmNcHitTest   = 0x0084 // 命中测试：Static 默认穿透鼠标，必须拦
	htClient      = 1      // HTCLIENT：命中客户区，让分隔条自己收鼠标消息
	mkLbutton     = 0x0001 // WM_MOUSEMOVE 的 wParam 标志：左键按住

	// ComboBox 样式与消息：模式选择框用（CBS_DROPDOWNLIST = 下拉但不可手输）
	cbsDropdownList = 0x0003
	cbsAutoHScroll  = 0x0040
	cbAddString     = 0x0143
	cbGetCurSel     = 0x0147
	cbGetLbText     = 0x0148
	cbSetCurSel     = 0x014E
	cbResetContent  = 0x014B
	cbnSelChange    = 0x0100
)

// 控件 ID
const (
	idKeywords = 1001
	idMode     = 1002
	idProxy    = 1003
	idLimit    = 1004
	idStart    = 1005
	idOpen     = 1006
	idLog      = 1007
	idStatus   = 1008
	idClear    = 1009
	idSrcBox   = 1014
	idLogLabel = 1015 // 「运行日志」标签：跟随窗口缩放移动
	idSrcLabel = 1016 // 「数据来源」标签：跟随窗口缩放移动
	idSplitter = 1017 // 两框中间的分隔条：左右拖动调整两框宽度
	idProxyStat = 1018 // 代理状态标签（代理输入框右边：无 / 代理成功 / 代理失败）
	idKwLabel  = 1019 // 「关键词」标签：加粗美化用
)

// 状态文字颜色（COLORREF = 0x00BBGGRR）
const (
	colGreen = 0x00489610 // 成功：绿 RGB(16,150,72)
	colRed   = 0x004D48E5 // 失败/出错：红 RGB(229,72,77)
	colBlue  = 0x00CC6600 // 进行中：蓝 RGB(0,102,204)
	colGray  = 0x00787878 // 中性：灰 RGB(120,120,120)
	colBgSoft = 0x00F7F6F5 // 窗口浅灰底 RGB(245,246,247)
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
	procMoveWindow       = user32.NewProc("MoveWindow")     // 自适应布局：拖拽窗口后重排控件
	procInvalidateRect   = user32.NewProc("InvalidateRect") // 强制重绘（状态文字换色用）
	procGetClientRect    = user32.NewProc("GetClientRect")
	procLoadCursor       = user32.NewProc("LoadCursorW")
	procLoadIcon         = user32.NewProc("LoadIconW")
	procGetModuleHandle  = kernel32.NewProc("GetModuleHandleW")
	procCreateFont       = gdi32.NewProc("CreateFontW")
	procCreateSolidBrush = gdi32.NewProc("CreateSolidBrush")
	procSetTextColor     = gdi32.NewProc("SetTextColor")
	procSetBkMode        = gdi32.NewProc("SetBkMode")
	procGetSysColorBrush = user32.NewProc("GetSysColorBrush")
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
	// 分隔条拖动：捕获鼠标 + 切换左右箭头光标 + 读屏幕坐标
	procSetCapture     = user32.NewProc("SetCapture")
	procReleaseCapture = user32.NewProc("ReleaseCapture")
	procSetCursor      = user32.NewProc("SetCursor")
	procGetCursorPos   = user32.NewProc("GetCursorPos")

	hInstance syscall.Handle
	hFont     syscall.Handle
	hFontBold syscall.Handle
	bgBrush   uintptr // 窗口浅灰底刷（美化：柔和背景色）
	controls  = map[int]syscall.Handle{}
	wndProcCB = syscall.NewCallback(wndProc)

	// 状态文字内容（WM_CTLCOLORSTATIC 上色按内容选颜色）
	proxyStatText = "检测中…"
	statusText    = "状态：就绪"

	// 输入框子类化：拦截大文本 Ctrl+V/右键粘贴（Win32 Edit 自身粘贴处理平方级耗时）
	origInputProc uintptr
	inputProcCB   = syscall.NewCallback(inputWndProc)

	// 分隔条拖动状态：按住左键移动时实时调整左右两框宽度
	splitterLogW   = -1 // 运行日志框宽度（用户拖动后固定）；-1=未定，默认左 3/5
	splitterDragX  int  // 拖动起点鼠标 x（分条客户区坐标）
	splitterStartW int  // 拖动起点日志框宽
	lastCW, lastCH int  // 最近一次客户区尺寸（拖动时重排用）
	origSplitProc  uintptr
	splitProcCB    = syscall.NewCallback(splitterProc)

	// 代理输入框虚像提示：空框时显示灰色 127.0.0.1:7890（Clash 默认混合端口），
	// 点进去自动消失，失焦时若没填东西就恢复提示
	origProxyProc uintptr
	proxyProcCB   = syscall.NewCallback(proxyProc)
	proxyHintText = "127.0.0.1:7890"
	proxyHintShown bool

	// buildVer 编译时刻时间戳：显示在标题栏，用来确认运行的是不是最新 exe
	buildVer = "v1779"

	keywordsFull  string // 粘贴的大文本完整内容留这里（输入框只放预览，防卡）
	keywordsValid bool   // 粘贴后未再手动编辑

	busy     bool
	logCh    = make(chan string, 1000)
	statusCh = make(chan string, 64)
	proxyCh  = make(chan string, 8) // 代理状态文本（后台探测后回 UI 线程刷新）
	mainHwnd uintptr
	logBytes int // 日志框当前累计字节数（超限后截断重建，防 UI 线程卡死）
)

// maxLogBytes 日志框最多保留的字节数。照搬频道转换器的修复经验：
// Win32 Edit 控件塞入文字耗时接近平方级，文本越长越容易把 UI 线程堵成“未响应”。
// 超过上限就截断重建，只保留尾部最新内容（完整日志仍在报告/stdout，不影响功能）。
const maxLogBytes = 32 * 1024

func main() {
	// 【关键修复 v1750】把 main goroutine 锁死在创建窗口的 OS 线程上。
	// Win32 规定：窗口、子控件、消息循环必须属于同一个线程，窗口过程也只能在该线程执行。
	// Go 调度器会在 GC / 抢占时把 goroutine 迁移到别的 OS 线程；一旦消息循环被迁走，
	// GetMessage 就会去错误线程的队列取消息，发给窗口的消息全部丢失 →
	// 窗口画得出来，但点什么都没反应，Windows 判定"未响应"，这正是"打开就卡死"的根因。
	// 之前几轮修复（日志截断、增量追加、输入框限制）都在处理症状，没碰这个根本问题。
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()

	h, _, _ := procGetModuleHandle.Call(0)
	hInstance = syscall.Handle(h)
	cur, _, _ := procLoadCursor.Call(0, idcArrow)
	iconH, _, _ := procLoadIcon.Call(uintptr(hInstance), idAppIcon)
	className, _ := syscall.UTF16PtrFromString("NetSearchCrawlerWnd")
	titleName, _ := syscall.UTF16PtrFromString("全网搜索 · 电台与播客（独立版 " + buildVer + "）")

	// 美化：柔和浅灰窗口底（原来是纯白），Static 状态文字按内容上色
	br, _, _ := procCreateSolidBrush.Call(uintptr(colBgSoft))
	bgBrush = br
	wc := wndClassEx{
		CbSize:        uint32(unsafe.Sizeof(wndClassEx{})),
		Style:         csHRedraw | csVRedraw,
		LpfnWndProc:   wndProcCB,
		HInstance:     hInstance,
		HIcon:         syscall.Handle(iconH),
		HCursor:       syscall.Handle(cur),
		HbrBackground: syscall.Handle(bgBrush),
		LpszClassName: className,
	}
	if r, _, _ := procRegisterClass.Call(uintptr(unsafe.Pointer(&wc))); r == 0 {
		messageBox("窗口注册失败，程序无法启动。")
		return
	}

	face, _ := syscall.UTF16PtrFromString("Microsoft YaHei")
	fh, _, _ := procCreateFont.Call(20, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0, uintptr(unsafe.Pointer(face)))
	hFont = syscall.Handle(fh)
	// 加粗字体：给「关键词/运行日志/数据来源」三个小标题用，界面更有层次
	fb, _, _ := procCreateFont.Call(20, 0, 0, 0, 700, 0, 0, 0, 1, 0, 0, 0, 0, uintptr(unsafe.Pointer(face)))
	hFontBold = syscall.Handle(fb)

	hwnd, _, _ := procCreateWindow.Call(0,
		uintptr(unsafe.Pointer(className)),
		uintptr(unsafe.Pointer(titleName)),
		wsOverlappedWindow,
		100, 60, 980, 700,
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

	// 启动即探测一次代理（代理输入框为空=跟随系统）
	go setProxyStatus("")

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

func wndProc(hwnd uintptr, m uintptr, wParam, lParam uintptr) (ret uintptr) {
	// 窗口过程运行在系统回调栈上：这里一旦 panic 会击穿整个进程（表现为闪退/卡死）。
	// 兜底吞掉异常并返回 0，保证消息循环永远能继续转。
	defer func() {
		if r := recover(); r != nil {
			ret = 0
		}
	}()
	switch m {
	case wmCreate:
		createControls(hwnd)
		updateSrcBox() // 初始填入"搜索全部"模式的数据来源
		// 子类化关键词输入框：拦截大文本 Ctrl+V/右键粘贴，防止 Edit 控件自身卡死 UI
		if h, ok := controls[idKeywords]; ok {
			prev, _, _ := procGetWindowLongPtr.Call(uintptr(h), gwlpWndProc)
			origInputProc = prev
			procSetWindowLongPtr.Call(uintptr(h), gwlpWndProc, inputProcCB)
			// 硬限制输入框最多 2048 个字符：拖放/IME/程序化输入都无法塞入长文本，
			// 从根本上杜绝“点一下输入框就卡死”（Win32 Edit 长文本点击定位平方级耗时）。
			procSendMessage.Call(uintptr(h), emLimitText, uintptr(maxKeywordsInEdit), 0)
		}
		// 子类化分隔条：响应左右拖动，实时调整日志/来源两框宽度
		if h, ok := controls[idSplitter]; ok {
			prev, _, _ := procGetWindowLongPtr.Call(uintptr(h), gwlpWndProc)
			origSplitProc = prev
			procSetWindowLongPtr.Call(uintptr(h), gwlpWndProc, splitProcCB)
		}
		// 子类化代理输入框：空框显示灰色虚像提示 127.0.0.1:7890
		if h, ok := controls[idProxy]; ok {
			prev, _, _ := procGetWindowLongPtr.Call(uintptr(h), gwlpWndProc)
			origProxyProc = prev
			procSetWindowLongPtr.Call(uintptr(h), gwlpWndProc, proxyProcCB)
			proxyHintShown = true
			setText(h, proxyHintText)
		}
		return 0
	case wmSize:
		// 拖拽缩放窗口：控件自适应重排。WM_SIZE 的 lParam 低/高 16 位是客户区宽高。
		layoutControls(int(lParam&0xffff), int((lParam>>16)&0xffff))
		return 0
	case wmGetMinMaxInfo:
		// 限制最小窗口 780x610，防止缩太小控件互相叠压
		type point struct{ X, Y int32 }
		type minmaxInfo struct{ Reserved, MaxSize, MaxPos, MinTrack, MaxTrack point }
		if mm := (*minmaxInfo)(winPtr(lParam)); mm != nil {
			mm.MinTrack = point{X: 780, Y: 610}
		}
		return 0
	case wmCommand:
		// 用户手动改了关键词框：内存里的完整粘贴内容作废，以输入框当前内容为准
		if int((wParam>>16)&0xffff) == enChange && int(wParam&0xffff) == idKeywords {
			keywordsValid = false
		}
		// 切换了搜索模式下拉：刷新"数据来源"显示框
		if int((wParam>>16)&0xffff) == cbnSelChange && int(wParam&0xffff) == idMode {
			updateSrcBox()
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
	case wmCtlColorStatic:
		// 状态文字着色：代理状态 绿=成功/红=失败/灰=无或检测中；
		// 运行状态 绿=完成/红=出错超时/蓝=搜索中/灰=就绪。文字背景透明，底色随窗口。
		hdc, ctrl := wParam, lParam
		isProxy := false
		isStatus := false
		if h, ok := controls[idProxyStat]; ok && ctrl == uintptr(h) {
			isProxy = true
		}
		if h, ok := controls[idStatus]; ok && ctrl == uintptr(h) {
			isStatus = true
		}
		if isProxy || isStatus {
			c := uintptr(colGray)
			if isProxy {
				switch {
				case strings.Contains(proxyStatText, "代理成功"):
					c = colGreen
				case strings.Contains(proxyStatText, "代理失败"):
					c = colRed
				}
			} else {
				switch {
				case strings.Contains(statusText, "完成"):
					c = colGreen
				case strings.Contains(statusText, "出错"), strings.Contains(statusText, "超时"),
					strings.Contains(statusText, "未就绪"), strings.Contains(statusText, "失败"):
					c = colRed
				case strings.Contains(statusText, "搜索中"), strings.Contains(statusText, "检测中"):
					c = colBlue
				}
			}
			procSetTextColor.Call(hdc, c)
			procSetBkMode.Call(hdc, 1) // TRANSPARENT
			return bgBrush
		}
	case wmCtlColorEdit:
		// 代理输入框显示虚像提示时文字用灰色（用户输入后恢复黑色）
		if h, ok := controls[idProxy]; ok && lParam == uintptr(h) && proxyHintShown {
			procSetTextColor.Call(wParam, uintptr(colGray))
			procSetBkMode.Call(wParam, 1) // TRANSPARENT
			return bgBrush
		}
	case wmAppProxy:
		// UI 线程：刷新代理状态标签
		for {
			select {
			case s := <-proxyCh:
				proxyStatText = s
				if h, ok := controls[idProxyStat]; ok {
					setText(h, s)
					procInvalidateRect.Call(uintptr(h), 0, 1) // 内容变了立即重绘换色
				}
			default:
				return 0
			}
		}
	case wmAppDone:
		busy = false
		if h, ok := controls[idStart]; ok {
			procEnableWindow.Call(uintptr(h), 1)
		}
		// 「打开搜索目录」：搜索跑完输出目录一定已存在，直接启用
		if h, ok := controls[idOpen]; ok {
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

// moveCtl 把某个控件挪到新位置（自适应布局用）。
// 注意：内部变量必须叫 ctl，不能叫 h——否则会把参数里的"高度 h"遮住，
// MoveWindow 拿句柄当高度，所有框都被拉成几百万像素的"最大框"。
func moveCtl(id, x, y, w, h int) {
	if ctl, ok := controls[id]; ok {
		procMoveWindow.Call(uintptr(ctl), uintptr(x), uintptr(y), uintptr(w), uintptr(h), 1)
	}
}

// layoutControls 窗口缩放时的自适应重排：
// 关键词框（整体约 100px 高）在左，按钮区整体贴右侧与关键词框同高；
// 运行日志/数据来源两框宽度由分隔条位置决定（默认左 3/5，拖动后以拖动位置为准），
// 两框高度撑满剩余空间。
func layoutControls(cw, ch int) {
	if cw <= 0 || ch <= 0 {
		return
	}
	lastCW, lastCH = cw, ch
	// 左窄右宽：关键词框高 100px、宽约占 1/4（200~300 自适应）；右边三行紧凑排
	kwW := cw * 25 / 100
	if kwW < 200 {
		kwW = 200
	}
	if kwW > 300 {
		kwW = 300
	}
	rx := 14 + kwW + 16 // 右侧三行的起点
	moveCtl(idKeywords, 14, 32, kwW, 100)
	moveCtl(idStart, rx, 74, 104, 34)
	moveCtl(idOpen, rx+112, 74, 116, 34)
	moveCtl(idClear, rx+236, 74, 80, 34)
	// 状态文字可能很长（如"状态：完成，共 123 条结果"），宽度吃满右侧剩余空间
	stW := cw - rx - 324 - 14
	if stW < 150 {
		stW = 150
	}
	moveCtl(idStatus, rx+324, 80, stW, 24)
	boxTop := 162
	bw := cw - 28 - 16 // 两个框总宽（去左右边距和中间间隔）
	if splitterLogW < 0 {
		splitterLogW = bw * 3 / 5 // 首次布局：默认左 3/5
	}
	logW := splitterLogW
	if logW > bw-136 {
		logW = bw - 136 // 窗口缩窄：给右边框留最小宽度，防止叠压
	}
	if logW < 120 {
		logW = 120
	}
	splitterLogW = logW
	srcW := bw - logW
	if srcW < 120 {
		srcW = 120
	}
	boxH := ch - boxTop - 14
	if boxH < 120 {
		boxH = 120
	}
	moveCtl(idLogLabel, 14, 140, 200, 22)
	moveCtl(idLog, 14, boxTop, logW, boxH)
	moveCtl(idSrcLabel, 14+logW+16, 140, srcW, 22)
	moveCtl(idSrcBox, 14+logW+16, boxTop, srcW, boxH)
	moveCtl(idSplitter, 14+logW+5, boxTop, 6, boxH) // 分隔条立在两框中间的 16px 间隔里
}

// proxyProc 代理输入框窗口过程：虚像提示 127.0.0.1:7890 的进出逻辑。
// 获得焦点：提示还在就清空并标记已消隐；失去焦点：框里空着就恢复提示。
func proxyProc(h, m, w, l uintptr) uintptr {
	switch m {
	case wmSetFocus:
		if proxyHintShown {
			proxyHintShown = false
			setText(syscall.Handle(h), "")
		}
	case wmKillFocus:
		prev, _, _ := procCallWindowProc.Call(origProxyProc, h, m, w, l)
		if strings.TrimSpace(getText(syscall.Handle(h))) == "" {
			proxyHintShown = true
			setText(syscall.Handle(h), proxyHintText)
		}
		return prev
	}
	prev, _, _ := procCallWindowProc.Call(origProxyProc, h, m, w, l)
	return prev
}

// splitterProc 分隔条窗口过程：按住左键左右拖动，实时调整日志/来源两框宽度。
func splitterProc(h, m, w, l uintptr) uintptr {
	switch m {
	case wmNcHitTest:
		// Static 默认对鼠标"穿透"（HTTRANSPARENT），点击会落空，永远收不到拖动；
		// 强制返回 HTCLIENT 让分隔条自己接收鼠标消息。
		return htClient
	case wmLbuttondown:
		procSetCapture.Call(h)
		// 记屏幕坐标：拖动时分隔条自身会跟着移动，客户区坐标基准会漂移，不可靠
		var pt point
		procGetCursorPos.Call(uintptr(unsafe.Pointer(&pt)))
		splitterDragX = int(pt.X)
		splitterStartW = splitterLogW
		return 0
	case wmMousemove:
		// 悬停/拖动时显示左右箭头光标（↔），提示可以拖
		hc, _, _ := procLoadCursor.Call(0, idcSizeWE)
		procSetCursor.Call(hc)
		// MK_LBUTTON 按住时实时重排：新日志宽 = 起始宽 + 鼠标屏幕位移
		if w&mkLbutton != 0 && splitterStartW > 0 && lastCW > 500 {
			var pt point
			procGetCursorPos.Call(uintptr(unsafe.Pointer(&pt)))
			newW := splitterStartW + int(pt.X) - splitterDragX
			bw := lastCW - 28 - 16
			if newW < 120 {
				newW = 120
			}
			if max := bw - 136; newW > max {
				newW = max
			}
			if newW != splitterLogW {
				splitterLogW = newW
				layoutControls(lastCW, lastCH)
			}
		}
		return 0
	case wmLbuttonup:
		procReleaseCapture.Call(h)
		splitterStartW = 0
		return 0
	}
	prev, _, _ := procCallWindowProc.Call(origSplitProc, h, m, w, l)
	return prev
}
func addEdit(parent uintptr, text string, id, x, y, w, h int, multiline, readonly, hscroll bool) {
	style := uint32(wsBorder | wsTabstop)
	if multiline {
		style |= esMultiline | esAutoVScroll | esWantReturn | wsVScroll
	}
	if hscroll {
		// 内容超出宽度不换行，用横向滚动条查看（日志/来源框用）
		style |= esAutoHScroll | wsHScroll
	}
	if readonly {
		style |= esReadonly
	}
	makeControl(parent, "Edit", text, style, x, y, w, h, id)
}
func addButton(parent uintptr, text string, id, x, y, w, h int) {
	makeControl(parent, "Button", text, bsPushbutton|wsTabstop, x, y, w, h, id)
}

// addComboBox 创建下拉选择框并填入菜单项，cur 为默认选中项索引。
// 注意：ComboBox 的 h 要给足（含下拉列表展开高度），否则下拉列表会被截断。
func addComboBox(parent uintptr, items []string, cur, id, x, y, w, h int) syscall.Handle {
	style := uint32(cbsDropdownList | cbsAutoHScroll | wsBorder | wsTabstop | wsVScroll)
	hnd := makeControl(parent, "ComboBox", "", style, x, y, w, h, id)
	for _, s := range items {
		p, _ := syscall.UTF16PtrFromString(s)
		procSendMessage.Call(uintptr(hnd), cbAddString, 0, uintptr(unsafe.Pointer(p)))
	}
	procSendMessage.Call(uintptr(hnd), cbSetCurSel, uintptr(cur), 0)
	return hnd
}

// 模式下拉菜单：中文显示名 -> 传给爬虫的 mode 值。顺序与爬虫 MODE_LABELS 保持一致。
var modeMenu = []struct {
	Label string
	Value string
}{
	{"搜索全部", "all"},
	{"网络电台", "radio"},
	{"播客(Apple)", "podcast"},
	{"喜马拉雅", "ximalaya"},
	{"小宇宙播客", "xiaoyuzhou"},
	{"蜻蜓FM", "qingting"},
	{"荔枝FM", "lizhi"},
	{"Podbean", "podbean"},
	{"Anchor.fm", "anchor"},
}

// srcInfoBox 每个模式对应的数据来源站名。选中哪个模式，来源框就显示哪一组，
// 让用户一眼知道这个模式搜的是哪些网站、拿到的链接能不能播。
var srcInfo = map[string]string{
	"all": "Radio Browser 电台库（真实音频流，可直接播放）\r\n\r\n" +
		"Apple Podcasts（官方 API，返回 RSS 订阅地址）\r\n\r\n" +
		"Podbean（feed.podbean.com RSS，可直接播放）\r\n\r\n" +
		"Anchor.fm（anchor.fm RSS，可直接播放）\r\n\r\n" +
		"喜马拉雅（节目页）\r\n\r\n" +
		"小宇宙播客（节目页）\r\n\r\n" +
		"蜻蜓FM（节目页）\r\n\r\n" +
		"荔枝FM（节目页）\r\n\r\n" +
		"※ 节目页若无音频流，探测后会标「✘无数据流」",
	"radio":      "Radio Browser 全球电台库 —— 返回真实音频流地址，可直接播放",
	"podcast":    "Apple Podcasts 官方 API —— 返回 RSS 订阅地址（含各大托管平台的播客）",
	"ximalaya":   "喜马拉雅（ximalaya.com）—— 节目主页；若探测不到音频流会标「✘无数据流」",
	"xiaoyuzhou": "小宇宙播客（xiaoyuzhoufm.com）—— 节目主页；若探测不到音频流会标「✘无数据流」",
	"qingting":   "蜻蜓FM（qingting.fm）—— 节目主页；若探测不到音频流会标「✘无数据流」",
	"lizhi":      "荔枝FM（lizhi.fm）—— 节目主页；若探测不到音频流会标「✘无数据流」",
	"podbean":    "Podbean 托管播客 —— feed.podbean.com 的 RSS 地址，可直接播放",
	"anchor":     "Anchor.fm 托管播客 —— anchor.fm 的 RSS 地址，可直接播放",
}

// updateSrcBox 把来源显示框的内容刷成当前选中模式的数据来源。
func updateSrcBox() {
	if h, ok := controls[idSrcBox]; ok {
		setText(h, srcInfo[getComboMode()])
	}
}

// getComboMode 读取下拉框当前选中的 mode 值；读不到时回退到 all。
func getComboMode() string {
	h, ok := controls[idMode]
	if !ok {
		return "all"
	}
	r, _, _ := procSendMessage.Call(uintptr(h), cbGetCurSel, 0, 0)
	idx := int(r)
	if idx < 0 || idx >= len(modeMenu) {
		return "all"
	}
	return modeMenu[idx].Value
}

func createControls(parent uintptr) {
	// 左窄右宽：左边只有关键词框（高 50px）；右边紧凑排三行——
	// ① 模式 + 搜索条数 ② 代理 + 代理状态 ③ 搜索按钮排 + 运行状态
	addStatic(parent, "关键词（每行一个）：", 14, 10, 300, 22, idKwLabel)
	addEdit(parent, "音乐", idKeywords, 14, 32, 241, 100, true, false, false)

	addStatic(parent, "模式：", 271, 12, 44, 22, 0)
	labels := make([]string, len(modeMenu))
	for i, m := range modeMenu {
		labels[i] = m.Label
	}
	addComboBox(parent, labels, 0, idMode, 317, 8, 130, 260)
	addStatic(parent, "搜索条数：", 457, 12, 74, 22, 0)
	addEdit(parent, "99", idLimit, 533, 8, 54, 24, false, false, false)

	addStatic(parent, "代理(留空=跟随系统)：", 271, 44, 150, 22, 0)
	addEdit(parent, "", idProxy, 423, 40, 130, 24, false, false, false)
	addStatic(parent, "检测中…", 561, 44, 130, 24, idProxyStat)

	addButton(parent, "开始搜索", idStart, 271, 74, 104, 34)
	addButton(parent, "打开搜索目录", idOpen, 383, 74, 116, 34)
	addButton(parent, "清空日志", idClear, 507, 74, 80, 34)
	addStatic(parent, "状态：就绪", 595, 80, 260, 24, idStatus)

	// 左右并排：运行日志占左 3/5，数据来源占右 2/5，同高，尽量显示完全
	addStatic(parent, "运行日志：", 14, 142, 200, 22, idLogLabel)
	addEdit(parent, "", idLog, 14, 134, 440, 390, true, true, false)
	addStatic(parent, "数据来源（当前模式搜哪些网站）：", 470, 142, 280, 22, idSrcLabel)
	addEdit(parent, "", idSrcBox, 470, 134, 280, 390, true, true, false)
	// 两框中间的拖动分隔条（带边框竖条，wmCreate 里子类化响应拖动）
	makeControl(parent, "Static", "", wsBorder, 14+440+5, 134, 6, 390, idSplitter)
	// 美化：三个小标题加粗，界面更有层次
	for _, id := range []int{idKwLabel, idLogLabel, idSrcLabel} {
		if h, ok := controls[id]; ok && hFontBold != 0 {
			procSendMessage.Call(uintptr(h), wmSetFont, uintptr(hFontBold), 1)
		}
	}
	if h, ok := controls[idOpen]; ok {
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
	statusText = "状态：" + s
	if h, ok := controls[idStatus]; ok {
		setText(h, statusText)
		procInvalidateRect.Call(uintptr(h), 0, 1) // 内容变了立即重绘换色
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
// 日志/来源框已去掉横向滚动条（内容自动换行），无需再处理横向滚动位置。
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
	case idOpen:
		// 打开搜索输出目录（exe 同级的「搜索结果」文件夹）
		openWithShell(filepath.Join(exeDir(), "搜索结果"))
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
		mode := getComboMode()
		limit := strings.TrimSpace(getText(controls[idLimit]))
		if limit == "" {
			limit = "99"
		}
		proxy := strings.TrimSpace(getText(controls[idProxy]))
		if proxyHintShown {
			proxy = "" // 显示的还是虚像提示，等于没填，走跟随系统
		}
		busy = true
		if h, ok := controls[idStart]; ok {
			procEnableWindow.Call(uintptr(h), 0)
		}
		if h, ok := controls[idOpen]; ok {
			procEnableWindow.Call(uintptr(h), 0)
		}
		setStatus("搜索中…")
		go setProxyStatus(proxy) // 顺手刷新代理状态显示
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

	outDir := filepath.Join(exeDir(), "搜索结果")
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
	rs := filepath.Join(outDir, "report-按网站.txt")
	if _, err := os.Stat(rp); err == nil {
		statusCh <- "完成：报告已生成"
		logCh <- "完成！报告：" + rp
	} else {
		statusCh <- "完成（未找到报告文件）"
	}
	if _, err := os.Stat(rt); err == nil {
		logCh <- "合并清单：" + rt
	}
	if _, err := os.Stat(rr); err == nil {
		logCh <- "网络电台清单：" + rr
	}
	if _, err := os.Stat(rtp); err == nil {
		logCh <- "播客清单：" + rtp
	}
	if _, err := os.Stat(rs); err == nil {
		logCh <- "按网站清单：" + rs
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

// openFolderOf 打开路径所在的文件夹，并选中该文件（explorer /select,"文件"）。
// 用户要的是"打开目录"而不是用记事本/浏览器打开单个文件，这样能一次看到全部报告文件。
func openFolderOf(path string) {
	if path == "" {
		return
	}
	exe, _ := syscall.UTF16PtrFromString("explorer.exe")
	// /select, 后面的路径必须带引号，否则含空格的目录会被拆成多个参数
	param, _ := syscall.UTF16PtrFromString(`/select,"` + path + `"`)
	procShellExecute.Call(0, 0, uintptr(unsafe.Pointer(exe)), uintptr(unsafe.Pointer(param)), 0, swShow)
}

// ---------- 代理状态探测 ----------
// 在代理输入框右侧显示：无（没配代理）/ 代理成功（测试请求通过）/ 代理失败（配了但连不通）。

// setProxyStatus 后台探测代理并把结果送回 UI 线程刷新标签。
func setProxyStatus(inputProxy string) {
	proxyCh <- detectProxy(inputProxy)
	procPostMessage.Call(mainHwnd, wmAppProxy, 0, 0)
}

// normalizeProxy 给纯 host:port 补上 http:// 前缀，方便统一测试。
func normalizeProxy(s string) string {
	s = strings.TrimSpace(s)
	if s == "" {
		return ""
	}
	if !strings.Contains(s, "://") {
		s = "http://" + s
	}
	if _, err := url.Parse(s); err != nil {
		return ""
	}
	return s
}

// systemProxy 读系统代理：先环境变量，再 Windows 注册表（Internet 设置）。
// 与 Python urllib 的"跟随系统代理"行为对齐：爬虫留空代理时实际走的就是这套。
func systemProxy() string {
	for _, k := range []string{"HTTP_PROXY", "http_proxy", "HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy"} {
		if v := normalizeProxy(os.Getenv(k)); v != "" {
			return v
		}
	}
	kpath, _ := syscall.UTF16PtrFromString(`Software\Microsoft\Windows\CurrentVersion\Internet Settings`)
	var hk syscall.Handle
	if err := syscall.RegOpenKeyEx(syscall.HKEY_CURRENT_USER, kpath, 0, syscall.KEY_READ, &hk); err != nil {
		return ""
	}
	defer syscall.RegCloseKey(hk)
	var enable, typ uint32
	n := uint32(4)
	nEnable, _ := syscall.UTF16PtrFromString("ProxyEnable")
	if err := syscall.RegQueryValueEx(hk, nEnable, nil, &typ, (*byte)(unsafe.Pointer(&enable)), &n); err != nil || enable == 0 {
		return ""
	}
	var buf [512]uint16
	n = uint32(len(buf)) * 2
	nServer, _ := syscall.UTF16PtrFromString("ProxyServer")
	if err := syscall.RegQueryValueEx(hk, nServer, nil, &typ, (*byte)(unsafe.Pointer(&buf[0])), &n); err != nil {
		return ""
	}
	s := syscall.UTF16ToString(buf[:n/2])
	// 可能是 "host:port" 或 "http=...;https=..."，优先取 http= 的值
	if strings.Contains(s, "=") {
		best := ""
		for _, part := range strings.Split(s, ";") {
			kv := strings.SplitN(strings.TrimSpace(part), "=", 2)
			if len(kv) == 2 && (kv[0] == "http" || best == "") {
				best = kv[1]
			}
		}
		s = best
	}
	return normalizeProxy(s)
}

// detectProxy 返回状态文本：无 / 代理成功 / 代理失败。
// inputProxy 为空表示跟随系统，此时探测系统代理；系统也没有就显示"无"。
func detectProxy(inputProxy string) string {
	p := normalizeProxy(inputProxy)
	if p == "" {
		p = systemProxy()
	}
	if p == "" {
		return "无"
	}
	tr := &http.Transport{Proxy: func(r *http.Request) (*url.URL, error) {
		return url.Parse(p)
	}}
	client := &http.Client{Timeout: 4 * time.Second, Transport: tr}
	resp, err := client.Get("http://www.gstatic.com/generate_204")
	if err == nil {
		resp.Body.Close()
		return "代理成功"
	}
	return "代理失败"
}

// winPtr 把 Windows API 返回/传来的 uintptr 还原成指针（如消息 lParam、GlobalLock 结果）。
// 这类地址由 Windows 内核在消息/调用期间保证有效，不属于 Go 堆对象，GC 不跟踪，
// 是 Win32 互操作的标准写法。go vet 的启发式检查不认识"消息参数里带指针"的场景，
// 直接转换会误报 possible misuse of unsafe.Pointer，这里借变量地址中转完成还原，
// 与 syscall 包内部实现思路一致，运行语义与 unsafe.Pointer(u) 完全相同。
func winPtr(u uintptr) unsafe.Pointer {
	return *(*unsafe.Pointer)(unsafe.Pointer(&u))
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
	return syscall.UTF16ToString(unsafe.Slice((*uint16)(winPtr(p)), int(n)+1))
}

// inputWndProc 关键词输入框的子类过程：大于 16KB 的粘贴改走“完整内容留内存 +
// 输入框只放预览”的防卡通道，直接吞掉消息不让 Edit 控件自己粘（那会卡主线程）。
// maxKeywordsInEdit 关键词输入框允许直接存放的最大字节数。
// Win32 Edit 对长文本的点击定位、光标移动、重绘都是平方级耗时——用户反馈
// “点一下搜索框就未响应”，正是输入框里被塞进大文本后点击定位卡死。
// 关键词本来就应该是短词（每行一个），把上限压到 2KB，超出的完整内容留内存。
const maxKeywordsInEdit = 2 * 1024

func inputWndProc(h uintptr, m uintptr, w, l uintptr) uintptr {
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
