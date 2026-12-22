/* wemAOS P0 · 墨底开机画面「一点成器」
 * 无 libc、无 Android、纯 Linux syscall 的静态 init 程序（initramfs 的 /init）。
 * 流程：挂 devtmpfs → 找 DRM 卡 → KMS 提交一帧自绘的瓷光开机画面；
 *       找不到 DRM 就退回 fbdev；再不行就靠通知灯闪三下报错。
 * 编译出两个用途：
 *   默认    : /init（真机运行）
 *   -DPREVIEW : 把同一份绘制逻辑渲染成 PPM 文件，用于和设计稿逐像素比对
 */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef long i64;
typedef signed int i32;

#include "glyphs.h"

/* ------------------------------------------------------------------ syscall */
static inline long sc6(long n, long a, long b, long c, long d, long e, long f) {
  register long x8 __asm__("x8") = n;
  register long x0 __asm__("x0") = a;
  register long x1 __asm__("x1") = b;
  register long x2 __asm__("x2") = c;
  register long x3 __asm__("x3") = d;
  register long x4 __asm__("x4") = e;
  register long x5 __asm__("x5") = f;
  __asm__ __volatile__("svc #0"
                       : "+r"(x0)
                       : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                       : "memory", "cc");
  return x0;
}
static inline long sc3(long n, long a, long b, long c) { return sc6(n, a, b, c, 0, 0, 0); }
static inline long sc4(long n, long a, long b, long c, long d) { return sc6(n, a, b, c, d, 0, 0); }
static inline long sc1(long n, long a) { return sc6(n, a, 0, 0, 0, 0, 0); }

#define SYS_openat 56
#define SYS_close 57
#define SYS_write 64
#define SYS_read 63
#define SYS_ioctl 29
#define SYS_nanosleep 101
#define SYS_mount 40
#define SYS_mmap 222
#define SYS_munmap 215
#define SYS_mkdirat 34
#define SYS_pread64 67
#define SYS_fsync 82
#define SYS_getdents64 61

#define AT_FDCWD (-100)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CLOEXEC 02000000
#define O_CREAT 0100
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1

static long x_open(const char *p, int flags) {
  return sc6(SYS_openat, AT_FDCWD, (long)p, flags | O_CLOEXEC, 0644, 0, 0);
}
static long x_close(long fd) { return sc1(SYS_close, fd); }
static long x_write(long fd, const void *buf, long n) { return sc3(SYS_write, fd, (long)buf, n); }
static long x_read(long fd, void *buf, long n) { return sc3(SYS_read, fd, (long)buf, n); }
static long x_pread(long fd, void *buf, long n, long off) { return sc4(SYS_pread64, fd, (long)buf, n, off); }
static long x_ioctl(long fd, long req, void *arg) { return sc3(SYS_ioctl, fd, req, (long)arg); }
static long x_mount(const char *src, const char *tgt, const char *fs, long flags, const void *data) {
  return sc6(SYS_mount, (long)src, (long)tgt, (long)fs, flags, (long)data, 0);
}
static void *x_mmap(long len, long prot, long flags, long fd, long off) {
  return (void *)sc6(SYS_mmap, 0, len, prot, flags, fd, off);
}

struct timespec64 {
  i64 sec;
  i64 nsec;
};
static void sleep_ms(int ms) {
  struct timespec64 ts;
  ts.sec = ms / 1000;
  ts.nsec = (long)(ms % 1000) * 1000000L;
  sc6(SYS_nanosleep, (long)&ts, 0, 0, 0, 0, 0);
}

/* 编译器可能内建 memset/memcpy */
void *memset(void *d, int c, unsigned long n) {
  u8 *p = (u8 *)d;
  while (n--) *p++ = (u8)c;
  return d;
}
void *memcpy(void *d, const void *s, unsigned long n) {
  u8 *a = (u8 *)d;
  const u8 *b = (const u8 *)s;
  while (n--) *a++ = *b++;
  return d;
}
static unsigned long slen(const char *s) {
  unsigned long n = 0;
  while (s[n]) n++;
  return n;
}

/* ------------------------------------------------------------------ 调试件：记录每一步到缓冲区 */
static char dbg[64 * 1024];
static u32 dbg_len;
static void dput(const char *s) { while (*s && dbg_len < sizeof(dbg) - 8) dbg[dbg_len++] = *s++; }
static void dstr(const char *s) { dput(s); }
static void dnum(long v) {
  char b[24];
  int n = 0;
  unsigned long u;
  if (v < 0) { dput("-"); u = (unsigned long)(-v); } else u = (unsigned long)v;
  if (u == 0) { dput("0"); return; }
  while (u && n < 20) { b[n++] = (char)('0' + (u % 10)); u /= 10; }
  char o[24]; int k = 0;
  while (n) o[k++] = b[--n];
  o[k] = 0;
  dput(o);
}
static void dhex(u32 v) {
  char b[11];
  b[0] = '0'; b[1] = 'x';
  for (int i = 0; i < 8; i++) {
    u32 d = (v >> (28 - i * 4)) & 0xf;
    b[2 + i] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
  }
  b[10] = 0;
  dput(b);
}
static void dkv(const char *k, long v) { dstr(k); dstr("="); dnum(v); dstr("\n"); }
static void dname(const char *p, int maxlen) {
  for (int i = 0; i < maxlen && p[i]; i++) {
    char c = p[i];
    if (c < 32 || c > 126) c = '?';
    char t[2]; t[0] = c; t[1] = 0;
    dput(t);
  }
}
static void dlist(const char *path) {
  dstr("ls "); dstr(path); dstr(": ");
  long fd = x_open(path, O_RDONLY);
  if (fd < 0) { dstr("[err "); dnum(fd); dstr("]\n"); return; }
  static u8 dbuf[2048];
  for (;;) {
    long n = sc3(SYS_getdents64, fd, (long)dbuf, sizeof(dbuf));
    if (n <= 0) break;
    long pos = 0;
    while (pos < n) {
      u16 rl = *(u16 *)(dbuf + pos + 16);
      char *name = (char *)(dbuf + pos + 19);
      if (rl < 19) break;
      dstr(name); dstr(" ");
      pos += rl;
    }
  }
  x_close(fd);
  dstr("\n");
}

/* ------------------------------------------------------------------ 日志/LED */
static long kmsg_fd = -1;
static void log_str(const char *s) {
  if (kmsg_fd < 0) kmsg_fd = x_open("/dev/kmsg", O_WRONLY);
  if (kmsg_fd >= 0) x_write(kmsg_fd, s, (long)slen(s));
}
static void log_kv(const char *k, const char *v) {
  char buf[160];
  int i = 0;
  while (*k && i < 140) buf[i++] = *k++;
  if (i < 150) buf[i++] = ' ';
  while (*v && i < 158) buf[i++] = *v++;
  buf[i++] = '\n';
  buf[i] = 0;
  log_str(buf);
}

static int write_file_str(const char *path, const char *val) {
  long fd = x_open(path, O_WRONLY);
  if (fd < 0) return -1;
  x_write(fd, val, (long)slen(val));
  x_close(fd);
  return 0;
}

static const char *LED_CANDIDATES[] = {
    "/sys/class/leds/white/brightness",
    "/sys/class/leds/led:white/brightness",
    "/sys/class/leds/white:indicator/brightness",
    "/sys/class/leds/status/brightness",
    "/sys/class/leds/red/brightness",
    "/sys/class/leds/green/brightness",
    "/sys/class/leds/blue/brightness",
};
static const char *find_led(void) {
  for (unsigned i = 0; i < sizeof(LED_CANDIDATES) / sizeof(LED_CANDIDATES[0]); i++) {
    long fd = x_open(LED_CANDIDATES[i], O_WRONLY);
    if (fd >= 0) {
      x_close(fd);
      return LED_CANDIDATES[i];
    }
  }
  return 0;
}
static void led_blink(const char *led, int times) {
  if (!led) return;
  for (int i = 0; i < times; i++) {
    write_file_str(led, "255");
    sleep_ms(110);
    write_file_str(led, "0");
    sleep_ms(110);
  }
}
static void led_steady(const char *led, const char *val) {
  if (led) write_file_str(led, val);
}

/* 背光兜底：面板驱动没开背光时，尽量把背光拉到最亮 */
static const char *BL_CANDIDATES[] = {
    "/sys/class/backlight/panel0-backlight",
    "/sys/class/backlight/lcd-backlight",
    "/sys/class/backlight/gpio-backlight",
};
static void backlight_on(void) {
  char path[160];
  char val[16];
  for (unsigned i = 0; i < sizeof(BL_CANDIDATES) / sizeof(BL_CANDIDATES[0]); i++) {
    int n = 0;
    const char *base = BL_CANDIDATES[i];
    while (base[n] && n < 100) { path[n] = base[n]; n++; }
    /* 读 max_brightness */
    const char *suf = "/max_brightness";
    int m = n, j = 0;
    while (suf[j] && m < 150) path[m++] = suf[j++];
    path[m] = 0;
    long fd = x_open(path, O_RDONLY);
    if (fd >= 0) {
      char buf[24];
      long r = x_read(fd, buf, sizeof(buf) - 1);
      x_close(fd);
      if (r > 0) {
        int L = (int)r;
        while (L > 0 && (buf[L - 1] == '\n' || buf[L - 1] == ' ')) L--;
        buf[L] = 0;
        if (L > 0) {
          for (int k = 0; k < L; k++) val[k] = buf[k];
          val[L] = 0;
          /* 写 brightness */
          m = n;
          suf = "/brightness";
          j = 0;
          while (suf[j] && m < 150) path[m++] = suf[j++];
          path[m] = 0;
          if (write_file_str(path, val) == 0) return;
          /* 回退常见值 */
          write_file_str(path, "2047");
          return;
        }
      }
    }
  }
}

/* ------------------------------------------------------------------ 色板 */
/* 以下都是 0..1 浮点（与 gen_splash.py 的令牌完全一致） */
#define C_BG_R 0.0f
#define C_BG_G 0.0f
#define C_BG_B 0.0f

#define C_CIN_R 0.7608f
#define C_CIN_G 0.2902f
#define C_CIN_B 0.1804f

#define C_CEL_R 0.5255f
#define C_CEL_G 0.6784f
#define C_CEL_B 0.6118f

#define C_HI_R 1.0000f
#define C_HI_G 0.6588f
#define C_HI_B 0.5098f

#define C_MID_R 0.8627f
#define C_MID_G 0.3373f
#define C_MID_B 0.2000f

#define C_EDGE_R 0.5569f
#define C_EDGE_G 0.1686f
#define C_EDGE_B 0.0863f

#define C_DEEP_R 0.3333f
#define C_DEEP_G 0.0784f
#define C_DEEP_B 0.0353f

#define C_TEXT_R 0.9569f
#define C_TEXT_G 0.9373f
#define C_TEXT_B 0.8980f

#define C_SUB_R 0.5882f
#define C_SUB_G 0.5647f
#define C_SUB_B 0.5176f

#define C_LINE_R 0.8510f
#define C_LINE_G 0.3333f
#define C_LINE_B 0.2000f

/* ------------------------------------------------------------------ 数学 */
static inline float fsqrtf(float x) {
  float r;
  __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x));
  return r;
}
static inline float fabsf_(float x) { return x < 0 ? -x : x; }
static inline float fminf_(float a, float b) { return a < b ? a : b; }
static inline float fmaxf_(float a, float b) { return a > b ? a : b; }
static inline float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static inline float smoothstepf(float e0, float e1, float x) {
  float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}
/* e^x，x<=0（开机画面里只用负指数） */
static float expf_neg(float x) {
  if (x < -60.0f) return 0.0f;
  float y = x * 1.44269504f;
  int k = (int)y;
  if ((float)k > y) k--;
  float f = y - (float)k;
  float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f +
            f * (0.00961813f + f * 0.00133336f))));
  union { float fv; u32 uv; } s;
  s.uv = (u32)(k + 127) << 23;
  return p * s.fv;
}

/* ------------------------------------------------------------------ 布局 */
#define LW 1080.0f
#define LH 2160.0f
#define CX 540.0f
#define CY 952.0f
#define R_DROP 46.0f

#define TITLE_CY 1218.0f
#define TITLE_GAP 28.0f
#define WORD_CY 1368.0f
#define LINE_Y 1452.0f
#define LINE_W 168.0f
#define LINE_H 2.4f

static const float RING_R[3] = {96.0f, 150.0f, 218.0f};
static const float RING_A[3] = {0.46f, 0.26f, 0.13f};
static const float RING_WD[3] = {2.2f, 1.7f, 1.4f};

static inline float rgb_to_f(u8 v) { return (float)v * (1.0f / 255.0f); }

/* 把 u8 alpha 位图叠到浮点画布上（px/py 为逻辑坐标） */
static void blend_glyph_f(float *cr, float *cg, float *cb, int W, int H,
                          const u8 *g, int gw, int gh, int gx, int gy,
                          float r, float gg, float b, float alpha) {
  /* 在逻辑坐标逐像素栅格化：遍历逻辑像素（含 AA 仅来自字形自身） */
  for (int y = 0; y < gh; y++) {
    for (int x = 0; x < gw; x++) {
      u8 a8 = g[y * gw + x];
      if (!a8) continue;
      float a = rgb_to_f(a8) * alpha;
      int px = gx + x;
      int py = gy + y;
      /* 逻辑坐标 -> 物理坐标（1:1 或缩放） */
      if (W == 1080 && H == 2160) {
        float *pr = &cr[py * W + px];
        float *pg = &cg[py * W + px];
        float *pb = &cb[py * W + px];
        *pr = *pr * (1 - a) + r * a;
        *pg = *pg * (1 - a) + gg * a;
        *pb = *pb * (1 - a) + b * a;
      } else {
        float sx = LW / (float)W, sy = LH / (float)H;
        int x0 = (int)(px / sx), x1 = (int)((px + 1) / sx) + 1;
        int y0 = (int)(py / sy), y1 = (int)((py + 1) / sy) + 1;
        for (int qy = y0; qy <= y1 && qy < H; qy++)
          for (int qx = x0; qx <= x1 && qx < W; qx++) {
            float *pr = &cr[qy * W + qx];
            float *pg = &cg[qy * W + qx];
            float *pb = &cb[qy * W + qx];
            *pr = *pr * (1 - a) + r * a;
            *pg = *pg * (1 - a) + gg * a;
            *pb = *pb * (1 - a) + b * a;
          }
      }
    }
  }
}

/* 渲染整帧到 XRGB8888 缓冲。pitch_px 为每行像素数。 */
static void render_frame(u32 *fb, int W, int H, int pitch_px) {
  float sx = LW / (float)W, sy = LH / (float)H;

  /* 第一遍：底色 / 光晕 / 釉纹 / 釉滴，直接写进 fb（浮点） */
  static float cr[1080 * 2160], cg[1080 * 2160], cb[1080 * 2160];
  /* 若物理分辨率超过 1080x2160，退化为直接分块写：这里只支持 <=1080x2160 */
  if (W > 1080) W = 1080;
  if (H > 2160) H = 2160;

  int idx = 0;
  for (int y = 0; y < H; y++) {
    float ly = ((float)y + 0.5f) * sy;
    float dy = ly - CY;
    for (int x = 0; x < W; x++, idx++) {
      float lx = ((float)x + 0.5f) * sx;
      float dx = lx - CX;
      float d = fsqrtf(dx * dx + dy * dy);

      float r = 0.0f, g = 0.0f, b = 0.0f;

      float glow = expf_neg(-(d * d) / (320.0f * 320.0f)) * 0.22f;
      r += glow * C_CIN_R;
      g += glow * C_CIN_G;
      b += glow * C_CIN_B;

      for (int k = 0; k < 3; k++) {
        float m = 1.0f - fabsf_(d - RING_R[k]) / RING_WD[k];
        m = clampf(m, 0.0f, 1.0f);
        m = m * m * (3.0f - 2.0f * m) * RING_A[k];
        if (m > 0.0f) {
          r = r * (1 - m) + C_CEL_R * m;
          g = g * (1 - m) + C_CEL_G * m;
          b = b * (1 - m) + C_CEL_B * m;
        }
      }

      float mask = clampf(1.0f - (d - (R_DROP - 1.2f)) / 1.6f, 0.0f, 1.0f);
      if (mask > 0.0f) {
        float t = clampf(d / R_DROP, 0.0f, 1.0f);
        float s1 = smoothstepf(0.55f, 1.0f, t);
        float dr = lerpf(C_MID_R, C_EDGE_R, s1);
        float dg = lerpf(C_MID_G, C_EDGE_G, s1);
        float db = lerpf(C_MID_B, C_EDGE_B, s1);
        float s0 = smoothstepf(0.0f, 0.62f, t);
        dr = lerpf(C_HI_R, dr, s0);
        dg = lerpf(C_HI_G, dg, s0);
        db = lerpf(C_HI_B, db, s0);
        float s2 = smoothstepf(0.86f, 1.0f, t);
        dr = lerpf(dr, C_DEEP_R, s2);
        dg = lerpf(dg, C_DEEP_G, s2);
        db = lerpf(db, C_DEEP_B, s2);
        float hx = lx - (CX - 14.0f), hy = ly - (CY - 17.0f);
        float hd = fsqrtf(hx * hx + hy * hy);
        float spec = expf_neg(-(hd * hd) / (11.0f * 11.0f)) * 0.72f;
        dr = dr * (1 - spec) + spec;
        dg = dg * (1 - spec) + spec;
        db = db * (1 - spec) + spec;
        r = r * (1 - mask) + dr * mask;
        g = g * (1 - mask) + dg * mask;
        b = b * (1 - mask) + db * mask;
      }

      cr[idx] = r;
      cg[idx] = g;
      cb[idx] = b;
    }
  }

  /* 第二遍：文字 + 细线（同样在逻辑坐标里布置） */
  {
    int th = GLYPH_WEN_H > GLYPH_CI_H ? GLYPH_WEN_H : GLYPH_CI_H;
    int ty = (int)(TITLE_CY - (float)th * 0.5f + 0.5f);
    int total = GLYPH_WEN_W + (int)TITLE_GAP + GLYPH_CI_W;
    int tx = (int)((LW - (float)total) * 0.5f + 0.5f);
    blend_glyph_f(cr, cg, cb, W, H, glyph_wen, GLYPH_WEN_W, GLYPH_WEN_H, tx, ty,
                  C_TEXT_R, C_TEXT_G, C_TEXT_B, 1.0f);
    blend_glyph_f(cr, cg, cb, W, H, glyph_ci, GLYPH_CI_W, GLYPH_CI_H,
                  tx + GLYPH_WEN_W + (int)TITLE_GAP, ty,
                  C_TEXT_R, C_TEXT_G, C_TEXT_B, 1.0f);

    int wy = (int)(WORD_CY - (float)GLYPH_WORD_H * 0.5f + 0.5f);
    int wx = (int)((LW - (float)GLYPH_WORD_W) * 0.5f + 0.5f);
    blend_glyph_f(cr, cg, cb, W, H, glyph_word, GLYPH_WORD_W, GLYPH_WORD_H, wx, wy,
                  C_SUB_R, C_SUB_G, C_SUB_B, 0.92f);

    /* 圆头细线：胶囊 SDF */
    float lx0 = (LW - LINE_W) * 0.5f + LINE_H * 0.5f;
    float lx1 = (LW + LINE_W) * 0.5f - LINE_H * 0.5f;
    float rad = LINE_H * 0.5f;
    int py0 = (int)(LINE_Y - rad - 3.0f), py1 = (int)(LINE_Y + rad + 3.0f);
    int px0 = (int)(lx0 - rad - 3.0f), px1 = (int)(lx1 + rad + 3.0f);
    for (int py = py0; py <= py1; py++) {
      for (int px = px0; px <= px1; px++) {
        if (px < 0 || py < 0 || px >= W || py >= H) continue;
        float lx = ((float)px + 0.5f) * sx;
        float ly = ((float)py + 0.5f) * sy;
        /* 到线段 (lx0..lx1, LINE_Y) 的距离，减去半径 → 胶囊 SDF */
        float qx = lx < lx0 ? lx0 - lx : (lx > lx1 ? lx - lx1 : 0.0f);
        float qy = ly - LINE_Y;
        float dist = fsqrtf(qx * qx + qy * qy) - (rad - 0.0f);
        /* 逻辑像素尺寸映射到物理距离 */
        float pxsz = 0.5f * (sx + sy);
        float a = clampf(0.5f - dist / pxsz, 0.0f, 1.0f);
        if (a > 0.0f) {
          int i2 = py * W + px;
          cr[i2] = cr[i2] * (1 - a) + C_LINE_R * a;
          cg[i2] = cg[i2] * (1 - a) + C_LINE_G * a;
          cb[i2] = cb[i2] * (1 - a) + C_LINE_B * a;
        }
      }
    }
  }

  /* 第三遍：转 8-bit 写进 XRGB8888 帧缓冲 */
  for (int y = 0; y < H; y++) {
    u32 *row = fb + (unsigned long)y * (unsigned long)pitch_px;
    int base = y * W;
    for (int x = 0; x < W; x++) {
      float r = cr[base + x], g = cg[base + x], b = cb[base + x];
      r = clampf(r, 0.0f, 1.0f);
      g = clampf(g, 0.0f, 1.0f);
      b = clampf(b, 0.0f, 1.0f);
      u32 R = (u32)(r * 255.0f + 0.5f);
      u32 G = (u32)(g * 255.0f + 0.5f);
      u32 B = (u32)(b * 255.0f + 0.5f);
      row[x] = 0xFF000000u | (R << 16) | (G << 8) | B;
    }
  }
}

/* ------------------------------------------------------------------ DRM 最小实现 */
#define WEM_IOC(dir, type, nr, size) \
  ((((u32)(dir)) << 30) | (((u32)(type)) << 8) | ((u32)(nr)) | (((u32)(size)) << 16))
#define DRM_IOCTL_SET_MASTER WEM_IOC(0, 'd', 0x1e, 0)

#define DRM_MODE_CONNECTED 1
#define DRM_MODE_TYPE_PREFERRED (1 << 3)
#define DRM_FORMAT_XRGB8888 0x34325258u

/* 注意：aarch64 默认 64-bit 对齐，下面结构与内核 UAPI 一致 */
struct drm_mode_card_res {
  u64 fb_id_ptr;
  u64 crtc_id_ptr;
  u64 connector_id_ptr;
  u64 encoder_id_ptr;
  u32 count_fbs;
  u32 count_crtcs;
  u32 count_connectors;
  u32 count_encoders;
  u32 min_width, max_width, min_height, max_height;
};

struct drm_mode_modeinfo {
  u32 clock;
  u16 hdisplay, hsync_start, hsync_end, htotal, hskew;
  u16 vdisplay, vsync_start, vsync_end, vtotal, vscan;
  u32 vrefresh;
  u32 flags;
  u32 type;
  char name[32];
};

struct drm_mode_get_connector {
  /* Linux 4.9 UAPI: encoders_ptr, modes_ptr, props_ptr, prop_values_ptr */
  u64 encoders;
  u64 modes;
  u64 props;
  u64 prop_values;
  u32 count_modes;
  u32 count_props;
  u32 count_encoders;
  u32 encoder_id;
  u32 connector_id;
  u32 connector_type;
  u32 connector_type_id;
  u32 connection;
  u32 mm_width;
  u32 mm_height;
  u32 subpixel;
  u32 pad;
};

struct drm_mode_get_encoder {
  u32 encoder_id;
  u32 encoder_type;
  u32 crtc_id;
  u32 possible_crtcs;
  u32 possible_clones;
};

struct drm_mode_create_dumb {
  u32 height;
  u32 width;
  u32 bpp;
  u32 flags;
  u32 handle;
  u32 pitch;
  u64 size;
};

struct drm_mode_map_dumb {
  u32 handle;
  u32 pad;
  u64 offset;
};

struct drm_mode_fb_cmd2 {
  u32 fb_id;
  u32 width;
  u32 height;
  u32 pixel_format;
  u32 flags;
  u32 handles[4];
  u32 pitches[4];
  u32 offsets[4];
  u64 modifier[4];
};

struct drm_mode_crtc {
  u64 set_connectors_ptr;
  u32 count_connectors;
  u32 crtc_id;
  u32 fb_id;
  u32 x, y;
  u32 gamma_size;
  u32 mode_valid;
  struct drm_mode_modeinfo mode;
};

#define DRM_IOCTL_MODE_GETRESOURCES WEM_IOC(3, 'd', 0xA0, sizeof(struct drm_mode_card_res))
#define DRM_IOCTL_MODE_GETCRTC WEM_IOC(3, 'd', 0xA1, sizeof(struct drm_mode_crtc))
#define DRM_IOCTL_MODE_SETCRTC WEM_IOC(3, 'd', 0xA2, sizeof(struct drm_mode_crtc))
#define DRM_IOCTL_MODE_GETENCODER WEM_IOC(3, 'd', 0xA6, sizeof(struct drm_mode_get_encoder))
#define DRM_IOCTL_MODE_GETCONNECTOR WEM_IOC(3, 'd', 0xA7, sizeof(struct drm_mode_get_connector))
#define DRM_IOCTL_MODE_CREATE_DUMB WEM_IOC(3, 'd', 0xB2, sizeof(struct drm_mode_create_dumb))
#define DRM_IOCTL_MODE_MAP_DUMB WEM_IOC(3, 'd', 0xB3, sizeof(struct drm_mode_map_dumb))
#define DRM_IOCTL_MODE_ADDFB2 WEM_IOC(3, 'd', 0xB8, sizeof(struct drm_mode_fb_cmd2))

static u32 g_conn_ids[32];
static u32 g_enc_ids[32];
static u32 g_crtc_ids[32];
static struct drm_mode_modeinfo g_modes[32];

/* 返回 0 表示成功把一帧提交到屏幕 */
static int try_drm(const char **why) {
  long fd = -1;
  int tries = 0;
  for (int i = 0; i < 150 && fd < 0; i++) {
    fd = x_open("/dev/dri/card0", O_RDWR);
    tries = i + 1;
    if (fd < 0) sleep_ms(100);
  }
  dstr("open /dev/dri/card0 tries="); dnum(tries); dstr(" fd="); dnum(fd); dstr("\n");
  dlist("/dev/dri");
  dlist("/dev");
  if (fd < 0) { *why = "no /dev/dri/card0 after 15s"; return -1; }

  long r = x_ioctl(fd, DRM_IOCTL_SET_MASTER, 0);
  dkv("SET_MASTER", r);

  struct drm_mode_card_res res;
  memset(&res, 0, sizeof(res));
  r = x_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
  dstr("GETRESOURCES1 r="); dnum(r);
  dstr(" nc="); dnum(res.count_connectors);
  dstr(" ne="); dnum(res.count_encoders);
  dstr(" nr="); dnum(res.count_crtcs);
  dstr(" nfb="); dnum(res.count_fbs);
  dstr(" w="); dnum(res.min_width); dstr("-"); dnum(res.max_width);
  dstr(" h="); dnum(res.min_height); dstr("-"); dnum(res.max_height);
  dstr("\n");
  if (r < 0) { *why = "GETRESOURCES fail"; return -2; }
  u32 nc = res.count_connectors, ne = res.count_encoders, nr = res.count_crtcs;
  if (nc > 32) nc = 32;
  if (ne > 32) ne = 32;
  if (nr > 32) nr = 32;
  memset(&res, 0, sizeof(res));
  res.count_connectors = nc;
  res.count_encoders = ne;
  res.count_crtcs = nr;
  res.connector_id_ptr = (u64)g_conn_ids;
  res.encoder_id_ptr = (u64)g_enc_ids;
  res.crtc_id_ptr = (u64)g_crtc_ids;
  r = x_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
  dstr("GETRESOURCES2 r="); dnum(r);
  dstr(" crtcs="); for (u32 i = 0; i < nr; i++) { dnum((long)g_crtc_ids[i]); dstr(","); }
  dstr(" encs="); for (u32 i = 0; i < ne; i++) { dnum((long)g_enc_ids[i]); dstr(","); }
  dstr(" conns="); for (u32 i = 0; i < nc; i++) { dnum((long)g_conn_ids[i]); dstr(","); }
  dstr("\n");
  if (r < 0) { *why = "GETRESOURCES(ids) fail"; return -3; }

  /* 找已连接的 connector 与合适模式
   * 注意：本内核 (4.9) 的 drm_mode_get_connector 字段顺序是
   *   encoders_ptr, modes_ptr, props_ptr, prop_values_ptr, ...
   * 不是新版 UAPI 的 encoders/props/prop_values/modes。 */
  int chosen = -1;
  struct drm_mode_modeinfo mode;
  memset(&mode, 0, sizeof(mode));
  u32 chosen_conn = 0, chosen_enc = 0;
  for (u32 i = 0; i < nc; i++) {
    struct drm_mode_get_connector c;
    memset(&c, 0, sizeof(c));
    c.connector_id = g_conn_ids[i];
    r = x_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c);
    dstr("conn["); dnum((long)i); dstr("] id="); dnum((long)g_conn_ids[i]);
    dstr(" r1="); dnum(r);
    dstr(" conn="); dnum(c.connection);
    dstr(" nmodes="); dnum(c.count_modes);
    dstr(" nprops="); dnum(c.count_props);
    dstr(" nenc="); dnum(c.count_encoders);
    dstr(" encid="); dnum(c.encoder_id);
    dstr(" type="); dnum(c.connector_type);
    dstr("\n");
    if (r < 0) continue;
    if (c.connection != DRM_MODE_CONNECTED || c.count_modes == 0) continue;
    u32 n = c.count_modes > 32 ? 32 : c.count_modes;
    memset(g_modes, 0, sizeof(g_modes));
    memset(&c, 0, sizeof(c));
    c.connector_id = g_conn_ids[i];
    c.modes = (u64)g_modes;
    c.count_modes = n;
    r = x_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c);
    dstr("  modes r2="); dnum(r); dstr(" n="); dnum(c.count_modes);
    dstr(" encid="); dnum(c.encoder_id); dstr("\n");
    if (r < 0) continue;
    u32 got = c.count_modes > 32 ? 32 : c.count_modes;
    if (got == 0) continue;
    for (u32 m = 0; m < got; m++) {
      dstr("  mode["); dnum((long)m); dstr("] ");
      dnum(g_modes[m].hdisplay); dstr("x"); dnum(g_modes[m].vdisplay);
      dstr(" clk="); dnum(g_modes[m].clock);
      dstr(" vref="); dnum(g_modes[m].vrefresh);
      dstr(" flags="); dnum(g_modes[m].flags);
      dstr(" type="); dnum(g_modes[m].type);
      dstr(" name="); dname(g_modes[m].name, 32);
      dstr("\n");
    }
    int pick = -1;
    for (u32 m = 0; m < got; m++) {
      if ((g_modes[m].type & DRM_MODE_TYPE_PREFERRED) &&
          g_modes[m].hdisplay && g_modes[m].vdisplay) { pick = (int)m; break; }
    }
    for (u32 m = 0; m < got && pick < 0; m++) {
      if (g_modes[m].hdisplay == 1080 && g_modes[m].vdisplay == 2160) { pick = (int)m; break; }
    }
    for (u32 m = 0; m < got && pick < 0; m++) {
      if (g_modes[m].hdisplay && g_modes[m].vdisplay) { pick = (int)m; break; }
    }
    if (pick < 0) continue;
    chosen = pick;
    mode = g_modes[pick];
    chosen_conn = g_conn_ids[i];
    chosen_enc = c.encoder_id;
    break;
  }
  dstr("chosen="); dnum(chosen); dstr(" chosen_conn="); dnum((long)chosen_conn);
  dstr(" chosen_enc="); dnum((long)chosen_enc); dstr("\n");
  if (chosen < 0) { *why = "no connected connector with modes"; return -4; }

  /* 找 encoder 与 crtc */
  struct drm_mode_get_encoder enc;
  memset(&enc, 0, sizeof(enc));
  u32 crtc_id = 0;
  if (chosen_enc) {
    enc.encoder_id = chosen_enc;
    r = x_ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc);
    dstr("enc id="); dnum((long)chosen_enc); dstr(" r="); dnum(r);
    dstr(" crtc="); dnum((long)enc.crtc_id); dstr(" type="); dnum(enc.encoder_type);
    dstr(" poss="); dhex(enc.possible_crtcs); dstr("\n");
    if (r == 0 && enc.crtc_id) crtc_id = enc.crtc_id;
    if (r == 0 && !crtc_id) {
      for (u32 k = 0; k < nr; k++)
        if (enc.possible_crtcs & (1u << k)) { crtc_id = g_crtc_ids[k]; break; }
      dstr("crtc from poss="); dnum((long)crtc_id); dstr("\n");
    }
  }
  if (!crtc_id) {
    for (u32 i = 0; i < ne && !crtc_id; i++) {
      memset(&enc, 0, sizeof(enc));
      enc.encoder_id = g_enc_ids[i];
      r = x_ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc);
      dstr("enc["); dnum((long)i); dstr("] id="); dnum((long)g_enc_ids[i]);
      dstr(" r="); dnum(r); dstr(" crtc="); dnum((long)enc.crtc_id);
      dstr(" type="); dnum(enc.encoder_type);
      dstr(" poss="); dhex(enc.possible_crtcs); dstr("\n");
      if (r == 0 && enc.crtc_id) crtc_id = enc.crtc_id;
      if (r == 0 && !crtc_id) {
        for (u32 k = 0; k < nr; k++)
          if (enc.possible_crtcs & (1u << k)) { crtc_id = g_crtc_ids[k]; break; }
      }
    }
  }
  if (!crtc_id && nr > 0) crtc_id = g_crtc_ids[0];
  dstr("crtc_id="); dnum((long)crtc_id); dstr("\n");
  if (!crtc_id) { *why = "no crtc"; return -5; }

  u32 W = mode.hdisplay, H = mode.vdisplay;
  dstr("mode "); dnum(W); dstr("x"); dnum(H);
  dstr(" clk="); dnum(mode.clock); dstr(" vref="); dnum(mode.vrefresh); dstr("\n");
  if (W == 0 || H == 0) { *why = "zero mode"; return -5; }
  struct drm_mode_create_dumb dumb;
  memset(&dumb, 0, sizeof(dumb));
  dumb.height = H;
  dumb.width = W;
  dumb.bpp = 32;
  r = x_ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb);
  dstr("CREATE_DUMB r="); dnum(r); dstr(" handle="); dnum((long)dumb.handle);
  dstr(" pitch="); dnum((long)dumb.pitch); dstr(" size="); dnum((long)dumb.size); dstr("\n");
  if (r < 0) { *why = "CREATE_DUMB fail"; return -6; }

  struct drm_mode_map_dumb map;
  memset(&map, 0, sizeof(map));
  map.handle = dumb.handle;
  r = x_ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map);
  dstr("MAP_DUMB r="); dnum(r); dstr(" off="); dhex((u32)map.offset); dstr("\n");
  if (r < 0) { *why = "MAP_DUMB fail"; return -7; }

  u32 *mem = (u32 *)x_mmap((long)dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (long)map.offset);
  dstr("mmap ret="); dnum((long)mem); dstr("\n");
  if ((long)mem < 0 && (long)mem > -4096) { *why = "dumb mmap fail"; return -8; }

  render_frame(mem, (int)W, (int)H, (int)(dumb.pitch / 4));
  dstr("render_frame done\n");

  struct drm_mode_fb_cmd2 fb;
  u32 try_fmt[2] = { DRM_FORMAT_XRGB8888, 0x34325241u /* ARGB8888 */ };
  int fb_ok = 0;
  for (int fi = 0; fi < 2 && !fb_ok; fi++) {
    memset(&fb, 0, sizeof(fb));
    fb.width = W;
    fb.height = H;
    fb.pixel_format = try_fmt[fi];
    fb.handles[0] = dumb.handle;
    fb.pitches[0] = dumb.pitch;
    fb.offsets[0] = 0;
    r = x_ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb);
    dstr("ADDFB2["); dnum(fi); dstr("] fmt="); dhex(try_fmt[fi]);
    dstr(" r="); dnum(r); dstr(" fb_id="); dnum((long)fb.fb_id); dstr("\n");
    if (r == 0) fb_ok = 1;
  }
  if (!fb_ok) { *why = "ADDFB2 fail"; return -9; }

  struct drm_mode_crtc crtc;
  memset(&crtc, 0, sizeof(crtc));
  crtc.crtc_id = crtc_id;
  crtc.fb_id = fb.fb_id;
  crtc.set_connectors_ptr = (u64)&chosen_conn;
  crtc.count_connectors = 1;
  crtc.mode = mode;
  crtc.mode_valid = 1;
  r = x_ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &crtc);
  dstr("SETCRTC r="); dnum(r); dstr("\n");
  if (r < 0) { *why = "SETCRTC fail"; return -10; }

  sleep_ms(120);
  return 0;
}

/* ------------------------------------------------------------------ fbdev 兜底 */
struct fb_var_screeninfo {
  u32 xres, yres, xres_virtual, yres_virtual, xoffset, yoffset;
  u32 bits_per_pixel, grayscale;
  struct { u32 offset, length, msb_right; } red, green, blue, transp;
  u32 nonstd, activate, height, width, accel_flags;
  u32 pixclock, left_margin, right_margin, upper_margin, lower_margin;
  u32 hsync_len, vsync_len, sync, vmode, rotate, colorspace;
};
struct fb_fix_screeninfo {
  char id[16];
  unsigned long smem_start;
  u32 smem_len;
  u32 type, type_aux, visual;
  u16 xpanstep, ypanstep, ywrapstep;
  u32 line_length;
  unsigned long mmio_start;
  u32 mmio_len, accel;
  u16 capabilities, reserved[2];
};
#define FBIOGET_VSCREENINFO 0x4600
#define FBIOGET_FSCREENINFO 0x4602

static int try_fbdev(const char **why) {
  long fd = x_open("/dev/fb0", O_RDWR);
  if (fd < 0) { *why = "no /dev/fb0"; return -1; }
  struct fb_var_screeninfo vi;
  struct fb_fix_screeninfo fi;
  memset(&vi, 0, sizeof(vi));
  memset(&fi, 0, sizeof(fi));
  if (x_ioctl(fd, FBIOGET_VSCREENINFO, &vi) < 0) { *why = "FBIOGET_VSCREENINFO fail"; return -2; }
  if (x_ioctl(fd, FBIOGET_FSCREENINFO, &fi) < 0) { *why = "FBIOGET_FSCREENINFO fail"; return -3; }
  if (vi.bits_per_pixel != 32) { *why = "fbdev bpp != 32"; return -4; }
  int W = (int)vi.xres, H = (int)vi.yres;
  if (W > 1080) W = 1080;
  if (H > 2160) H = 2160;
  u32 *mem = (u32 *)x_mmap((long)fi.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if ((long)mem < 0 && (long)mem > -4096) { *why = "fb mmap fail"; return -5; }
  render_frame(mem, W, H, (int)(fi.line_length / 4));
  return 0;
}

/* ------------------------------------------------------------------ PPM 预览（仅自测） */
#ifdef PREVIEW
static u32 g_fb[1080 * 2160];
static void put_num(char *dst, int *pos, unsigned v, int pad) {
  char tmp[16];
  int n = 0;
  if (v == 0) tmp[n++] = '0';
  while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
  while (n < pad) tmp[n++] = '0';
  while (n) dst[(*pos)++] = tmp[--n];
}
void preview_main(void) {
  render_frame(g_fb, 1080, 2160, 1080);
  long fd = x_open("/tmp/wem_preview.ppm", O_WRONLY | O_CREAT);
  if (fd < 0) return;
  char hdr[64];
  int p = 0;
  hdr[p++] = 'P'; hdr[p++] = '6'; hdr[p++] = '\n';
  put_num(hdr, &p, 1080, 1); hdr[p++] = ' ';
  put_num(hdr, &p, 2160, 1); hdr[p++] = '\n';
  put_num(hdr, &p, 255, 1); hdr[p++] = '\n';
  x_write(fd, hdr, p);
  /* PPM 需要 O_CREAT：改为在调用前由外部 touch 好文件；逐块写 RGB */
  u8 buf[1080 * 3];
  for (int y = 0; y < 2160; y++) {
    u32 *row = g_fb + y * 1080;
    for (int x = 0; x < 1080; x++) {
      u32 v = row[x];
      buf[x * 3 + 0] = (u8)((v >> 16) & 0xff);
      buf[x * 3 + 1] = (u8)((v >> 8) & 0xff);
      buf[x * 3 + 2] = (u8)(v & 0xff);
    }
    x_write(fd, buf, sizeof(buf));
  }
  x_close(fd);
}
void _start(void) { preview_main(); sc1(94, 0); for (;;) {} }
#else
/* ------------------------------------------------------------------ /init */
/* 把调试缓冲写进 logdump 分区（橙狐里 dd 读回），格式与 P0.3 相同: WEMLOG1\n + total + ver + payload */
static u8 g_gpt_hdr[512];
static u8 g_gpt_ent[65536];
static int dseq(const char *a, const char *b) {
  while (*b) { char c = *a++; if (c >= 'A' && c <= 'Z') c += 32; if (c != *b++) return 0; }
  return *a == 0;
}
static int dbg_find_part(const char *disk, int *partno) {
  long fd = x_open(disk, O_RDONLY);
  if (fd < 0) return 0;
  int found_sec = 0;
  for (int t = 0; t < 2; t++) {
    long sec = (t == 0) ? 4096 : 512;
    long n = x_pread(fd, g_gpt_hdr, 512, sec);
    if (n == 512 && g_gpt_hdr[0] == 'E' && g_gpt_hdr[1] == 'F' && g_gpt_hdr[2] == 'I') {
      found_sec = (int)sec;
      break;
    }
  }
  if (!found_sec) { x_close(fd); return 0; }
  u64 pe_lba = *(u64 *)(g_gpt_hdr + 72);
  u32 num = *(u32 *)(g_gpt_hdr + 80);
  u32 esz = *(u32 *)(g_gpt_hdr + 84);
  if (num == 0 || num > 256 || esz < 128 || esz > 512) { x_close(fd); return 0; }
  u32 total = num * esz;
  if (total > sizeof(g_gpt_ent)) { x_close(fd); return 0; }
  long n = x_pread(fd, g_gpt_ent, (long)total, (long)(pe_lba * (u64)found_sec));
  x_close(fd);
  if (n != (long)total) return 0;
  for (u32 i = 0; i < num; i++) {
    u8 *e = g_gpt_ent + i * esz;
    int nonzero = 0;
    for (int k = 0; k < 16; k++) if (e[k]) { nonzero = 1; break; }
    if (!nonzero) continue;
    char nm[40];
    int j = 0;
    for (int k = 0; k < 36; k++) {
      u16 c = *(u16 *)(e + 56 + k * 2);
      if (c == 0) break;
      if (c >= 'A' && c <= 'Z') c += 32;
      nm[j++] = (char)(c & 0xff);
    }
    nm[j] = 0;
    if (dseq(nm, "logdump")) { *partno = (int)i + 1; return 1; }
  }
  return 0;
}
static void flush_debug_to_logdump(void) {
  /* 先把 worker 子进程落盘的诊断并入 dbg。
   * proc_spawn 是 fork 语义（独立地址空间），子进程里 dstr 的 nd:/cell: 诊断
   * 写在子进程 dbg 副本里，父进程看不到。
   * 子进程退出前追加写 /tmp/wem_dbg_worker（见 tail.c proc_child_entry）。 */
  {
    long fd = x_open("/tmp/wem_dbg_worker", O_RDONLY);
    if (fd >= 0) {
      char wbuf[512];
      for (;;) {
        long n = x_read(fd, wbuf, (long)sizeof(wbuf));
        if (n <= 0) break;
        for (long i = 0; i < n && dbg_len < sizeof(dbg) - 8; i++) dbg[dbg_len++] = wbuf[i];
      }
      x_close(fd);
      sc6(35 /*SYS_unlinkat*/, AT_FDCWD, (long)"/tmp/wem_dbg_worker", 0, 0, 0, 0);
    }
  }
  static u8 blob[64 * 1024 + 16];
  if (dbg_len > sizeof(blob) - 16) dbg_len = sizeof(blob) - 16;
  u32 total = 16 + dbg_len;
  memcpy(blob, "WEMLOG1\n", 8);
  *(u32 *)(blob + 8) = total;
  *(u32 *)(blob + 12) = 4;
  memcpy(blob + 16, dbg, dbg_len);

  int ok = 0;
  const char *letters = "abcdef";
  for (int pi = 0; pi < 2 && !ok; pi++) {
    const char *pfx = (pi == 0) ? "sd" : "vd";
    for (int i = 0; i < 6 && !ok; i++) {
      char disk[16];
      int k = 0;
      const char *pre = "/dev/";
      while (*pre) disk[k++] = *pre++;
      disk[k++] = pfx[0]; disk[k++] = pfx[1]; disk[k++] = letters[i]; disk[k] = 0;
      int pno = 0;
      if (!dbg_find_part(disk, &pno)) continue;
      char p[40];
      int q = 0;
      while (disk[q]) { p[q] = disk[q]; q++; }
      char num[12]; int nn = 0; int v = pno;
      do { num[nn++] = (char)('0' + v % 10); v /= 10; } while (v);
      while (nn) p[q++] = num[--nn];
      p[q] = 0;
      long fd = x_open(p, O_WRONLY);
      if (fd < 0) continue;
      long w = x_write(fd, blob, (long)total);
      sc1(SYS_fsync, fd);
      u8 chk[16];
      long rr = x_pread(fd, chk, 16, 0);
      x_close(fd);
      ok = (w == (long)total) && rr == 16 && chk[0] == 'W' && *(u32 *)(chk + 8) == total;
    }
  }
  log_str(ok ? "wem-init: debug written logdump\n" : "wem-init: debug write FAILED\n");
}
static void start_init(void) {
  long rm1 = x_mount("devtmpfs", "/dev", "devtmpfs", 0, 0);
  long rm2 = x_mount("proc", "/proc", "proc", 0, 0);
  long rm3 = x_mount("sysfs", "/sys", "sysfs", 0, 0);
  dstr("wem-init P0.5\nmount devtmpfs="); dnum(rm1);
  dstr(" proc="); dnum(rm2); dstr(" sysfs="); dnum(rm3); dstr("\n");

  log_str("wem-init: start (P0.5 splash init)\n");
  const char *led = find_led();
  if (led) log_str("wem-init: led found\n");
  led_blink(led, 1); /* 阶段信号：init 已运行 */

  const char *why = "";
  int r = try_drm(&why);
  dstr("try_drm result="); dnum(r); dstr(" why="); dstr(why); dstr("\n");
  if (r == 0) {
    log_str("wem-init: drm splash committed\n");
  } else {
    log_str("wem-init: drm failed: ");
    log_str(why);
    log_str("\n");
    why = "";
    r = try_fbdev(&why);
    dstr("try_fbdev result="); dnum(r); dstr(" why="); dstr(why); dstr("\n");
    if (r == 0) {
      log_str("wem-init: fbdev splash committed\n");
    } else {
      log_str("wem-init: fbdev failed: ");
      log_str(why);
      log_str("\n");
    }
  }

  flush_debug_to_logdump();

  if (r == 0) {
    backlight_on();
    led_steady(led, "255"); /* 成功信号：通知灯常亮 */
    log_str("wem-init: splash displayed, entering idle\n");
  } else {
    led_blink(led, 3); /* 失败信号：三下快闪 */
    log_str("wem-init: NO DISPLAY, blinking 3 and idling\n");
  }
  for (;;) sleep_ms(2000);
}

void _start(void) {
  start_init();
  for (;;) {}
}
#endif
