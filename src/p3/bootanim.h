/* p3/bootanim.h — wemAOS P3.2 开机动画（DRM 双缓冲自绘）
 *
 * 纯 canvas 原语 + 4-bit 水墨 logo 蒙版，不依赖安卓 bootanimation.zip、不读任何分区。
 * 时间轴 0..BOOTANIM_MS 毫秒：
 *   0.00–0.30s  一滴暖橙“釉滴”从上方落入画面中心，落点泛光
 *   0.30–1.40s  三圈涟漪自落点扩散；水墨 wemAOS 字标自虚到实、略微收拢浮现
 *   0.75–1.25s  字标下方橙色细线自中点向两侧展开
 *   0.90–1.35s  副标题「闻瓷系统 · 正在唤醒系统」淡入；底部细轨上一段暖光游走
 *   2.04–2.40s  整体淡出到背景色，交给外壳首帧
 * 需要在此之前已包含 canvas.c 与 art_assets.h（g_art_logo / ART_LOGO_W / ART_LOGO_H）。
 */
#ifndef P3_BOOTANIM_H
#define P3_BOOTANIM_H

#define BOOTANIM_MS 2400

static float ba_clamp(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
/* 0..1 进度（从 t0 起 dur 毫秒） */
static float ba_prog(u32 t, u32 t0, u32 dur) {
  if (t <= t0) return 0.0f;
  float p = (float)(t - t0) / (float)dur;
  return p > 1.0f ? 1.0f : p;
}
static float ba_ease_out(float x) {
  float r = 1.0f - x;
  return 1.0f - r * r * r;
}
static float ba_ease_in(float x) { return x * x; }
static u32 ba_alpha(u32 color, float k) {
  if (k <= 0.0f) return color & 0x00FFFFFFu;
  if (k >= 1.0f) return color;
  u32 a = (color >> 24) & 255u;
  a = (u32)((float)a * k + 0.5f);
  return (color & 0x00FFFFFFu) | (a << 24);
}

static void bootanim_draw(u32 t) {
  const u32 BG = 0xFF0A0B0F;
  const u32 PAPER = 0xFFF3EFE4;
  const u32 ACCENT = 0xFFE1552A;
  const int BA_CX = 540;
  const int BA_CY = 1010;

  cv_clear(BG);
  if (t > BOOTANIM_MS) t = BOOTANIM_MS;

  float pin = ba_ease_out(ba_prog(t, 0, 520));          /* 入场 */
  float pout = 1.0f - ba_prog(t, BOOTANIM_MS - 360, 360); /* 退场 1→0 */
  float vis = pin * pout;

  /* 背景柔光：与启动器同款暖橙 + 青绿，随入场/退场呼吸 */
  cv_glow(880.0f, 470.0f, 660.0f, ba_alpha(0x30E1552A, vis), 0.55f);
  cv_glow(170.0f, 1660.0f, 660.0f, ba_alpha(0x243FB6A8, vis), 0.50f);

  /* 釉滴下落：0–300ms 从上方落到中心（y: BA_CY-240 → BA_CY），加速下落 */
  if (t < 300) {
    float q = ba_ease_in(ba_clamp((float)t / 300.0f, 0.0f, 1.0f));
    float dy = (float)BA_CY - 240.0f + 240.0f * q;
    float tail = 26.0f + 60.0f * q;
    cv_glow((float)BA_CX, dy, 46.0f, 0x66E1552A, 0.7f);
    cv_line((float)BA_CX, dy - tail, (float)BA_CX, dy, 3.0f, ba_alpha(ACCENT, 0.55f));
    cv_circle((float)BA_CX, dy, 7.0f, ACCENT);
    cv_circle((float)BA_CX - 2.0f, dy - 2.0f, 2.0f, 0xE6FFFFFF);
  }

  /* 落点泛光：300–760ms */
  if (t >= 300 && t < 780) {
    float q = (float)(t - 300) / 480.0f;
    float e = 1.0f - q;
    cv_glow((float)BA_CX, (float)BA_CY, 120.0f + 140.0f * q, ba_alpha(0x88E1552A, e * e), 0.8f);
  }

  /* 涟漪：三圈，从落点 (300ms) 起每隔 230ms 一圈，每圈 1000ms */
  for (int i = 0; i < 3; i++) {
    u32 st = 300u + (u32)i * 230u;
    if (t <= st) continue;
    float q = (float)(t - st) / 1000.0f;
    if (q >= 1.0f) continue;
    float r = 54.0f + 330.0f * ba_ease_out(q);
    float e = 1.0f - q;
    float k = e * e * pout;
    float th = 3.0f - 1.6f * q;
    cv_ring((float)BA_CX, (float)BA_CY, r, th, ba_alpha(0xFFCFC5AE, 0.62f * k));
    cv_ring((float)BA_CX, (float)BA_CY, r * 0.86f, th * 0.6f, ba_alpha(ACCENT, 0.34f * k));
  }

  /* 中心落点残留的暖核（落点后出现，渐隐） */
  if (t >= 300) {
    float q = ba_prog(t, 300, 700);
    if (q < 1.0f) {
      float e = (1.0f - q) * pout;
      cv_circle((float)BA_CX, (float)BA_CY, 9.0f * e + 2.0f, ba_alpha(ACCENT, e));
    }
  }

  /* 水墨字标：260ms 起 760ms 淡入 + 轻微收拢（缩放 1.08 → 1.00） */
  {
    float lp = ba_ease_out(ba_prog(t, 260, 760));
    int lw = 540 + (int)((1.0f - lp) * 44.0f);
    int lh = lw * ART_LOGO_H / ART_LOGO_W;
    int lx = BA_CX - lw / 2;
    int ly = BA_CY - lh / 2 + (int)((1.0f - lp) * 10.0f);
    int op = (int)(lp * 255.0f * pout + 0.5f);
    if (op > 0) cv_mask_draw(lx, ly, lw, lh, g_art_logo, ART_LOGO_W, ART_LOGO_H, PAPER, op);
  }

  /* 字标下方橙色细线：自中点向两侧展开 */
  {
    float q = ba_ease_out(ba_prog(t, 760, 460));
    if (q > 0.0f) {
      float half = 150.0f * q;
      float ly = (float)BA_CY + 106.0f;
      cv_line((float)BA_CX - half, ly, (float)BA_CX + half, ly, 3.0f, ba_alpha(ACCENT, pout));
      cv_circle((float)BA_CX, ly, 4.0f, ba_alpha(0xFFFFD9A8, pout));
    }
  }

  /* 副标题：900ms 起淡入 */
  {
    float q = ba_ease_out(ba_prog(t, 900, 420));
    if (q > 0.0f) {
      const char *tag = "闻瓷系统 · 正在唤醒系统";
      u32 tl = 0;
      while (tag[tl]) tl++;
      int tw = cv_text_width(tag, tl, 16);
      cv_text(BA_CX - tw / 2, BA_CY + 140, tag, tl, 16, ba_alpha(0xFFB8B1A3, q * pout));
    }
  }

  /* 底部游走暖光：500ms 起沿细轨往返（线性往返，尾端柔光） */
  {
    float q = ba_prog(t, 500, 1200);
    if (q > 0.0f && q < 1.0f) {
      float k = pout * ba_clamp(q / 0.15f, 0.0f, 1.0f) * ba_clamp((1.0f - q) / 0.15f, 0.0f, 1.0f);
      float x0 = 390.0f, x1 = 690.0f, wd = 74.0f;
      /* 往返：0→1→0 */
      float u = q < 0.5f ? q * 2.0f : (1.0f - q) * 2.0f;
      float pos = x0 + (x1 - x0 - wd) * u;
      cv_round_rect(x0, 1926.0f, x1 - x0, 6.0f, 3.0f, ba_alpha(0xFF23262E, k));
      cv_round_rect(pos, 1926.0f, wd, 6.0f, 3.0f, ba_alpha(ACCENT, k));
      cv_glow(pos + wd * 0.5f, 1929.0f, 46.0f, ba_alpha(0x66E1552A, k), 0.7f);
    }
  }

  /* 页脚小字 */
  {
    float q = ba_ease_out(ba_prog(t, 1050, 420));
    if (q > 0.0f) {
      const char *ft = "wemAOS · Linux Phone";
      u32 fl = 0;
      while (ft[fl]) fl++;
      int fw = cv_text_width(ft, fl, 16);
      cv_text(BA_CX - fw / 2, 2024, ft, fl, 16, ba_alpha(0xFF625E58, q * pout));
    }
  }
}

#endif /* P3_BOOTANIM_H */
