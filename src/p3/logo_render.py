"""wemAOS 第一屏 / logo 渲染（P3.2）：水墨 wemAOS 字标 + 釉滴涟漪 + 暖橙/青绿柔光。
Fastboot 屏使用手写毛笔 fastboot 字标（fastboot_mask_data.py，已去水印）。
由 p3/make_logo.py 与 p3/mix2s_logo_patch.py 共用；只依赖 numpy、Pillow 与 *_mask_data.py。
"""
from pathlib import Path
import struct
import numpy as np
from PIL import Image

BG = np.array([10, 11, 15], dtype=np.float32)
PAPER = np.array([243, 239, 228], dtype=np.float32)
WARM = np.array([225, 85, 42], dtype=np.float32)
TEAL = np.array([63, 182, 168], dtype=np.float32)
RINGC = np.array([207, 197, 174], dtype=np.float32)


def add_glow(img, cx, cy, r, color, strength):
    H, W = img.shape[:2]
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    d = np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2) / max(r, 1.0)
    k = np.clip(1.0 - d, 0.0, 1.0) ** 2.2 * strength
    img += color[None, None, :] * k[:, :, None]


def add_ring(img, cx, cy, r, thick, color, alpha):
    H, W = img.shape[:2]
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    d = np.abs(np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2) - r)
    k = np.clip(1.0 - (d - thick * 0.5), 0.0, 1.0) * alpha
    k = np.clip(k, 0.0, 1.0)[:, :, None]
    img[:] = img * (1.0 - k) + color[None, None, :] * k


def load_logo_mask():
    import base64, zlib
    import logo_mask_data as md
    raw = zlib.decompress(base64.b64decode(md.MASK_Z_B64))
    return (np.frombuffer(raw, dtype=np.uint8).reshape(md.LOGO_H, md.LOGO_W).astype(np.float32) / 255.0)


LOGO = load_logo_mask()


def load_fastboot_mask():
    import base64, zlib
    import fastboot_mask_data as fd
    raw = zlib.decompress(base64.b64decode(fd.FB_MASK_Z_B64))
    return (np.frombuffer(raw, dtype=np.uint8).reshape(fd.FB_H, fd.FB_W).astype(np.float32) / 255.0)


FASTBOOT = load_fastboot_mask()


def paste_mask(img, mask, x0, y0, w, color, opacity=1.0):
    """把 0..1 覆盖率蒙版缩到宽 w、以 (x0,y0) 左上角贴到 img 上（保留笔锋细节）。"""
    h, W = mask.shape
    lh = max(1, int(round(w * h / W)))
    m = np.asarray(Image.fromarray(np.clip(mask * 255.0, 0, 255).astype(np.uint8)).resize(
        (w, lh), Image.Resampling.LANCZOS), dtype=np.float32) / 255.0
    a = np.clip(m * opacity, 0.0, 1.0)[:, :, None]
    H2, W2 = img.shape[:2]
    xa, ya = max(0, x0), max(0, y0)
    xb, yb = min(W2, x0 + w), min(H2, y0 + lh)
    if xb <= xa or yb <= ya:
        return lh
    sub = img[ya:yb, xa:xb, :]
    am = a[ya - y0:yb - y0, xa - x0:xb - x0, :]
    img[ya:yb, xa:xb, :] = sub * (1.0 - am) + color[None, None, :] * am
    return lh


def render_splash(w, h, variant="first"):
    """variant: first / second / third / fastboot / small / tiny"""
    img = np.zeros((h, w, 3), dtype=np.float32)
    s = w / 1080.0
    img[:] = BG
    # 与系统启动动画同款：右上暖橙、左下青绿柔光
    warm_k = 0.34 if variant == "first" else (0.24 if variant == "second" else 0.20)
    add_glow(img, w * 0.81, h * 0.22, 640 * s, WARM, warm_k)
    add_glow(img, w * 0.16, h * 0.77, 660 * s, TEAL, 0.16)
    if variant == "third":
        add_glow(img, w * 0.22, h * 0.34, 520 * s, WARM, 0.14)

    cx, cy = w * 0.5, h * 0.468
    # 涟漪：与开机动画衔接的三圈
    ring_r = [0.30, 0.40, 0.50]
    ring_a = [0.20, 0.14, 0.09]
    if variant == "second":
        ring_r = [0.26, 0.34, 0.42]
    for i, (rr, aa) in enumerate(zip(ring_r, ring_a)):
        add_ring(img, cx, cy, rr * w, 2.2 * s + 0.8, RINGC, aa)
        add_ring(img, cx, cy, rr * w * 0.86, 1.4 * s + 0.6, WARM, aa * 0.45)

    # 中心暖核
    add_glow(img, cx, cy, 70 * s, WARM, 0.55)

    if variant == "fastboot":
        # Fastboot 屏：中心手写毛笔 fastboot 字标（paper 色），下方小号 wemAOS 字标 + 橙色细线
        narrow = (w / float(h)) < 0.68
        fw = int(round(w * (0.88 if narrow else 0.78)))
        fh = max(1, int(round(fw * FASTBOOT.shape[0] / FASTBOOT.shape[1])))
        fx = int(round(cx - fw / 2.0))
        fy = int(round(h * 0.44 - fh / 2.0))
        add_glow(img, cx, h * 0.44, fw * 0.42, WARM, 0.16)
        paste_mask(img, FASTBOOT, fx, fy, fw, np.array([247, 243, 233], dtype=np.float32), 1.0)
        # 小号 wemAOS 落款
        lw2 = int(round(w * 0.30))
        lh2 = max(1, int(round(lw2 * LOGO.shape[0] / LOGO.shape[1])))
        ly2 = int(round(h * (0.60 if narrow else 0.615)))
        paste_mask(img, LOGO, int(round(cx - lw2 / 2.0)), ly2, lw2, PAPER, 0.62)
        # 橙色细线 + 暖点
        liney = ly2 + lh2 + int(round(30 * s))
        half = lw2 * 0.5
        xa, xb = int(cx - half), int(cx + half)
        th = max(2, int(round(3 * s)))
        if 0 <= liney < h - th:
            img[liney:liney + th, xa:xb, :] = img[liney:liney + th, xa:xb, :] * 0.15 + WARM[None, None, :] * 0.85
        add_glow(img, cx, liney, 22 * s, WARM, 0.85)
        # 轻微暗角
        yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
        d = np.sqrt(((xx - w / 2) / (w * 0.72)) ** 2 + ((yy - h / 2) / (h * 0.72)) ** 2)
        img *= np.clip(1.08 - 0.22 * d * d, 0.55, 1.0)[:, :, None]
        return Image.fromarray(np.clip(img, 0, 255).astype(np.uint8), "RGB")

    # 水墨 logo
    lw = int(round(w * (0.50 if variant not in ("small", "tiny") else 0.64)))
    lmask = Image.fromarray(np.clip(LOGO * 255.0, 0, 255).astype(np.uint8)).resize(
        (lw, max(1, int(round(lw * LOGO.shape[0] / LOGO.shape[1])))), Image.Resampling.LANCZOS)
    lm = np.asarray(lmask, dtype=np.float32) / 255.0
    lh = lm.shape[0]
    x0 = int(round(cx - lw / 2.0))
    y0 = int(round(cy - lh / 2.0))
    a = lm[:, :, None]
    reg = img[y0:y0 + lh, x0:x0 + lw, :]
    img[y0:y0 + lh, x0:x0 + lw, :] = reg * (1.0 - a) + PAPER[None, None, :] * a

    # 字标下方橙色细线 + 中心点
    ly = cy + lh / 2.0 + 28 * s
    half = lw * 0.27
    xa, xb = int(cx - half), int(cx + half)
    th = max(2, int(round(3 * s)))
    yt = int(round(ly))
    if 0 <= yt < h - th:
        img[yt:yt + th, xa:xb, :] = img[yt:yt + th, xa:xb, :] * 0.15 + WARM[None, None, :] * 0.85
    dot_r = max(2.0, 4.0 * s)
    add_glow(img, cx, ly, dot_r * 3.2, WARM, 0.8)
    # 小白点
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    dd = np.sqrt((xx - cx) ** 2 + (yy - ly) ** 2)
    k = np.clip(dot_r - dd + 0.5, 0.0, 1.0)[:, :, None]
    img[:] = img * (1.0 - k) + np.array([255, 225, 185], dtype=np.float32)[None, None, :] * k

    # 轻微暗角
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    d = np.sqrt(((xx - w / 2) / (w * 0.72)) ** 2 + ((yy - h / 2) / (h * 0.72)) ** 2)
    img *= np.clip(1.08 - 0.22 * d * d, 0.55, 1.0)[:, :, None]
    return Image.fromarray(np.clip(img, 0, 255).astype(np.uint8), "RGB")




def bmp_info_bytes(d):
    fsize = struct.unpack_from("<I", d, 2)[0]
    off = struct.unpack_from("<I", d, 10)[0]
    hs = struct.unpack_from("<I", d, 14)[0]
    w, h = struct.unpack_from("<ii", d, 18)
    bpp = struct.unpack_from("<H", d, 28)[0]
    return dict(len=len(d), fsize=fsize, off=off, hs=hs, w=w, h=abs(h), bpp=bpp)


def render_bmp_bytes(w, h, variant):
    im = render_splash(w, h, variant)
    import io
    buf = io.BytesIO()
    im.save(buf, "BMP")
    return buf.getvalue(), im
