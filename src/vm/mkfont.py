#!/usr/bin/env python3
"""生成 wemVM 用的字体 blob 汇编文件（跨平台，免去三份手写 .S）。

canvas.c 在 WEM_HOST_BUILD 下用 `__asm__("_wem_font_blob")` 取符号，
所以主机端一律导出 `_wem_font_blob`（macOS 的 C 符号在汇编里本来就带下划线，
ELF / COFF 用同名符号也能被 __asm__ 精确指定）。

三个目标只有 section 指令不同：
  mac    Mach-O   .section __TEXT,__const
  linux  ELF      .section .rodata
  win    COFF     .section .rdata

用法: python3 vm/mkfont.py <项目根> <mac|linux|win> <输出.S>
"""
import sys
from pathlib import Path

SECTIONS = {
    "mac": ".section __TEXT,__const",
    "linux": ".section .rodata",
    "win": ".section .rdata",
}


def main() -> None:
    if len(sys.argv) != 4:
        print(__doc__)
        sys.exit(2)
    root = Path(sys.argv[1]).resolve()
    target = sys.argv[2]
    out = Path(sys.argv[3])
    if target not in SECTIONS:
        print("未知目标: %s（可选 %s）" % (target, "/".join(SECTIONS)))
        sys.exit(2)

    blob = root / "p2" / "font" / "build" / "font.bin"
    if not blob.is_file():
        print("找不到字体 blob: %s" % blob)
        sys.exit(1)

    out.parent.mkdir(parents=True, exist_ok=True)
    # .S 里只写文件名，构建时靠 -I p2/font/build 解析，保证仓库可在任意路径下构建
    out.write_text(
        "/* 由 vm/mkfont.py 生成，勿手改；源: p2/font/build/font.bin */\n"
        "%s\n"
        ".globl _wem_font_blob\n"
        ".balign 16\n"
        "_wem_font_blob:\n"
        '.incbin "font.bin"\n'
        % SECTIONS[target]
    )
    print("wrote %s (%s, %d bytes blob)" % (out, target, blob.stat().st_size))


if __name__ == "__main__":
    main()
