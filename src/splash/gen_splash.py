#!/usr/bin/env python3
"""瓷光 · 墨底开机画面「一点成器」——设计预览 + 字形位图导出。

所有几何/色彩常量在这里定义；固件里的 splash C 程序逐像素按同一组公式绘制。
输出:
  preview/wem-boot-dark.png   1080x2160 预览
  glyphs.h                    闻 / 瓷 / wemAOS 三张 8-bit alpha 位图
"""
import os
import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
W, H = 1080, 2160

# ---- 瓷光 · 墨底 令牌 ------------------------------------------------------
BG = (0x00, 0x00, 0x00)            # 纯墨黑：OLED 省电、与人知觉一致
CX, CY = 540, 952                  # 釉滴圆心
R_DROP = 46                        # 釉滴半径
DROP_HI = (0xFF, 0xA8, 0x82)       # 高光
DROP_MID = (0xDC, 0x56, 0x33)      # 朱砂正色
DROP_EDGE = (0x8E, 0x2B, 0x16)     # 朱砂暗缘
DROP_DEEP = (0x55, 0x14, 0x09)     # 最外缘
CINNABAR = (0xC2, 0x4A, 0x2E)      # 光晕
CELADON = (0x86, 0xAD, 0x9C)       # 青瓷
TEXT = (0xF4, 0xEF, 0xE5)          # 暖白
SUB = (0x96, 0x90, 0x84)           # 小字
LINE = (0xD9, 0x55, 0x33)          # 进度细线

RINGS = [  # (半径, 透明度, 线宽)
    (96, 0.46, 2.2),
    (150, 0.26, 1.7),
    (218, 0.13, 1.4),
]

TITLE_SIZE = 196
TITLE_TRACK = 28                   # 两字之间留的额外间距
TITLE_CENTER_Y = 1218
WORD_SIZE = 36
WORD_TRACK = 13
WORD_CENTER_Y = 1368
LINE_Y = 1452
LINE_W = 168
LINE_H = 2.4

SONGTI = "/System/Library/Fonts/Supplemental/Songti.ttc"
AVENIR = "/System/Library/Fonts/Avenir Next.ttc"


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3 - 2 * t)


def render_preview():
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    img = np.zeros((H, W, 3), np.float32)
    img[:, :] = np.array(BG, np.float32) / 255.0

    dx, dy = xx - CX, yy - CY
    d = np.sqrt(dx * dx + dy * dy)

    # 1) 釉晕：绕滴的极淡暖光（加色）
    glow = np.exp(-(d / 320.0) ** 2) * 0.22
    img += glow[..., None] * (np.array(CINNABAR, np.float32) / 255.0)

    # 2) 青瓷釉纹
    cel = np.array(CELADON, np.float32) / 255.0
    for r, a, w in RINGS:
        m = np.clip(1.0 - np.abs(d - r) / w, 0.0, 1.0)
        m = m * m * (3 - 2 * m) * a
        img = img * (1 - m[..., None]) + cel * m[..., None]

    # 3) 朱砂釉滴
    mask = np.clip(1.0 - (d - (R_DROP - 1.2)) / 1.6, 0.0, 1.0)
    t = np.clip(d / R_DROP, 0.0, 1.0)
    hi = np.array(DROP_HI, np.float32) / 255.0
    mid = np.array(DROP_MID, np.float32) / 255.0
    edge = np.array(DROP_EDGE, np.float32) / 255.0
    deep = np.array(DROP_DEEP, np.float32) / 255.0
    col = edge.copy()
    s1 = smoothstep(0.55, 1.0, t)[..., None]
    col = mid * (1 - s1) + edge * s1
    s0 = smoothstep(0.0, 0.62, t)[..., None]
    col = hi * (1 - s0) + col * s0
    s2 = smoothstep(0.86, 1.0, t)[..., None]
    col = col * (1 - s2) + deep * s2
    # 高光点（偏左上）
    hx, hy = CX - 14, CY - 17
    hd = np.sqrt((xx - hx) ** 2 + (yy - hy) ** 2)
    spec = np.exp(-(hd / 11.0) ** 2) * 0.72
    col = col * (1 - spec[..., None]) + np.ones(3, np.float32) * spec[..., None]
    img = img * (1 - mask[..., None]) + col * mask[..., None]

    out = Image.fromarray(np.clip(img * 255 + 0.5, 0, 255).astype(np.uint8))

    # 4) 文字（FreeType 抗锯齿，直接叠 alpha）
    def draw_tracked(text, font_path, index, size, track, cy, color, alpha=1.0):
        font = ImageFont.truetype(font_path, size, index=index)
        widths = []
        for ch in text:
            bb = font.getbbox(ch)
            widths.append(bb[2] - bb[0])
        total = sum(widths) + track * (len(text) - 1)
        x = (W - total) / 2.0
        # 以整行的可见包围盒垂直居中
        top = min(font.getbbox(ch)[1] for ch in text)
        bot = max(font.getbbox(ch)[3] for ch in text)
        y = cy - (top + bot) / 2.0
        layer = Image.new("LA", (W, H), (0, 0))
        ld = ImageDraw.Draw(layer)
        for ch, wd in zip(text, widths):
            bb = font.getbbox(ch)
            ld.text((x - bb[0], y), ch, font=font, fill=(255, int(255 * alpha)))
            x += wd + track
        l_rgb = Image.new("RGB", (W, H), color)
        out.paste(l_rgb, (0, 0), layer.getchannel("A"))
        return total

    draw_tracked("闻瓷", SONGTI, 0, TITLE_SIZE, TITLE_TRACK, TITLE_CENTER_Y, TEXT)
    draw_tracked("wemAOS", AVENIR, 5, WORD_SIZE, WORD_TRACK, WORD_CENTER_Y, SUB, 0.92)

    # 5) 朱砂细线（圆头）
    ss = 4
    line_layer = Image.new("L", (W * ss, H * ss), 0)
    ld = ImageDraw.Draw(line_layer)
    x0, x1 = (W - LINE_W) / 2.0, (W + LINE_W) / 2.0
    ld.rounded_rectangle(
        [x0 * ss, (LINE_Y - LINE_H / 2) * ss, x1 * ss, (LINE_Y + LINE_H / 2) * ss],
        radius=LINE_H / 2 * ss, fill=255,
    )
    line_layer = line_layer.resize((W, H), Image.LANCZOS)
    out.paste(Image.new("RGB", (W, H), LINE), (0, 0), line_layer.getchannel("L"))

    os.makedirs(os.path.join(HERE, "preview"), exist_ok=True)
    p = os.path.join(HERE, "preview", "wem-boot-dark.png")
    out.save(p)
    out.resize((W // 4, H // 4), Image.LANCZOS).save(
        os.path.join(HERE, "preview", "wem-boot-dark-quarter.png"))
    print("preview ->", p)
    return out


def glyph_alpha(text, font_path, index, size, track=0):
    """把一行字渲染成紧贴包围盒的 8-bit alpha 位图 (bytes, w, h)。"""
    font = ImageFont.truetype(font_path, size, index=index)
    widths, bbs = [], []
    for ch in text:
        bb = font.getbbox(ch)
        bbs.append(bb)
        widths.append(bb[2] - bb[0])
    total = sum(widths) + track * (len(text) - 1)
    top = min(b[1] for b in bbs)
    bot = max(b[3] for b in bbs)
    w, h = total, bot - top
    img = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(img)
    x = 0
    for ch, bb, wd in zip(text, bbs, widths):
        d.text((x - bb[0], -top), ch, font=font, fill=255)
        x += wd + track
    return img.tobytes(), w, h


def emit_c_array(name, data):
    lines = [f"static const unsigned char {name}[] = {{"]
    for i in range(0, len(data), 24):
        lines.append("  " + ",".join(str(b) for b in data[i:i + 24]) + ",")
    lines.append("};")
    return "\n".join(lines)


def write_glyphs():
    parts = ["/* 由 splash/gen_splash.py 生成：闻 / 瓷 / wemAOS 的 8-bit alpha 位图 */",
             "#ifndef WEM_GLYPHS_H", "#define WEM_GLYPHS_H", ""]
    for name, text, path, idx, size, track in [
        ("glyph_wen", "闻", SONGTI, 0, TITLE_SIZE, 0),
        ("glyph_ci", "瓷", SONGTI, 0, TITLE_SIZE, 0),
        ("glyph_word", "wemAOS", AVENIR, 5, WORD_SIZE, WORD_TRACK),
    ]:
        data, w, h = glyph_alpha(text, path, idx, size, track)
        parts.append(f"#define {name.upper()}_W {w}")
        parts.append(f"#define {name.upper()}_H {h}")
        parts.append(emit_c_array(name, data))
        parts.append("")
        print(f"{name}: {w}x{h} ({len(data)} bytes)")
    parts.append("#endif")
    out = os.path.join(HERE, "glyphs.h")
    open(out, "w").write("\n".join(parts) + "\n")
    print("glyphs ->", out)


if __name__ == "__main__":
    render_preview()
    write_glyphs()
