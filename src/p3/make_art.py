#!/usr/bin/env python3
"""把 p3/art/src/*.png（AI 生成的墨迹图标与 logo 素材）处理成系统可用的资源：
  1. 去掉右下角的生成式水印（用上方 170px 的纸面纹理无缝替换）
  2. 提取墨迹覆盖率（4-bit alpha 蒙版）
  3. 生成 p3/art_assets.h（图标 160x160 蒙版 + logo 760px 宽蒙版）
  4. 清洗后的整图另存 p3/art/clean/<name>.png，墨迹蒙版另存 p3/art/mask/<name>.png（预览/发布用）
  5. fastboot.png（手写 fastboot 字标）去水印后导出 p3/fastboot_mask_data.py，供 logo_render.py 画 Fastboot 屏
用法: python3 p3/make_art.py
"""
from pathlib import Path
import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
ART = ROOT / "p3" / "art"
SRC = ART / "src"
CLEAN = ART / "clean"
MASK = ART / "mask"
OUT = ROOT / "p3" / "art_assets.h"

ICON_FILES = {
    "settings": "settings.png",
    "clock": "clock.png",
    "notes": "notes.png",
    "calc": "calc.png",
    "files": "files.png",
    "demo": "demo.png",
    "diag": "diag.png",
    "hello": "hello.png",
    "browser": "browser.png",
}
LOGO_FILE = "logo.png"
ICON_SIZE = 160
LOGO_W = 760
FASTBOOT_FILE = "fastboot.png"
FASTBOOT_W = 900


def luma(a):
    return 0.299 * a[:, :, 0] + 0.587 * a[:, :, 1] + 0.114 * a[:, :, 2]


def remove_watermark(a, x0=1620, y0=1880, dy=170, feather=14):
    """右下角水印区（x>=x0, y>=y0）用上方 dy 像素的纸面纹理替换并羽化接缝。"""
    H, W = a.shape[:2]
    patch = a[y0 - dy:H - dy, x0:W].copy()
    orig = a[y0:H, x0:W].copy()
    h = patch.shape[0]
    wgt = np.ones((h, 1, 1), dtype=np.float32)
    for i in range(h):
        if i < feather:
            wgt[i] = 0.5 - 0.5 * np.cos(np.pi * (i + 0.5) / feather)
        elif i >= h - feather:
            wgt[i] = 0.5 - 0.5 * np.cos(np.pi * (h - 1 - i + 0.5) / feather)
    out = orig * (1.0 - wgt) + patch * wgt
    a[y0:H, x0:W] = out
    return a


def ink_alpha(a):
    """由纸底 + 墨迹亮暗估算墨迹覆盖率 0..1"""
    L = luma(a)
    border = np.concatenate([L[:48, :].ravel(), L[-48:, :].ravel(), L[:, :48].ravel(), L[:, -48:].ravel()])
    bg = float(np.percentile(border, 70))
    al = (bg - L) / (bg - 25.0)
    al = np.clip(al, 0.0, 1.0)
    al = (al - 0.075) / 0.86
    al = np.clip(al, 0.0, 1.0)
    al = al ** 0.88
    return al


def crop_square(mask, factor):
    ys, xs = np.where(mask > 0.3)
    y0, y1, x0, x1 = ys.min(), ys.max() + 1, xs.min(), xs.max() + 1
    cy, cx = (y0 + y1) / 2.0, (x0 + x1) / 2.0
    side = max(y1 - y0, x1 - x0) * factor
    half = side / 2.0
    yA, yB = int(round(cy - half)), int(round(cy + half))
    xA, xB = int(round(cx - half)), int(round(cx + half))
    out = np.zeros((yB - yA, xB - xA), dtype=np.float32)
    sy0, sy1 = max(0, yA), min(mask.shape[0], yB)
    sx0, sx1 = max(0, xA), min(mask.shape[1], xB)
    out[sy0 - yA:sy1 - yA, sx0 - xA:sx1 - xA] = mask[sy0:sy1, sx0:sx1]
    return out


def resize_mask(mask, w, h):
    im = Image.fromarray(mask.astype(np.float32), mode="F").resize((w, h), Image.Resampling.LANCZOS)
    return np.clip(np.asarray(im, dtype=np.float32), 0.0, 1.0)


def pack4(mask):
    q = np.clip(np.rint(mask * 15.0), 0, 15).astype(np.uint8)
    h, w = q.shape
    assert w % 2 == 0
    even = q[:, 0::2] << 4
    odd = q[:, 1::2]
    return (even | odd).astype(np.uint8)


def c_array(name, data):
    out = ["static const unsigned char %s[%d] = {\n" % (name, len(data))]
    for i in range(0, len(data), 24):
        out.append("  " + ",".join(str(int(v)) for v in data[i:i + 24]) + ",\n")
    out.append("};\n")
    return "".join(out)


def main():
    CLEAN.mkdir(parents=True, exist_ok=True)
    MASK.mkdir(parents=True, exist_ok=True)
    arrays = []
    entries = []
    for key, fn in ICON_FILES.items():
        im = Image.open(SRC / fn).convert("RGB")
        a = np.asarray(im).astype(np.float32)
        a = remove_watermark(a)
        Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).save(CLEAN / (key + ".png"))
        al = ink_alpha(a)
        if key == "demo":
            # 胶片图标天然 2.5:1 宽幅：取正中 900x900 的「一格胶片」方裁切，128px 居中放入蒙版
            cy, cx, side = 1017, 1024, 900
            crop = al[cy - side // 2:cy + side // 2, cx - side // 2:cx + side // 2]
            small = resize_mask(crop, 128, 128)
            m = np.zeros((ICON_SIZE, ICON_SIZE), dtype=np.float32)
            off = (ICON_SIZE - 128) // 2
            m[off:off + 128, off:off + 128] = small
        else:
            sq = crop_square(al, 1.25)
            m = resize_mask(sq, ICON_SIZE, ICON_SIZE)
        Image.fromarray(np.clip(m * 255.0 + 0.5, 0, 255).astype(np.uint8)).save(MASK / (key + ".png"))
        arr = pack4(m)
        name = "g_art_icon_" + key
        arrays.append(c_array(name, arr.tobytes()))
        entries.append((key, ICON_SIZE, ICON_SIZE, name))
        print("icon", key, "->", m.shape, "bytes", arr.size, "ink mean %.3f" % m.mean())

    im = Image.open(SRC / LOGO_FILE).convert("RGB")
    a = np.asarray(im).astype(np.float32)
    a = remove_watermark(a)
    Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).save(CLEAN / "logo.png")
    al = ink_alpha(a)
    ys, xs = np.where(al > 0.3)
    pad = 10
    y0, y1 = max(0, ys.min() - pad), min(al.shape[0], ys.max() + 1 + pad)
    x0, x1 = max(0, xs.min() - pad), min(al.shape[1], xs.max() + 1 + pad)
    crop = al[y0:y1, x0:x1]
    lh = int(round(LOGO_W * crop.shape[0] / crop.shape[1]))
    lm = resize_mask(crop, LOGO_W, lh)
    Image.fromarray(np.clip(lm * 255.0 + 0.5, 0, 255).astype(np.uint8)).save(MASK / "logo.png")
    # 同时导出一份压缩蒙版给 logo_render.py（第一屏生成脚本可独立运行，不依赖 p3/art）
    import base64, zlib
    q8 = np.clip(lm * 255.0 + 0.5, 0, 255).astype(np.uint8)
    b64 = base64.b64encode(zlib.compress(q8.tobytes(), 9)).decode("ascii")
    (ROOT / "p3" / "logo_mask_data.py").write_text(
        '"""wemAOS logo 蒙版（由 p3/make_art.py 生成，勿手改）：%dx%d，zlib+base64 的 8-bit 灰度覆盖率。"""\n'
        'LOGO_W, LOGO_H = %d, %d\nMASK_Z_B64 = (\n' % (LOGO_W, lh, LOGO_W, lh)
        + "\n".join('    "%s"' % b64[i:i + 100] for i in range(0, len(b64), 100)) + "\n)\n")
    arr = pack4(lm)
    arrays.append(c_array("g_art_logo", arr.tobytes()))
    print("logo ->", lm.shape, "bytes", arr.size)

    # 手写 fastboot 字标（2848x1600 纸底图，水印在 x2565-2810,y1514-1567）→ 独立蒙版数据给 logo_render.py
    im = Image.open(SRC / FASTBOOT_FILE).convert("RGB")
    a = np.asarray(im).astype(np.float32)
    a = remove_watermark(a, x0=2520, y0=1470, dy=150, feather=16)
    Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).save(CLEAN / "fastboot.png")
    al = ink_alpha(a)
    ys, xs = np.where(al > 0.3)
    pad = 20
    y0, y1 = max(0, ys.min() - pad), min(al.shape[0], ys.max() + 1 + pad)
    x0, x1 = max(0, xs.min() - pad), min(al.shape[1], xs.max() + 1 + pad)
    crop = al[y0:y1, x0:x1]
    fh = int(round(FASTBOOT_W * crop.shape[0] / crop.shape[1]))
    fm = resize_mask(crop, FASTBOOT_W, fh)
    Image.fromarray(np.clip(fm * 255.0 + 0.5, 0, 255).astype(np.uint8)).save(MASK / "fastboot.png")
    import base64, zlib
    fq8 = np.clip(fm * 255.0 + 0.5, 0, 255).astype(np.uint8)
    fb64 = base64.b64encode(zlib.compress(fq8.tobytes(), 9)).decode("ascii")
    (ROOT / "p3" / "fastboot_mask_data.py").write_text(
        '"""手写 fastboot 字标蒙版（由 p3/make_art.py 生成，勿手改）：%dx%d，zlib+base64 的 8-bit 灰度覆盖率。"""\n'
        'FB_W, FB_H = %d, %d\nFB_MASK_Z_B64 = (\n' % (FASTBOOT_W, fh, FASTBOOT_W, fh)
        + "\n".join('    "%s"' % fb64[i:i + 100] for i in range(0, len(fb64), 100)) + "\n)\n")
    print("fastboot ->", fm.shape, "ink mean %.3f" % fm.mean())

    head = ["/* 由 p3/make_art.py 生成，勿手改；源: p3/art/src/*.png（水印已去除） */\n",
            "#ifndef P3_ART_ASSETS_H\n#define P3_ART_ASSETS_H\n",
            "typedef struct { const char *id; int w, h; const unsigned char *a4; } art_IconMask;\n"]
    body = "".join(arrays)
    decl = "static const art_IconMask g_art_icons[] = {\n"
    for key, w, h, name in entries:
        decl += '  {"%s", %d, %d, %s},\n' % (key, w, h, name)
    decl += "};\n#define ART_NICONS ((int)(sizeof(g_art_icons) / sizeof(g_art_icons[0])))\n"
    decl += "#define ART_LOGO_W %d\n#define ART_LOGO_H %d\n" % (LOGO_W, lh)
    decl += ("static const art_IconMask *art_icon_find(const char *id, unsigned int len) {\n"
             "  for (int i = 0; i < ART_NICONS; i++) {\n"
             "    const char *s = g_art_icons[i].id;\n"
             "    unsigned int k = 0;\n"
             "    while (k < len && s[k] && s[k] == id[k]) k++;\n"
             "    if (k == len && s[k] == 0) return &g_art_icons[i];\n"
             "  }\n  return 0;\n}\n")
    OUT.write_text(head[0] + head[1] + head[2] + body + decl + "#endif\n")
    print("wrote", OUT, OUT.stat().st_size, "bytes")


if __name__ == "__main__":
    main()
