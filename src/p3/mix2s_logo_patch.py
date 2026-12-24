#!/usr/bin/env python3
"""在 MIX 2S 原机 logo 分区备份上「原位替换」第一屏（不改表项、偏移与原分区布局）。

用法（在电脑上运行，需要与 mix2s_logo_patch.py 同目录的 logo_render.py、logo_mask_data.py）：
    python3 mix2s_logo_patch.py logo-orig.img              # 输出 logo-orig.wem.img
    python3 mix2s_logo_patch.py logo-orig.img logo-wem.img
    python3 mix2s_logo_patch.py --info logo-orig.img       # 只列出识别到的 BMP 槽位

原理：先按 0x4000 处的 "LOGO!!!!" 表项定位每个 BMP 槽位；若没有该表头（新固件可能不同），
就全盘扫描合法的 24-bit BMP 头。按尺寸识别：
    1080x2160 / 1080x1920（整屏第一屏）→ 依次替换为 wemAOS 水墨第一屏（first/second/third）
    558x992 / 760x900（Fastboot 画面）  → 手写毛笔 fastboot 字标画面
    178x350（关机充电图示）             → 对应尺寸的 wemAOS 字标画面
同尺寸 24-bit BMP 字节数完全一致，所以原地覆盖后表项、偏移、其它数据都不受影响。
刷入：fastboot flash logo logo-wem.img；还原：fastboot flash logo logo-orig.img
"""
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from logo_render import render_bmp_bytes, bmp_info_bytes  # noqa: E402

BLOCK = 4096


def parse_bmp_at(data, pos, limit):
    """pos 处是否为合法 24-bit 未压缩 BMP；返回 (fsize, w, h) 或 None"""
    if pos < 0 or pos + 54 > len(data) or pos + 54 > limit:
        return None
    if data[pos:pos + 2] != b"BM":
        return None
    fsize = struct.unpack_from("<I", data, pos + 2)[0]
    off = struct.unpack_from("<I", data, pos + 10)[0]
    hs = struct.unpack_from("<I", data, pos + 14)[0]
    w, h = struct.unpack_from("<ii", data, pos + 18)
    bpp = struct.unpack_from("<H", data, pos + 28)[0]
    comp = struct.unpack_from("<I", data, pos + 30)[0]
    if bpp != 24 or comp != 0 or hs not in (40, 108, 124, 138):
        return None
    if w <= 0 or h == 0 or w > 4096 or abs(h) > 4096:
        return None
    ah = abs(h)
    stride = ((w * 3 + 3) // 4) * 4
    if off + stride * ah != fsize:
        return None
    if pos + fsize > limit:
        return None
    return fsize, w, ah


def find_slots(data):
    """返回 [(offset, capacity, w, h, fsize, src)]，按 offset 升序"""
    slots = []
    seen = set()
    # 1) 表头
    if len(data) >= 0x4008 and data[0x4000:0x4008] == b"LOGO!!!!":
        p = 0x4008
        raw = []
        while p + 8 <= len(data) and len(raw) < 16:
            o, n = struct.unpack_from("<II", data, p)
            if o == 0 and n == 0:
                break
            if n == 0 or o * BLOCK + n * BLOCK > len(data):
                break
            raw.append((o * BLOCK, n * BLOCK))
            p += 8
        for i, (off, cap) in enumerate(raw):
            lim = raw[i + 1][0] if i + 1 < len(raw) else len(data)
            r = parse_bmp_at(data, off, min(len(data), off + cap))
            if r:
                fsize, w, h = r
                slots.append((off, cap, w, h, fsize, "table#%d" % i))
                seen.add(off)
    # 2) 扫描（补漏 / 无表头时）
    pos = 0
    while True:
        i = data.find(b"BM", pos)
        if i < 0 or i + 54 > len(data):
            break
        if i not in seen:
            r = parse_bmp_at(data, i, len(data))
            if r:
                fsize, w, h = r
                if (w, h) in ((1080, 2160), (1080, 1920), (760, 900), (558, 992), (178, 350)):
                    slots.append((i, fsize, w, h, fsize, "scan"))
                    seen.add(i)
                    pos = i + fsize
                    continue
        pos = i + 2
    slots.sort(key=lambda s: s[0])
    return slots


def choose_variant(w, h, tall_index):
    if (w, h) in ((1080, 2160), (1080, 1920)):
        return ["first", "second", "third"][tall_index % 3]
    if (w, h) in ((760, 900), (558, 992)):
        return "fastboot"   # MIX2S 官方 5 槽布局里 02.bmp(558x992) 即 Fastboot 界面；部分固件为 760x900
    if (w, h) == (178, 350):
        return "tiny"
    return None


def main():
    args = [a for a in sys.argv[1:]]
    info_only = False
    if "--info" in args:
        info_only = True
        args.remove("--info")
    if not args:
        print(__doc__)
        sys.exit(2)
    src = Path(args[0])
    dst = Path(args[1]) if len(args) > 1 else src.with_suffix(".wem.img")
    data = bytearray(src.read_bytes())
    slots = find_slots(data)
    if not slots:
        print("没有识别到任何 BMP 槽位：请确认输入是 MIX 2S 的完整 logo 分区备份（dd if=/dev/block/by-name/logo）")
        sys.exit(1)
    print("输入 %s (%d 字节)，识别到 %d 个 BMP 槽位：" % (src, len(data), len(slots)))
    tall = 0
    replaced = 0
    for (off, cap, w, h, fsize, where) in slots:
        variant = choose_variant(w, h, tall)
        if (w, h) in ((1080, 2160), (1080, 1920)):
            tall += 1
        if variant is None:
            print("  @0x%06x %-9s %4dx%-4d %8d B  保留（未知尺寸）" % (off, where, w, h, fsize))
            continue
        new, _ = render_bmp_bytes(w, h, variant)
        assert len(new) == fsize, (len(new), fsize, w, h)
        if len(new) > cap:
            print("  @0x%06x %-9s %4dx%-4d 槽位容量不足，跳过" % (off, where, w, h))
            continue
        if info_only:
            print("  @0x%06x %-9s %4dx%-4d %8d B  → 将替换为 %s" % (off, where, w, h, fsize, variant))
            continue
        data[off:off + len(new)] = new
        replaced += 1
        print("  @0x%06x %-9s %4dx%-4d %8d B  → %s" % (off, where, w, h, fsize, variant))
    if info_only:
        return
    dst.write_bytes(data)
    print("已写出 %s（替换 %d 个槽位，其余字节原样保留）" % (dst, replaced))
    print("刷入：fastboot flash logo %s    还原：fastboot flash logo %s" % (dst.name, src.name))


if __name__ == "__main__":
    main()
