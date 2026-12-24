/* wemAOS P3 屏幕键盘：中文拼音（逐音节候选）/ 英文小写 / 数字符号
 * 依赖 canvas.c 的绘制函数；依赖 pinyin_data.h 的拼音音节表。
 */
#include "pinyin_data.h"

#define KB_TOP 1310
#define KB_KEY_W 98
#define KB_KEY_H 124
#define KB_KEY_GAP 8
#define KB_ROW_Y0 1530
#define KB_ROW_PITCH 130
#define KB_ACCENT 0xFFE1552A
#define KB_TEXT 0xFFF3EFE4
#define KB_DIM 0xFF8F8A80
#define KB_DIM2 0xFF625E58
#define KB_KEY_BG 0xFF252932
#define KB_KEY_FUNC 0xFF1C1F26
#define KB_PANEL 0xFF0C0D11
#define KB_BOX 0xFF191B21
#define KB_CAND_BG 0xFF1E222A

typedef struct {
  int open;
  char title[72];
  u32 title_len;
  char text[2048];
  u32 text_len;
  char comp[32];
  int comp_len;
  int layer;
} wm_Kb;

static wm_Kb g_kb;

static const char *g_kb_rows[2][3] = {
  {"qwertyuiop", "asdfghjkl", "zxcvbnm"},
  {"1234567890", "-/:;()$&@\"", ".,?!_+=*~#"}
};
static const char *g_kb_punct[10] = {"，", "。", "？", "！", "：", "；", "、", "（", "）", "《"};

static int kb_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int kb_streq(const char *a, const char *b) {
  while (*a && *b) { if (*a != *b) return 0; a++; b++; }
  return *a == *b;
}
static void kb_copy(char *dst, u32 *dlen, const char *src, u32 slen, u32 cap) {
  u32 n = slen;
  if (n > cap - 1) n = cap - 1;
  /* 避免截断 UTF-8 多字节字符 */
  while (n > 0 && ((u8)src[n] & 0xC0) == 0x80) n--;
  for (u32 i = 0; i < n; i++) dst[i] = src[i];
  dst[n] = 0;
  *dlen = n;
}

static void kb_init(void) {
  u8 *p = (u8 *)&g_kb;
  for (u32 i = 0; i < (u32)sizeof(g_kb); i++) p[i] = 0;
}

static void kb_close(void) {
  g_kb.open = 0;
  g_kb.text_len = 0;
  g_kb.text[0] = 0;
  g_kb.comp_len = 0;
  g_kb.comp[0] = 0;
  g_kb.layer = 0;
}

static void kb_open(const char *title, u32 tlen, const char *initial, u32 ilen) {
  kb_close();
  kb_copy(g_kb.title, &g_kb.title_len, title, tlen, sizeof(g_kb.title));
  kb_copy(g_kb.text, &g_kb.text_len, initial, ilen, sizeof(g_kb.text));
  g_kb.comp_len = 0;
  g_kb.comp[0] = 0;
  g_kb.layer = 0;
  g_kb.open = 1;
}

static int kb_active(void) { return g_kb.open; }
static const char *kb_text(void) { return g_kb.text; }
static u32 kb_text_len(void) { return g_kb.text_len; }

static int kb_cp_encode(u32 cp, char *out) {
  if (cp < 0x80) { out[0] = (char)cp; return 1; }
  if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F)); return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F)); return 4;
}

static void kb_text_add_cp(u32 cp) {
  char tmp[4];
  int n = kb_cp_encode(cp, tmp);
  if (g_kb.text_len + (u32)n + 1 > (u32)sizeof(g_kb.text)) return;
  for (int i = 0; i < n; i++) g_kb.text[g_kb.text_len++] = tmp[i];
  g_kb.text[g_kb.text_len] = 0;
}
static void kb_text_add_ascii(char c) { kb_text_add_cp((u32)(u8)c); }
static void kb_text_add_str(const char *s) {
  u32 len = 0; while (s[len]) len++;
  /* 允许整串写入，超长则忽略 */
  if (g_kb.text_len + len + 1 > (u32)sizeof(g_kb.text)) return;
  for (u32 i = 0; i < len; i++) g_kb.text[g_kb.text_len++] = s[i];
  g_kb.text[g_kb.text_len] = 0;
}
static void kb_text_backspace(void) {
  if (g_kb.text_len == 0) return;
  g_kb.text_len--;
  while (g_kb.text_len > 0 && ((u8)g_kb.text[g_kb.text_len] & 0xC0) == 0x80) g_kb.text_len--;
  g_kb.text[g_kb.text_len] = 0;
}

static int kb_find_syl(const char *s, int n) {
  if (n <= 0 || n > 7) return -1;
  char tmp[8];
  for (int i = 0; i < n; i++) tmp[i] = s[i];
  tmp[n] = 0;
  for (int i = 0; i < P3_PY_NSYL; i++)
    if (kb_streq(g_py_syls[i].py, tmp)) return i;
  return -1;
}
/* 取拼音缓冲最长的可匹配首音节长度（1..6），无则 0 */
static int kb_first_syl(void) {
  int maxn = g_kb.comp_len > 6 ? 6 : g_kb.comp_len;
  for (int n = maxn; n >= 1; n--)
    if (kb_find_syl(g_kb.comp, n) >= 0) return n;
  return 0;
}
static int kb_cur_cands(int *out_n, int *out_syl) {
  int n = 0;
  int sl = kb_first_syl();
  if (sl <= 0) { *out_n = 0; *out_syl = 0; return -1; }
  int idx = kb_find_syl(g_kb.comp, sl);
  if (idx < 0) { *out_n = 0; *out_syl = 0; return -1; }
  *out_n = (int)g_py_syls[idx].n;
  *out_syl = sl;
  return (int)g_py_syls[idx].off;
}
static void kb_comp_consume(int n) {
  if (n >= g_kb.comp_len) { g_kb.comp_len = 0; g_kb.comp[0] = 0; return; }
  for (int i = n; i < g_kb.comp_len; i++) g_kb.comp[i - n] = g_kb.comp[i];
  g_kb.comp_len -= n;
  g_kb.comp[g_kb.comp_len] = 0;
}
static void kb_commit_first(void) {
  int n = 0, sl = 0;
  int off = kb_cur_cands(&n, &sl);
  if (off >= 0 && n > 0) {
    kb_text_add_cp(g_py_chars[off]);
    kb_comp_consume(sl);
  } else {
    for (int i = 0; i < g_kb.comp_len; i++) kb_text_add_ascii(g_kb.comp[i]);
    g_kb.comp_len = 0;
    g_kb.comp[0] = 0;
  }
}

static int kb_row_start(int n) {
  int w = n * KB_KEY_W + (n - 1) * KB_KEY_GAP;
  return (1080 - w) / 2;
}
static int kb_row_hit(int row, int x, int y, int *idx) {
  int y0 = KB_ROW_Y0 + row * KB_ROW_PITCH;
  if (y < y0 || y >= y0 + KB_KEY_H) return 0;
  const char *s = g_kb_rows[g_kb.layer][row];
  int n = kb_strlen(s);
  int start = kb_row_start(n);
  if (x < start) return 0;
  int rel = x - start;
  int i = rel / (KB_KEY_W + KB_KEY_GAP);
  if (i >= n) return 0;
  if (rel - i * (KB_KEY_W + KB_KEY_GAP) > KB_KEY_W) return 0;
  *idx = i;
  return 1;
}
static int kb_special_hit(int x, int y) {
  int y0 = KB_ROW_Y0 + 3 * KB_ROW_PITCH;
  if (y < y0 || y >= y0 + KB_KEY_H) return 0;
  if (x >= 65 && x <= 215) return 10;   /* 符号/拼音 */
  if (x >= 227 && x <= 601) return 11;  /* 空格 */
  if (x >= 613 && x <= 783) return 12;  /* 删除 */
  if (x >= 795 && x <= 1015) return 13; /* 确定 */
  return 0;
}

static int kb_commit_char_at(int cx, int cy, int *used_syl) {
  int n = 0, sl = 0;
  int off = kb_cur_cands(&n, &sl);
  if (off < 0 || n <= 0) return 0;
  int i = (cx - 20) / 104;
  if (i < 0 || i >= n) return 0;
  /* 需落在此候选格内 */
  int cellx = 20 + i * 104;
  if (cx < cellx || cx > cellx + 96) return 0;
  kb_text_add_cp(g_py_chars[off + i]);
  *used_syl = sl;
  return 1;
}

/* 返回 0=已消费, 1=确定, 2=取消 */
static int kb_touch(int x, int y, u64 now) {
  (void)now;
  if (!g_kb.open) return 0;
  /* 取消按钮 */
  if (x >= 972 && x <= 1040 && y >= 1340 && y <= 1408) return 2;
  /* 候选/标点条 */
  if (y >= 1430 && y <= 1524) {
    if (g_kb.layer == 0) {
      if (g_kb.comp_len > 0) {
        int sl = 0;
        if (kb_commit_char_at(x, y, &sl)) {
          kb_comp_consume(sl);
          return 0;
        }
      }
      return 0;
    } else {
      int i = (x - 20) / 104;
      if (i >= 0 && i < 10) {
        int cellx = 20 + i * 104;
        if (x >= cellx && x <= cellx + 96) kb_text_add_str(g_kb_punct[i]);
      }
      return 0;
    }
  }
  /* 三行字母/符号 */
  for (int row = 0; row < 3; row++) {
    int idx = 0;
    if (kb_row_hit(row, x, y, &idx)) {
      const char *s = g_kb_rows[g_kb.layer][row];
      char ch = s[idx];
      if (g_kb.layer == 0) {
        if (g_kb.comp_len < 24) {
          g_kb.comp[g_kb.comp_len++] = ch;
          g_kb.comp[g_kb.comp_len] = 0;
        }
      } else {
        kb_text_add_ascii(ch);
      }
      return 0;
    }
  }
  int sp = kb_special_hit(x, y);
  if (sp == 10) {
    g_kb.layer = g_kb.layer ? 0 : 1;
    return 0;
  }
  if (sp == 11) {
    if (g_kb.layer == 0) {
      if (g_kb.comp_len > 0) {
        if (kb_first_syl() > 0) kb_commit_first();
        else {
          for (int i = 0; i < g_kb.comp_len; i++) kb_text_add_ascii(g_kb.comp[i]);
          g_kb.comp_len = 0;
          g_kb.comp[0] = 0;
        }
      } else kb_text_add_ascii(' ');
    } else {
      kb_text_add_ascii(' ');
    }
    return 0;
  }
  if (sp == 12) {
    if (g_kb.layer == 0 && g_kb.comp_len > 0) {
      g_kb.comp_len--;
      g_kb.comp[g_kb.comp_len] = 0;
    } else {
      kb_text_backspace();
    }
    return 0;
  }
  if (sp == 13) {
    if (g_kb.layer == 0 && g_kb.comp_len > 0) {
      if (kb_first_syl() > 0) kb_commit_first();
      else {
        for (int i = 0; i < g_kb.comp_len; i++) kb_text_add_ascii(g_kb.comp[i]);
        g_kb.comp_len = 0;
        g_kb.comp[0] = 0;
      }
    }
    return 1;
  }
  return 0;
}

/* ------------------------------------------------------------ 绘制 */
static void kb_center_text(int cx, int y, const char *s, int size, u32 color) {
  u32 len = 0; while (s[len]) len++;
  int w = cv_text_width(s, len, size);
  cv_text(cx - w / 2, y, s, len, size, color);
}
static void kb_key_box(int x, int y, int w, int h, u32 bg) {
  cv_round_rect((float)x, (float)y, (float)w, (float)h, 20.0f, bg);
}
static void kb_key_label(int x, int y, int w, int h, const char *label, int size, u32 color) {
  u32 len = 0; while (label[len]) len++;
  int tw = cv_text_width(label, len, size);
  int ty = y + (h - (size >= 24 ? 36 : 20)) / 2;
  cv_text(x + (w - tw) / 2, ty, label, len, size, color);
}

static void kb_draw(u64 now) {
  if (!g_kb.open) return;
  cv_rect(0, KB_TOP, 1080, 2160 - KB_TOP, KB_PANEL);
  cv_rect(0, KB_TOP, 1080, 2, 0x66E1552A);

  /* 输入预览框 */
  cv_round_rect(20.0f, 1336.0f, 1040.0f, 92.0f, 24.0f, KB_BOX);
  const char *disp = g_kb.text;
  u32 dlen = g_kb.text_len;
  int maxw = 640;
  while (dlen > 0 && cv_text_width(disp, dlen, 16) > maxw) {
    u32 pos = 0;
    u32 n = cv_utf8_next(disp, dlen, &pos);
    disp += n; dlen -= n;
  }
  int tx = 48, ty = 1372;
  int cx = tx;
  if (dlen == 0 && g_kb.comp_len == 0) {
    cv_text(tx, ty, g_kb.title, g_kb.title_len, 16, KB_DIM2);
    cx = tx;
  } else {
    if (dlen > 0) cx += cv_text(tx, ty, disp, dlen, 16, KB_TEXT);
    if (g_kb.comp_len > 0) {
      cx += cv_text(cx + 2, ty, g_kb.comp, (u32)g_kb.comp_len, 16, 0xFFE8A87C);
      cv_line((float)(cx - cv_text_width(g_kb.comp, (u32)g_kb.comp_len, 16) - 2), 1398.0f,
              (float)cx, 1398.0f, 2.0f, 0xFFE8A87C);
    }
  }
  if (((now / 500) & 1) == 0) cv_rect(cx + 2, 1371, 2, 26, KB_ACCENT);

  /* 取消按钮 */
  cv_ring(1004.0f, 1374.0f, 22.0f, 2.4f, 0x99FFFFFF);
  kb_center_text(1004, 1362, "×", 16, KB_TEXT);

  /* 候选条 / 标点条 */
  if (g_kb.layer == 0) {
    if (g_kb.comp_len > 0) {
      int n = 0, sl = 0;
      int off = kb_cur_cands(&n, &sl);
      if (off >= 0 && n > 0) {
        int show = n > 10 ? 10 : n;
        for (int i = 0; i < show; i++) {
          int x = 20 + i * 104;
          cv_round_rect((float)x, 1436.0f, 96.0f, 76.0f, 18.0f, KB_CAND_BG);
          if (i == 0) cv_ring((float)x + 48.0f, 1474.0f, 46.0f, 2.0f, 0x88E1552A);
          char ch[5];
          int cn = kb_cp_encode(g_py_chars[off + i], ch);
          int tw = cv_text_width(ch, (u32)cn, 32);
          cv_text(x + (96 - tw) / 2, 1456, ch, (u32)cn, 32, KB_TEXT);
        }
      } else {
        char hint[48];
        int k = 0;
        const char *pre = "继续输入拼音：";
        while (*pre) hint[k++] = *pre++;
        for (int i = 0; i < g_kb.comp_len && k < 44; i++) hint[k++] = g_kb.comp[i];
        cv_text(36, 1466, hint, (u32)k, 16, KB_DIM);
      }
    } else {
      const char *hint = "点按字母输入拼音，候选字显示在这里；符号键切换数字符号";
      cv_text(36, 1466, hint, (u32)kb_strlen(hint), 16, KB_DIM2);
    }
  } else {
    for (int i = 0; i < 10; i++) {
      int x = 20 + i * 104;
      cv_round_rect((float)x, 1436.0f, 96.0f, 76.0f, 18.0f, KB_CAND_BG);
      kb_center_text(x + 48, 1456, g_kb_punct[i], 32, KB_TEXT);
    }
  }

  /* 字母/符号键 */
  for (int row = 0; row < 3; row++) {
    const char *s = g_kb_rows[g_kb.layer][row];
    int n = kb_strlen(s);
    int start = kb_row_start(n);
    int y = KB_ROW_Y0 + row * KB_ROW_PITCH;
    for (int i = 0; i < n; i++) {
      int x = start + i * (KB_KEY_W + KB_KEY_GAP);
      kb_key_box(x, y, KB_KEY_W, KB_KEY_H, KB_KEY_BG);
      char lab[2]; lab[0] = s[i]; lab[1] = 0;
      kb_key_label(x, y, KB_KEY_W, KB_KEY_H, lab, 32, KB_TEXT);
    }
  }
  /* 底行特殊键 */
  int by = KB_ROW_Y0 + 3 * KB_ROW_PITCH;
  kb_key_box(65, by, 150, KB_KEY_H, KB_KEY_FUNC);
  kb_key_label(65, by, 150, KB_KEY_H, g_kb.layer == 0 ? "符号" : "拼音", 32, KB_TEXT);
  kb_key_box(227, by, 374, KB_KEY_H, KB_KEY_BG);
  kb_key_label(227, by, 374, KB_KEY_H, "空格", 32, KB_TEXT);
  kb_key_box(613, by, 170, KB_KEY_H, KB_KEY_FUNC);
  kb_key_label(613, by, 170, KB_KEY_H, "删除", 32, KB_TEXT);
  cv_round_rect(795.0f, (float)by, 220.0f, (float)KB_KEY_H, 20.0f, KB_ACCENT);
  kb_key_label(795, by, 220, KB_KEY_H, "确定", 32, 0xFFFFFFFF);
}
