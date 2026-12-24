#!/usr/bin/env python3
"""把 p3/apps/*.wpy（lib.wpy 自动前置）生成 p3/build/sys_sources.h 字节数组。
用法: python3 p3/make_sources.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parent
APPS = ["home", "settings", "clock", "notes", "calc", "files", "browser", "diag", "net", "hello"]
NO_LIB = {"hello"}  # 示例用户应用保持单文件独立（便于长按卸载演示与作为用户应用模板）

def c_array(name: str, data: bytes) -> str:
    out = ["static const char g_src_%s[] = {\n" % name]
    for i in range(0, len(data), 16):
        out.append("  " + ",".join(str(x) for x in data[i:i + 16]) + ",\n")
    out.append("};\n")
    return "".join(out)

def main() -> None:
    lib = (ROOT / "apps" / "lib.wpy").read_bytes()
    bdir = ROOT / "build"
    if not bdir.is_dir():
        bdir.mkdir()
    parts = ["/* 由 p3/make_sources.py 生成，勿手改；源: p3/apps/*.wpy（lib.wpy 已前置） */\n",
             "#ifndef P3_SYS_SOURCES_H\n#define P3_SYS_SOURCES_H\n"]
    for a in APPS:
        raw = (ROOT / "apps" / (a + ".wpy")).read_bytes()
        data = raw if a in NO_LIB else lib + b"\n" + raw
        parts.append(c_array(a, data))
        print("app", a, "raw", len(raw), "embedded", len(data))
    for a in APPS:
        parts.append("static const u32 g_src_%s_len = (u32)sizeof(g_src_%s);\n" % (a, a))
    parts.append("#endif\n")
    (bdir / "sys_sources.h").write_text("".join(parts))
    print("wrote", bdir / "sys_sources.h")

if __name__ == "__main__":
    main()
