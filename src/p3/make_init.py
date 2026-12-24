#!/usr/bin/env python3
"""拼装 p3/init.c：p1/head.c（syscall/日志/LED/DRM UAPI）+ Wemthon 解释器 + P2 画布
+ P3 wemfs / 应用层 / 屏幕键盘 / 系统外壳 + p3/tail_head.inc（DRM/输入骨架）+ p3/tail.c（设备尾段）。
同时把 splash/init.c 的 logdump 写入代码块注入 p3/tail.c 的 /*__LOGDUMP__*/ 占位。
用法: python3 p3/make_init.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
head = (ROOT / "p1/head.c").read_text()
tail = (ROOT / "p3/tail.c").read_text()
splash = (ROOT / "splash/init.c").read_text()
a = splash.index("static u8 g_gpt_hdr[512];")
endmark = '  log_str(ok ? "wem-init: debug written logdump\\n" : "wem-init: debug write FAILED\\n");\n}\n'
b = splash.index(endmark) + len(endmark)
logdump = splash[a:b]
assert "/*__LOGDUMP__*/" in tail
tail = tail.replace("/*__LOGDUMP__*/", logdump)

init = '''/* wemAOS P3.14 init（自包含单编译单元；由 p3/make_init.py 拼装，勿手改）
 * 结构：p1/head.c（syscall/调试/LED/DRM UAPI）
 *       + Wemthon 解释器 + P2 画布
 *       + wemfs（自研块设备文件系统）+ P3 应用层 + 屏幕键盘 + 系统外壳
 *       + p3/tail_head.inc（DRM 双缓冲/输入子进程）+ p3/tail.c（设备钩子/主循环/logdump）
 */
''' + head + '''
/* ================================================================== Wemthon 虚拟机 + 画布 */
#include "../p2/interp/wemthon.h"
#include "../p2/interp/wm_core.c"
#include "../p2/interp/wm_compile.c"
#include "../p2/canvas.c"

/* ================================================================== P3：wemfs / 应用 / 键盘 / 外壳 */
#include "hw.h"
#include "shell_api.h"
#include "wemfs.c"
#include "app.c"
#include "keyboard.c"
#include "system.c"

/* ================================================================== 设备运行时（P1.1 骨架 + P3 尾段） */
#include "tail_head.inc"
''' + tail
(ROOT / "p3/init.c").write_text(init)
print("wrote", ROOT / "p3/init.c", len(init), "bytes")
