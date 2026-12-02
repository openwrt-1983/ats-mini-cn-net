# -*- coding: utf-8 -*-
"""
全网搜索爬虫 · Windows 图形界面
双击运行：输入关键词 → 点「开始搜索」→ 结果自动导出到「报告输出」文件夹并弹出 HTML 报告。
所有出站请求走本机「飞机」代理（可在界面里改）。
本质复用 crawler.py 的核心逻辑，不重复造轮子。
"""
import os
import sys
import threading
import webbrowser

try:
    import tkinter as tk
    from tkinter import ttk, scrolledtext, messagebox
except ImportError:
    sys.exit("需要 tkinter（Python 标准库自带）")

import crawler


def resource_path(rel):
    """兼容 PyInstaller 打包后的资源路径。"""
    base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(base, rel)


class App:
    def __init__(self, root):
        self.root = root
        root.title("全网搜索 · 电台与博客")
        root.geometry("760x620")
        root.minsize(680, 540)

        # ---- 顶部 banner（有图，不是白板）----
        self.banner_img = None
        bp = resource_path("banner.jpg")
        if os.path.isfile(bp):
            try:
                from PIL import Image, ImageTk
                im = Image.open(bp)
                im.thumbnail((760, 200))
                self.banner_img = ImageTk.PhotoImage(im)
                lbl = tk.Label(root, image=self.banner_img, bd=0)
                lbl.pack(fill="x")
            except Exception:
                pass  # 没有 PIL 就跳过图片，不影响功能

        top = tk.Frame(root, padx=14, pady=10)
        top.pack(fill="x")
        tk.Label(top, text="全网搜索 · 电台与博客", font=("Microsoft YaHei", 15, "bold")).pack(anchor="w")

        # ---- 关键词 ----
        f1 = tk.LabelFrame(root, text=" 搜索关键词（每行一个） ", padx=10, pady=8)
        f1.pack(fill="x", padx=14, pady=4)
        self.kw = scrolledtext.ScrolledText(f1, height=4, font=("Consolas", 11))
        self.kw.pack(fill="x")
        self.kw.insert("1.0", "BBC\nJazz\nESP32 网络收音机")

        # ---- 选项 ----
        f2 = tk.LabelFrame(root, text=" 选项 ", padx=10, pady=8)
        f2.pack(fill="x", padx=14, pady=4)
        row1 = tk.Frame(f2); row1.pack(fill="x", pady=2)
        tk.Label(row1, text="模式:").pack(side="left")
        self.mode = ttk.Combobox(row1, values=["all", "web", "blog", "radio"], state="readonly", width=10)
        self.mode.set("all"); self.mode.pack(side="left", padx=6)
        tk.Label(row1, text="每引擎条数:").pack(side="left", padx=(14, 0))
        self.limit = tk.StringVar(value="10")
        tk.Entry(row1, textvariable=self.limit, width=6).pack(side="left", padx=4)
        tk.Label(row1, text="电台条数:").pack(side="left", padx=(14, 0))
        self.rlimit = tk.StringVar(value="10")
        tk.Entry(row1, textvariable=self.rlimit, width=6).pack(side="left", padx=4)
        row2 = tk.Frame(f2); row2.pack(fill="x", pady=2)
        tk.Label(row2, text="代理:").pack(side="left")
        self.proxy = tk.StringVar(value=crawler.PROXY)
        tk.Entry(row2, textvariable=self.proxy, width=30).pack(side="left", padx=4)
        tk.Label(row2, text="(留空=直连)").pack(side="left", fg="#888")
        self.fetch = tk.BooleanVar(value=True)
        tk.Checkbutton(row2, text="抓真实标题(慢但准)", variable=self.fetch).pack(side="left", padx=(16, 0))

        # ---- 按钮 ----
        f3 = tk.Frame(root, padx=14, pady=8)
        f3.pack(fill="x")
        self.btn = tk.Button(f3, text="开始搜索", command=self.start, bg="#2563eb", fg="white",
                             font=("Microsoft YaHei", 11, "bold"), width=14)
        self.btn.pack(side="left")
        self.btn_open = tk.Button(f3, text="打开报告", command=self.open_report, width=12, state="disabled")
        self.btn_open.pack(side="left", padx=8)
        self.status = tk.Label(f3, text="就绪", fg="#555")
        self.status.pack(side="left", padx=12)

        # ---- 日志 ----
        f4 = tk.LabelFrame(root, text=" 运行日志 ", padx=8, pady=6)
        f4.pack(fill="both", expand=True, padx=14, pady=4)
        self.log = scrolledtext.ScrolledText(f4, font=("Consolas", 10), state="disabled")
        self.log.pack(fill="both", expand=True)

        self.report_path = None
        self.running = False

    def _append(self, text):
        self.log.configure(state="normal")
        self.log.insert("end", text + "\n")
        self.log.see("end")
        self.log.configure(state="disabled")

    def start(self):
        if self.running:
            return
        kws = [x.strip() for x in self.kw.get("1.0", "end").splitlines() if x.strip()]
        if not kws:
            messagebox.showwarning("提示", "请先输入至少一个关键词")
            return
        proxy = self.proxy.get().strip() or None
        outdir = os.path.join(os.path.dirname(os.path.abspath(sys.argv[0])), "报告输出")
        args = crawler.build_args(
            keywords=kws, mode=self.mode.get(), limit=int(self.limit.get() or 10),
            radio_limit=int(self.rlimit.get() or 10), proxy=proxy,
            fetch_title=self.fetch.get(), outdir=outdir,
        )
        self.running = True
        self.btn.configure(state="disabled")
        self.btn_open.configure(state="disabled")
        self.status.configure(text="搜索中…", fg="#d97706")
        self.log.configure(state="normal"); self.log.delete("1.0", "end"); self.log.configure(state="disabled")
        t = threading.Thread(target=self._run, args=(args,), daemon=True)
        t.start()

    def _run(self, args):
        import io
        import contextlib
        buf = io.StringIO()
        try:
            with contextlib.redirect_stdout(buf):
                crawler.crawl(args)
            self._append(buf.getvalue())
            self.report_path = os.path.join(args.outdir, "report.html")
            self.root.after(0, lambda: self.status.configure(text="完成", fg="#0f9d58"))
            self.root.after(0, lambda: self.btn_open.configure(state="normal"))
            self.root.after(0, lambda: messagebox.showinfo("完成", "搜索完成！已生成报告，点「打开报告」查看。"))
        except Exception as e:
            self._append(buf.getvalue())
            self._append("[错误] %s: %s" % (type(e).__name__, e))
            self.root.after(0, lambda: self.status.configure(text="出错", fg="#e5484d"))
        finally:
            self.running = False
            self.root.after(0, lambda: self.btn.configure(state="normal"))

    def open_report(self):
        if self.report_path and os.path.isfile(self.report_path):
            webbrowser.open("file:///" + self.report_path.replace("\\", "/"))
        else:
            messagebox.showwarning("提示", "还没有报告，请先搜索")


def main():
    root = tk.Tk()
    App(root)
    root.mainloop()


if __name__ == "__main__":
    main()
