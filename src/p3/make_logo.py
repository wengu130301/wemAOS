#!/usr/bin/env python3
"""wemAOS P3.2 第一屏（Xiaomi MIX 2S / polaris logo 分区）镜像制作。

产出（p3/build/logo/ 下）：
  01.bmp .. 05.bmp      标准 24-bit BMP（1080x1920 第一屏 / 558x992 Fastboot 屏(手写 fastboot 字标) /
                        178x350 关机充电 / 1080x1920 解锁后第二屏 / 1080x1920 系统损坏）
  wem-logo-mix2s.img    可直接 fastboot flash logo 的镜像（20,537,344 字节；0x4000 头 "LOGO!!!!"
                        + 5 项(偏移块,大小块)，布局与 moonheart/sagit-logo-gen MIX2S 分支一致）
  preview_*.jpg         预览图（发布用）

调用：python3 p3/make_logo.py
注意：不同 MIUI/固件版本的 logo 分区布局可能不同；更稳妥的方式是用 p3/mix2s_logo_patch.py
     在你自己机器的 logo 分区备份上「原位替换」。
"""
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from logo_render import render_splash, bmp_info_bytes  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "p3" / "build" / "logo"
OUT.mkdir(parents=True, exist_ok=True)


def blocks_for(nbytes):
    return (nbytes + 4095) // 4096


def main():
    jobs = [
        ("01", 1080, 1920, "first"),
        ("02", 558, 992, "fastboot"),
        ("03", 178, 350, "tiny"),
        ("04", 1080, 1920, "second"),
        ("05", 1080, 1920, "third"),
    ]
    bmps = []
    for name, w, h, variant in jobs:
        im = render_splash(w, h, variant)
        p = OUT / (name + ".bmp")
        im.save(p, "BMP")
        data = p.read_bytes()
        info = bmp_info_bytes(data)
        assert info["w"] == w and info["h"] == h and info["bpp"] == 24, (name, info)
        assert info["fsize"] == info["len"] and info["off"] == 54 and info["hs"] == 40, (name, info)
        bmps.append((p, info["len"]))
        im.save(OUT / ("preview_" + name + ".jpg"), quality=92)
        print("bmp", name, "%dx%d" % (w, h), info["len"], "bytes", "variant", variant)

    # 与 sagit-logo-gen MIX2S 分支相同的表项起点（块号）
    entries = []
    blk = 5
    for p, n in bmps:
        nb = blocks_for(n)
        entries.append((blk, nb))
        blk += nb
    total = blk * 4096
    assert total == 0x1396000, hex(total)
    img = bytearray(total)
    hdr = b"LOGO!!!!"
    for o, n in entries:
        hdr += struct.pack("<II", o, n)
    img[0x4000:0x4000 + len(hdr)] = hdr
    for (p, n), (o, nb) in zip(bmps, entries):
        data = p.read_bytes()
        img[o * 4096:o * 4096 + len(data)] = data
    out = OUT / "wem-logo-mix2s.img"
    out.write_bytes(img)
    print("wrote", out, len(img), "bytes; header entries:", entries)

    # 自检：重新解析镜像
    d = out.read_bytes()
    assert d[0x4000:0x4008] == b"LOGO!!!!"
    for i, (o, nb) in enumerate(entries):
        b = d[o * 4096:o * 4096 + 54]
        assert b[:2] == b"BM", (i, o)
        w, h = struct.unpack_from("<ii", b, 18)
        print("  slot %d @0x%06x blocks=%d bmp=%dx%d" % (i, o * 4096, nb, w, abs(h)))
    print("verify ok")


if __name__ == "__main__":
    main()
