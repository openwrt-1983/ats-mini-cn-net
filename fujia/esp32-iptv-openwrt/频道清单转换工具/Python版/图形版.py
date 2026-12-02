#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""频道清单转换工具 - 图形版。

双击打包后的 exe 即可使用：粘贴/导入清单 → 填 IP/端口/分组 → 点转换 → 保存 4 份文件。
纯本地运行，不联网。转换逻辑直接复用同目录的 builder.py，规则完全一致：
汉字转拼音首字母小写（山东卫视→sdws），key 只准 [A-Za-z0-9_+-]，重复加 _2。
"""

import tkinter as tk
from tkinter import ttk, filedialog, messagebox
from pathlib import Path

import builder

NAMES = [
    "iptv-channels.cfg.txt",
    "nettv-list-two.txt",
    "nettv-list-four.txt",
    "report.txt",
]

# 界面上显示的中文标题（下载时仍用上面的英文名，用户说下载文件名无所谓）
TITLES = [
    "① 服务端配置 · 上传到路由器",
    "② 收音机列表·两段式（当前使用） · 写进板子",
    "③ 收音机列表·四段式（板子也支持） · 写进板子",
    "④ 检查报告 · 看改了哪些频道",
]


class App:
    def __init__(self, root: tk.Tk):
        self.root = root
        root.title("频道清单转换工具")
        root.geometry("780x580")
        root.minsize(660, 460)
        self.results = None

        main = ttk.Frame(root, padding=10)
        main.pack(fill=tk.BOTH, expand=True)

        ttk.Label(main, text="频道清单（txt / m3u 内容，可直接粘贴）").pack(anchor=tk.W)

        box = ttk.Frame(main)
        box.pack(fill=tk.BOTH, expand=True, pady=(4, 0))
        self.src = tk.Text(box, height=8, wrap=tk.NONE, font=("Consolas", 10))
        self.src.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        sb = ttk.Scrollbar(box, command=self.src.yview)
        sb.pack(side=tk.RIGHT, fill=tk.Y)
        self.src.configure(yscrollcommand=sb.set)

        bar = ttk.Frame(main)
        bar.pack(fill=tk.X, pady=6)
        ttk.Button(bar, text="粘贴", command=self.paste_in).pack(side=tk.LEFT)
        ttk.Button(bar, text="导入文件", command=self.load).pack(side=tk.LEFT, padx=(6, 0))
        ttk.Button(bar, text="清空", command=lambda: self.src.delete("1.0", tk.END)).pack(
            side=tk.LEFT, padx=6
        )

        pf = ttk.Frame(main)
        pf.pack(fill=tk.X, pady=4)
        ttk.Label(pf, text="服务器 IP").pack(side=tk.LEFT)
        self.ip = ttk.Entry(pf, width=16)
        self.ip.insert(0, "192.168.1.2")
        self.ip.pack(side=tk.LEFT, padx=(4, 14))
        ttk.Label(pf, text="端口").pack(side=tk.LEFT)
        self.port = ttk.Entry(pf, width=8)
        self.port.insert(0, "6666")
        self.port.pack(side=tk.LEFT, padx=(4, 14))
        ttk.Label(pf, text="默认分组").pack(side=tk.LEFT)
        self.group = ttk.Entry(pf, width=12)
        self.group.insert(0, "自定义")
        self.group.pack(side=tk.LEFT, padx=4)
        ttk.Button(pf, text="开始转换", command=self.run).pack(side=tk.RIGHT)

        howto = (
            "转换后怎么用：① 服务端配置上传到路由器 /opt/esp32-iptv/iptv-channels.cfg 并重启推流；"
            "② 或 ③ 收音机列表粘贴到板子 http://192.168.1.65/nettv 保存（按固件选一份）；"
            "④ 检查报告看改了哪些频道。两边 key 必须一致，只改一边还是放不出来。"
        )
        ttk.Label(main, text=howto, wraplength=740, justify=tk.LEFT, foreground="#6b7280").pack(
            anchor=tk.W, pady=(6, 0)
        )

        self.nb = ttk.Notebook(main)
        self.nb.pack(fill=tk.BOTH, expand=True, pady=(8, 4))
        self.outs = {}
        for key, title in zip(("o1", "o2", "o3", "o4"), TITLES):
            page = ttk.Frame(self.nb)
            text = tk.Text(page, wrap=tk.NONE, font=("Consolas", 10))
            text.pack(fill=tk.BOTH, expand=True)
            self.nb.add(page, text=title)
            self.outs[key] = text

        ttk.Button(main, text="保存全部 4 个文件", command=self.save_all).pack(fill=tk.X, pady=4)
        ttk.Button(
            main, text="复制当前页结果", command=self.copy_current
        ).pack(fill=tk.X, pady=(0, 4))

    def paste_in(self):
        try:
            text = self.root.clipboard_get()
        except tk.TclError:
            messagebox.showinfo("提示", "剪贴板里没有文本内容。")
            return
        self.src.delete("1.0", tk.END)
        self.src.insert("1.0", text)

    def copy_current(self):
        idx = self.nb.index(self.nb.select())
        text = self.outs[("o1", "o2", "o3", "o4")[idx]].get("1.0", tk.END).strip("\n")
        if not text:
            messagebox.showinfo("提示", "这一页还没有转换结果，先点“开始转换”。")
            return
        self.root.clipboard_clear()
        self.root.clipboard_append(text)
        messagebox.showinfo("已复制", "当前页结果已复制到剪贴板（完整内容，非截断）。")

    def load(self):
        path = filedialog.askopenfilename(
            filetypes=[("清单文件", "*.txt *.m3u *.m3u8"), ("所有文件", "*.*")]
        )
        if not path:
            return
        try:
            text = Path(path).read_text(encoding="utf-8-sig", errors="replace")
            self.src.delete("1.0", tk.END)
            self.src.insert("1.0", text)
        except Exception as exc:
            messagebox.showerror("读取失败", str(exc))

    def run(self):
        text = self.src.get("1.0", tk.END)
        if not text.strip():
            messagebox.showwarning("提示", "请先粘贴或导入频道清单。")
            return
        entries = builder.parse_input(text, self.group.get().strip() or "自定义")
        self.results = builder.build(
            entries,
            self.ip.get().strip() or "192.168.1.2",
            self.port.get().strip() or "6666",
        )
        for key, content in zip(("o1", "o2", "o3", "o4"), self.results):
            widget = self.outs[key]
            widget.delete("1.0", tk.END)
            widget.insert("1.0", content)
        messagebox.showinfo("完成", f"已处理 {len(entries)} 条，点「保存全部」导出 4 个文件。")

    def save_all(self):
        if not self.results:
            messagebox.showwarning("提示", "请先点「开始转换」。")
            return
        folder = filedialog.askdirectory(title="选择保存文件夹")
        if not folder:
            return
        for name, content in zip(NAMES, self.results):
            Path(folder, name).write_text(content, encoding="utf-8")
        messagebox.showinfo("完成", "4 个文件已保存到：\n" + folder)


if __name__ == "__main__":
    root = tk.Tk()
    App(root)
    root.mainloop()
