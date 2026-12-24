/* wemAOS P3 应用层：wem 模块（画布/文件/输入/时间数学）+ 回调调度 + 错误信息 */
#include "shell_api.h"
#include "art_assets.h"

typedef struct {
  wm_VM vm;
  int inited;
  int has_start, has_frame, has_down, has_move, has_up, has_key, has_input;
  u64 t0;
  void (*out)(const char *);
  u64 (*now_fn)(void);
  int quit;
  u64 frames;
} wm_App;

static wm_App g_app;

/* ------------------------------------------------------------ 参数辅助 */
static int a_num(wm_VM *vm, int argc, wm_Value *args, int i, double def, double *out) {
  if (i >= argc) { *out = def; return 1; }
  if (!wm_value_is_num(args[i])) { wm_err(vm, "参数需要数字", 0); return 0; }
  *out = wm_to_double(args[i]);
  return 1;
}
static int a_int(wm_VM *vm, int argc, wm_Value *args, int i, i64 def, i64 *out) {
  double d = (double)def;
  if (!a_num(vm, argc, args, i, d, &d)) return 0;
  *out = (i64)d;
  return 1;
}
static int a_color(wm_VM *vm, int argc, wm_Value *args, int i, u32 def, u32 *out) {
  i64 v = 0;
  if (!a_int(vm, argc, args, i, (i64)def, &v)) return 0;
  *out = (u32)v;
  return 1;
}
static int a_str(wm_VM *vm, int argc, wm_Value *args, int i, const char **p, u32 *len) {
  if (i >= argc || args[i].t != WM_V_OBJ || !args[i].u.o || args[i].u.o->type != WM_OBJ_STR) {
    wm_err(vm, "参数需要字符串", 0);
    return 0;
  }
  wm_Str *s = (wm_Str *)args[i].u.o;
  *p = s->data;
  *len = s->len;
  return 1;
}

/* ------------------------------------------------------------ 画布类内建 */
static int wem_b_clear(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  u32 c = 0xFF06070Au;
  if (!a_color(vm, argc, args, 0, 0xFF06070Au, &c)) return 0;
  cv_clear(c);
  *ret = wm_none();
  return 1;
}
static int wem_b_rect(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  i64 x, y, w, h; u32 c;
  if (!a_int(vm, argc, args, 0, 0, &x) || !a_int(vm, argc, args, 1, 0, &y) ||
      !a_int(vm, argc, args, 2, 0, &w) || !a_int(vm, argc, args, 3, 0, &h) ||
      !a_color(vm, argc, args, 4, 0xFF000000u, &c)) return 0;
  cv_rect((int)x, (int)y, (int)w, (int)h, c);
  *ret = wm_none();
  return 1;
}
static int wem_b_round_rect(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x, y, w, h, r; u32 c;
  if (!a_num(vm, argc, args, 0, 0, &x) || !a_num(vm, argc, args, 1, 0, &y) ||
      !a_num(vm, argc, args, 2, 0, &w) || !a_num(vm, argc, args, 3, 0, &h) ||
      !a_num(vm, argc, args, 4, 0, &r) || !a_color(vm, argc, args, 5, 0xFF000000u, &c)) return 0;
  cv_round_rect((float)x, (float)y, (float)w, (float)h, (float)r, c);
  *ret = wm_none();
  return 1;
}
static int wem_b_circle(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x, y, r; u32 c;
  if (!a_num(vm, argc, args, 0, 0, &x) || !a_num(vm, argc, args, 1, 0, &y) ||
      !a_num(vm, argc, args, 2, 0, &r) || !a_color(vm, argc, args, 3, 0xFF000000u, &c)) return 0;
  cv_circle((float)x, (float)y, (float)r, c);
  *ret = wm_none();
  return 1;
}
static int wem_b_ring(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x, y, r, th; u32 c;
  if (!a_num(vm, argc, args, 0, 0, &x) || !a_num(vm, argc, args, 1, 0, &y) ||
      !a_num(vm, argc, args, 2, 0, &r) || !a_num(vm, argc, args, 3, 1, &th) ||
      !a_color(vm, argc, args, 4, 0xFF000000u, &c)) return 0;
  cv_ring((float)x, (float)y, (float)r, (float)th, c);
  *ret = wm_none();
  return 1;
}
static int wem_b_line(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x1, y1, x2, y2, th; u32 c;
  if (!a_num(vm, argc, args, 0, 0, &x1) || !a_num(vm, argc, args, 1, 0, &y1) ||
      !a_num(vm, argc, args, 2, 0, &x2) || !a_num(vm, argc, args, 3, 0, &y2) ||
      !a_num(vm, argc, args, 4, 2, &th) || !a_color(vm, argc, args, 5, 0xFF000000u, &c)) return 0;
  cv_line((float)x1, (float)y1, (float)x2, (float)y2, (float)th, c);
  *ret = wm_none();
  return 1;
}
static int wem_b_glow(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x, y, r, st; u32 c;
  if (!a_num(vm, argc, args, 0, 0, &x) || !a_num(vm, argc, args, 1, 0, &y) ||
      !a_num(vm, argc, args, 2, 0, &r) || !a_color(vm, argc, args, 3, 0xFFFFFFFFu, &c) ||
      !a_num(vm, argc, args, 4, 0.45, &st)) return 0;
  cv_glow((float)x, (float)y, (float)r, c, (float)st);
  *ret = wm_none();
  return 1;
}
static int wem_b_text(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x, y, size; u32 c; const char *s; u32 sl;
  if (!a_num(vm, argc, args, 0, 0, &x) || !a_num(vm, argc, args, 1, 0, &y) ||
      !a_str(vm, argc, args, 2, &s, &sl) || !a_num(vm, argc, args, 3, 16, &size) ||
      !a_color(vm, argc, args, 4, 0xFFF3EFE4u, &c)) return 0;
  int w = cv_text((int)x, (int)y, s, sl, (int)size, c);
  *ret = wm_make_int(w);
  return 1;
}
static int wem_b_bigtext(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x, y; const char *s; u32 sl; i64 scale; u32 c;
  if (!a_num(vm, argc, args, 0, 0, &x) || !a_num(vm, argc, args, 1, 0, &y) ||
      !a_str(vm, argc, args, 2, &s, &sl) || !a_int(vm, argc, args, 3, 3, &scale) ||
      !a_color(vm, argc, args, 4, 0xFFF3EFE4u, &c)) return 0;
  int w = cv_text_big((int)x, (int)y, s, sl, (int)scale, c);
  *ret = wm_make_int(w);
  return 1;
}
static int wem_b_big_width(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *s; u32 sl; i64 scale;
  if (!a_str(vm, argc, args, 0, &s, &sl) || !a_int(vm, argc, args, 1, 3, &scale)) return 0;
  *ret = wm_make_int(cv_text_big_width(s, sl, (int)scale));
  return 1;
}
static int wem_b_text_width(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *s; u32 sl; double size;
  if (!a_str(vm, argc, args, 0, &s, &sl) || !a_num(vm, argc, args, 1, 16, &size)) return 0;
  *ret = wm_make_int(cv_text_width(s, sl, (int)size));
  return 1;
}
static int wem_b_rgb(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  i64 r, g, b;
  if (!a_int(vm, argc, args, 0, 0, &r) || !a_int(vm, argc, args, 1, 0, &g) || !a_int(vm, argc, args, 2, 0, &b)) return 0;
  if (r < 0) r = 0; if (r > 255) r = 255;
  if (g < 0) g = 0; if (g > 255) g = 255;
  if (b < 0) b = 0; if (b > 255) b = 255;
  *ret = wm_make_int((i64)(0xFF000000u | ((u32)r << 16) | ((u32)g << 8) | (u32)b));
  return 1;
}
static int wem_b_rgba(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  i64 r, g, b, a;
  if (!a_int(vm, argc, args, 0, 0, &r) || !a_int(vm, argc, args, 1, 0, &g) ||
      !a_int(vm, argc, args, 2, 0, &b) || !a_int(vm, argc, args, 3, 255, &a)) return 0;
  if (r < 0) r = 0; if (r > 255) r = 255;
  if (g < 0) g = 0; if (g > 255) g = 255;
  if (b < 0) b = 0; if (b > 255) b = 255;
  if (a < 0) a = 0; if (a > 255) a = 255;
  *ret = wm_make_int((i64)(((u32)a << 24) | ((u32)r << 16) | ((u32)g << 8) | (u32)b));
  return 1;
}

static float wem_sinf(float x) {
  const float PI = 3.14159265358979f;
  const float TWO = 6.28318530717959f;
  float y = x;
  while (y > PI) y -= TWO;
  while (y < -PI) y += TWO;
  float x2 = y * y;
  return y * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
}
static int wem_b_sin(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x;
  if (!a_num(vm, argc, args, 0, 0, &x)) return 0;
  *ret = wm_make_float((double)wem_sinf((float)x));
  return 1;
}
static int wem_b_cos(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x;
  if (!a_num(vm, argc, args, 0, 0, &x)) return 0;
  *ret = wm_make_float((double)wem_sinf((float)x + 1.57079632679f));
  return 1;
}
static int wem_b_log(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *s; u32 sl;
  if (!a_str(vm, argc, args, 0, &s, &sl)) return 0;
  char buf[256];
  u32 n = sl < sizeof(buf) - 2 ? sl : (u32)sizeof(buf) - 2;
  for (u32 i = 0; i < n; i++) buf[i] = s[i];
  buf[n] = '\n';
  buf[n + 1] = 0;
  if (g_app.out) g_app.out(buf);
  *ret = wm_none();
  return 1;
}
static int wem_b_quit(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)vm; (void)argc; (void)args;
  g_app.quit = 1;
  *ret = wm_none();
  return 1;
}

/* ------------------------------------------------------------ 系统交互类内建 */
static int wem_b_input(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *title = "输入";
  u32 tl = 6;
  const char *ini = "";
  u32 il = 0;
  if (argc >= 1) {
    if (!a_str(vm, argc, args, 0, &title, &tl)) return 0;
  }
  if (argc >= 2) {
    if (!a_str(vm, argc, args, 1, &ini, &il)) return 0;
  }
  shell_kb_open(title, tl, ini, il);
  *ret = wm_none();
  return 1;
}
static int wem_b_toast(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *s; u32 sl;
  if (!a_str(vm, argc, args, 0, &s, &sl)) return 0;
  shell_toast_c(s, sl);
  *ret = wm_none();
  return 1;
}
static int wem_b_file_read(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *name; u32 nl;
  if (!a_str(vm, argc, args, 0, &name, &nl)) return 0;
  char *buf = 0; u32 len = 0;
  if (!shell_fs_read_app(name, nl, &buf, &len)) {
    *ret = wm_none();
    return 1;
  }
  wm_Str *st = wm_vm_new_str(vm, buf, len);
  if (!st) return 0;
  *ret = wm_make_obj((wm_Obj *)st);
  return 1;
}
static int wem_b_file_write(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *name; u32 nl; const char *data; u32 dl;
  if (!a_str(vm, argc, args, 0, &name, &nl) || !a_str(vm, argc, args, 1, &data, &dl)) return 0;
  *ret = wm_make_bool(shell_fs_write_app(name, nl, data, dl));
  return 1;
}
static int wem_b_file_delete(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *name; u32 nl;
  if (!a_str(vm, argc, args, 0, &name, &nl)) return 0;
  *ret = wm_make_bool(shell_fs_delete_app(name, nl));
  return 1;
}
static int wem_b_file_list(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  if (!shell_fs_list_app(vm, ret)) return 0;
  return 1;
}

/* 墨迹图标 / 系统 logo：4-bit 蒙版绘制（p3/art_assets.h 由 p3/make_art.py 生成）。
 * icon(id, x, y, size, [color], [opacity]) -> True 找到并画出 / False 无此图标（调用方可回退字形）
 * logo(x, y, w, [color], [opacity]) -> 实际绘制高度 */
static int wem_b_icon(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *id; u32 il; double x, y, size, op = 1.0; u32 c = 0xFF1B1814u;
  if (!a_str(vm, argc, args, 0, &id, &il) || !a_num(vm, argc, args, 1, 0, &x) ||
      !a_num(vm, argc, args, 2, 0, &y) || !a_num(vm, argc, args, 3, 0, &size)) return 0;
  if (argc >= 5 && !a_color(vm, argc, args, 4, 0xFF1B1814u, &c)) return 0;
  if (argc >= 6 && !a_num(vm, argc, args, 5, 1.0, &op)) return 0;
  const art_IconMask *m = art_icon_find(id, (unsigned int)il);
  if (!m) { *ret = wm_make_bool(0); return 1; }
  int sz = (int)(size + 0.5);
  int o = (int)(op * 255.0 + 0.5);
  if (o < 0) o = 0; if (o > 255) o = 255;
  cv_mask_draw((int)x, (int)y, sz, sz, m->a4, m->w, m->h, c, o);
  *ret = wm_make_bool(1);
  return 1;
}
static int wem_b_logo(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  double x, y, w, op = 1.0; u32 c = 0xFFF3EFE4u;
  if (!a_num(vm, argc, args, 0, 0, &x) || !a_num(vm, argc, args, 1, 0, &y) ||
      !a_num(vm, argc, args, 2, 0, &w)) return 0;
  if (argc >= 4 && !a_color(vm, argc, args, 3, 0xFFF3EFE4u, &c)) return 0;
  if (argc >= 5 && !a_num(vm, argc, args, 4, 1.0, &op)) return 0;
  int wi = (int)(w + 0.5); if (wi < 1) wi = 1;
  int hi = wi * ART_LOGO_H / ART_LOGO_W; if (hi < 1) hi = 1;
  int o = (int)(op * 255.0 + 0.5);
  if (o < 0) o = 0; if (o > 255) o = 255;
  cv_mask_draw((int)x, (int)y, wi, hi, g_art_logo, ART_LOGO_W, ART_LOGO_H, c, o);
  *ret = wm_make_int(hi);
  return 1;
}

static wm_Builtin wem_f_clear = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_clear, "clear" };
static wm_Builtin wem_f_rect = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_rect, "rect" };
static wm_Builtin wem_f_round_rect = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_round_rect, "round_rect" };
static wm_Builtin wem_f_circle = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_circle, "circle" };
static wm_Builtin wem_f_ring = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_ring, "ring" };
static wm_Builtin wem_f_line = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_line, "line" };
static wm_Builtin wem_f_glow = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_glow, "glow" };
static wm_Builtin wem_f_text = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_text, "text" };
static wm_Builtin wem_f_bigtext = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_bigtext, "bigtext" };
static wm_Builtin wem_f_big_width = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_big_width, "big_width" };
static wm_Builtin wem_f_text_width = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_text_width, "text_width" };
static wm_Builtin wem_f_rgb = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_rgb, "rgb" };
static wm_Builtin wem_f_rgba = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_rgba, "rgba" };
static wm_Builtin wem_f_sin = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_sin, "sin" };
static wm_Builtin wem_f_cos = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_cos, "cos" };
static wm_Builtin wem_f_log = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_log, "log" };
static wm_Builtin wem_f_quit = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_quit, "quit" };
static wm_Builtin wem_f_input = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_input, "input" };
static wm_Builtin wem_f_toast = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_toast, "toast" };
static wm_Builtin wem_f_fread = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_file_read, "file_read" };
static wm_Builtin wem_f_fwrite = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_file_write, "file_write" };
static wm_Builtin wem_f_fdelete = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_file_delete, "file_delete" };
static wm_Builtin wem_f_flist = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_file_list, "file_list" };
static wm_Builtin wem_f_icon = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_icon, "icon" };
static wm_Builtin wem_f_logo = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, wem_b_logo, "logo" };

static const wm_ModuleAttr wem_attrs[] = {
  {"clear", &wem_f_clear.h, 0},
  {"rect", &wem_f_rect.h, 0},
  {"round_rect", &wem_f_round_rect.h, 0},
  {"circle", &wem_f_circle.h, 0},
  {"ring", &wem_f_ring.h, 0},
  {"line", &wem_f_line.h, 0},
  {"glow", &wem_f_glow.h, 0},
  {"text", &wem_f_text.h, 0},
  {"bigtext", &wem_f_bigtext.h, 0},
  {"big_width", &wem_f_big_width.h, 0},
  {"text_width", &wem_f_text_width.h, 0},
  {"rgb", &wem_f_rgb.h, 0},
  {"rgba", &wem_f_rgba.h, 0},
  {"sin", &wem_f_sin.h, 0},
  {"cos", &wem_f_cos.h, 0},
  {"log", &wem_f_log.h, 0},
  {"quit", &wem_f_quit.h, 0},
  {"input", &wem_f_input.h, 0},
  {"toast", &wem_f_toast.h, 0},
  {"file_read", &wem_f_fread.h, 0},
  {"file_write", &wem_f_fwrite.h, 0},
  {"file_delete", &wem_f_fdelete.h, 0},
  {"file_list", &wem_f_flist.h, 0},
  {"icon", &wem_f_icon.h, 0},
  {"logo", &wem_f_logo.h, 0},
  {"width", 0, 1080},
  {"height", 0, 2160},
};

static wm_Module wem_module = {
  {0, WM_OBJ_MODULE, 0, 0xFF, 0}, "wem", wem_attrs, (int)(sizeof(wem_attrs) / sizeof(wem_attrs[0]))
};

/* ------------------------------------------------------------ 应用生命周期 */
static void app_print_out(const char *s) {
  if (g_app.out) g_app.out(s);
}

static void app_setup(void (*out)(const char *), u64 (*now_fn)(void)) {
  u8 *p = (u8 *)&g_app;
  for (u32 i = 0; i < (u32)sizeof(g_app); i++) p[i] = 0;
  g_app.out = out;
  g_app.now_fn = now_fn;
  wm_vm_init(&g_app.vm, app_print_out, now_fn);
  wm_vm_register_module(&g_app.vm, &wem_module);
  sys_register_module(&g_app.vm);
  g_app.inited = 1;
}

static int app_has_global(const char *name) {
  u32 n = 0;
  while (name[n]) n++;
  wm_Str *nm = wm_vm_intern(&g_app.vm, name, n);
  if (!nm) return 0;
  wm_Value v;
  if (!wm_vm_get_global(&g_app.vm, nm, &v)) return 0;
  return v.t == WM_V_OBJ && v.u.o &&
         (v.u.o->type == WM_OBJ_FUNC || v.u.o->type == WM_OBJ_BUILTIN || v.u.o->type == WM_OBJ_BOUND);
}

static int app_load(const char *src, u32 len, u64 now_ms) {
  if (!g_app.inited) return 0;
  g_app.t0 = now_ms;
  if (!wm_vm_compile(&g_app.vm, src, len)) return 0;
  {
    wm_Value mr;
    if (!wm_vm_run_proto(&g_app.vm, g_app.vm.protos[0], 0, 0, &mr, now_ms + 800)) return 0;
  }
  g_app.has_start = app_has_global("on_start");
  g_app.has_frame = app_has_global("on_frame");
  g_app.has_down = app_has_global("on_down");
  g_app.has_move = app_has_global("on_move");
  g_app.has_up = app_has_global("on_up");
  g_app.has_key = app_has_global("on_key");
  g_app.has_input = app_has_global("on_input");
  if (g_app.vm.has_err) return 0;
  if (g_app.has_start) {
    wm_Value r;
    if (!wm_vm_call_global(&g_app.vm, "on_start", 0, 0, &r, now_ms + 800)) return 0;
  }
  return 1;
}

static int app_frame(u64 now_ms) {
  if (!g_app.inited || g_app.vm.has_err || g_app.quit) return 0;
  g_app.frames++;
  if (!g_app.has_frame) return 1;
  wm_Value arg = wm_make_int((i64)(now_ms - g_app.t0));
  wm_Value r;
  return wm_vm_call_global(&g_app.vm, "on_frame", 1, &arg, &r, now_ms + 800);
}

/* kind: 1 down, 2 move, 3 up, 4 key down */
static int app_event(u64 now_ms, int kind, int code, int x, int y) {
  if (!g_app.inited || g_app.vm.has_err || g_app.quit) return 0;
  wm_Value r;
  if (kind == 1 && g_app.has_down) {
    wm_Value a[2]; a[0] = wm_make_int(x); a[1] = wm_make_int(y);
    return wm_vm_call_global(&g_app.vm, "on_down", 2, a, &r, now_ms + 500);
  }
  if (kind == 2 && g_app.has_move) {
    wm_Value a[2]; a[0] = wm_make_int(x); a[1] = wm_make_int(y);
    return wm_vm_call_global(&g_app.vm, "on_move", 2, a, &r, now_ms + 500);
  }
  if (kind == 3 && g_app.has_up) {
    wm_Value a[2]; a[0] = wm_make_int(x); a[1] = wm_make_int(y);
    return wm_vm_call_global(&g_app.vm, "on_up", 2, a, &r, now_ms + 500);
  }
  if (kind == 4 && g_app.has_key) {
    wm_Value a[1]; a[0] = wm_make_int(code);
    return wm_vm_call_global(&g_app.vm, "on_key", 1, a, &r, now_ms + 500);
  }
  (void)code;
  return 1;
}

static int app_event_text(u64 now_ms, const char *text, u32 len) {
  if (!g_app.inited || g_app.vm.has_err || g_app.quit) return 0;
  if (!g_app.has_input) return 1;
  wm_Str *st = wm_vm_new_str(&g_app.vm, text, len);
  if (!st) return 0;
  wm_Value arg = wm_make_obj((wm_Obj *)st);
  wm_Value r;
  int ok;
  if (g_app.vm.nroots < WM_ROOT_MAX) {
    g_app.vm.roots[g_app.vm.nroots++] = &arg;
    ok = wm_vm_call_global(&g_app.vm, "on_input", 1, &arg, &r, now_ms + 500);
    g_app.vm.nroots--;
  } else {
    ok = wm_vm_call_global(&g_app.vm, "on_input", 1, &arg, &r, now_ms + 500);
  }
  return ok;
}

static int app_has_error(void) { return g_app.vm.has_err != 0; }

static int app_text(int x, int y, const char *s, int size, u32 color) {
  u32 n = 0;
  while (s[n]) n++;
  return cv_text(x, y, s, n, size, color);
}

/* 画错误卡片 */
static void app_draw_error(int W, int H) {
  (void)H;
  u32 bg = 0xFF1A0A08u, edge = 0xFFE1552Au, text = 0xFFF3EFE4u, dim = 0xFFB9A69Au;
  cv_clear(0xFF06070Au);
  int mx = 60, my = 360, mw = W - 120, mh = 940;
  cv_round_rect((float)mx, (float)my, (float)mw, (float)mh, 32.0f, bg);
  cv_ring((float)mx + 72.0f, (float)my + 96.0f, 18.0f, 3.0f, edge);
  app_text(mx + 108, my + 76, "应用出错", 32, text);
  const char *msg = g_app.vm.errbuf;
  int y = my + 180;
  char tmp[40];
  const char *p = msg;
  while (*p && y < my + mh - 250) {
    int n = 0;
    while (*p && n < 32) tmp[n++] = *p++;
    tmp[n] = 0;
    cv_text(mx + 56, y, tmp, (u32)n, 16, text);
    y += 34;
  }
  char line[128];
  int n = 0;
  const char *pre = "位置: 第 ";
  while (*pre) line[n++] = *pre++;
  char nb[16]; int nn = 0; u32 v = g_app.vm.err_line;
  if (v == 0) nb[nn++] = '0';
  while (v) { nb[nn++] = (char)('0' + v % 10); v /= 10; }
  while (nn) line[n++] = nb[--nn];
  const char *post = " 行";
  while (*post) line[n++] = *post++;
  if (g_app.vm.err_fn[0]) {
    const char *ps = " · 函数 ";
    while (*ps) line[n++] = *ps++;
    const char *fn = g_app.vm.err_fn;
    while (*fn && n < 120) line[n++] = *fn++;
  }
  line[n] = 0;
  cv_text(mx + 56, my + mh - 160, line, (u32)n, 16, dim);
  app_text(mx + 56, my + mh - 104, "已停止运行 · 详情见 logdump 日志", 16, dim);
}
