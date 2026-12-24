#!/usr/bin/env python3
"""拼装 p3.1 只读探针 init：p1/head.c + splash logdump 块 + p3/probe_main.inc → p3/build/probe_init.c"""
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
head = (ROOT / "p1/head.c").read_text()
probe = (ROOT / "p3/probe_main.inc").read_text()
splash = (ROOT / "splash/init.c").read_text()
a = splash.index("static u8 g_gpt_hdr[512];")
endmark = '  log_str(ok ? "wem-init: debug written logdump\\n" : "wem-init: debug write FAILED\\n");\n}\n'
b = splash.index(endmark) + len(endmark)
logdump = splash[a:b]

out = '''/* wemAOS P3.1 只读探针 init（由 p3/make_probe.py 拼装，勿手改） */
''' + head + "\n/* ---- logdump ---- */\n" + logdump + "\n/* ---- probe ---- */\n" + probe
p = ROOT / "p3/build/probe_init.c"
p.write_text(out)
print("wrote", p, len(out), "bytes")
