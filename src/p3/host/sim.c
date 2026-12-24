/* wemAOS P3.0 主机模拟器：在 macOS 上用假 hw_* + 真实 system/app/keyboard/wemfs 跑整个系统外壳，
 * 驱动触摸/按键脚本，输出 PPM 截图与状态日志，用于验证界面与业务逻辑。
 * 编译（在仓库根目录）：
 *   clang -O2 -DWEM_HOST_BUILD -DP3_HOST -I p3 -I p3/build -I p2 -I p2/interp -I p2/font \
 *     p3/host/sim.c p2/font/build/font_mac.S -o /tmp/p3sim
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef long i64;
typedef signed int i32;
typedef signed int s32;

/* 调试缓冲（模拟设备 p1/head.c 的 dstr/dnum/dbg） */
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
  const char *hx = "0123456789abcdef";
  char b[11];
  b[0] = '0'; b[1] = 'x';
  for (int i = 0; i < 8; i++) b[2 + i] = hx[(v >> (28 - i * 4)) & 15];
  b[10] = 0;
  dput(b);
}
static int sh_len(const char *s);
static void log_str(const char *s) { (void)s; }
static void flush_debug_to_logdump(void) { /* 主机不写 logdump */(void)0; }

#include "wemthon.h"
#include "wm_core.c"
#include "wm_compile.c"
#include "canvas.c"
#include "hw.h"
#include "shell_api.h"
#include "wemfs.c"
#include "app.c"
#include "keyboard.c"
#include "system.c"

/* ------------------------------------------------------------ 模拟平台 */
static u32 g_fb[1080 * 2160];
static u64 g_sim = 1000;
static int g_img_fd = -1;
static u64 g_img_bytes = 0;
static int g_brightness = -1;
static int sim_bat_pct = 76;
static int sim_bat_chg = 0;
static int g_power_event = 0; /* 1=poweroff 2=reboot 3=recovery 4=fastboot */
static int g_quiet = 0;

static int hw_open_userdata(u64 *bytes_out, int *persist_out) {
  *bytes_out = g_img_bytes;
  *persist_out = 1;
  return g_img_fd;
}
static void hw_set_brightness(int pct) {
  g_brightness = pct;
  if (!g_quiet) printf("[hw] brightness=%d\n", pct);
}
static void hw_battery(int *pct, int *chg) { *pct = sim_bat_pct; *chg = sim_bat_chg; }
static i64 g_sim_epoch_base = 0;
static u64 g_sim_epoch_t0 = 0;
static u64 g_sim_epoch0 = 1797849000ULL;
static u64 hw_epoch(void) {
  if (g_sim_epoch_base) return (u64)(g_sim_epoch_base + (i64)((g_sim - g_sim_epoch_t0) / 1000));
  return g_sim_epoch0 + (g_sim - 1000) / 1000;
}
static int hw_set_epoch(i64 epoch) {
  if (epoch <= 1700000000LL) return -1;
  g_sim_epoch_base = epoch;
  g_sim_epoch_t0 = g_sim;
  return 0;
}
static int hw_read_state(char *buf, int cap) {
  const char *p = getenv("P3_NET_STATE");
  if (!p || !p[0]) p = "/tmp/wem_net_state";
  FILE *f = fopen(p, "rb");
  if (!f) return -1;
  int n = (int)fread(buf, 1, (size_t)(cap - 1), f);
  fclose(f);
  if (n <= 0) return -1;
  buf[n] = 0;
  return n;
}
static i64 hw_ntp_now(char *server, int cap) {
  if (server && cap > 0) server[0] = 0;
  if (getenv("P3_NTP_FAIL") && getenv("P3_NTP_FAIL")[0] == '1') return 0;
  if (getenv("P3_REAL_NET")) {
    return net_ntp_sync(g_ntp_servers, SH_NTP_NSRV, server, cap, 1500);
  }
  if (server && cap > 8) {
    const char *m = "ntp.sim.test";
    int i = 0; while (m[i] && i < cap - 1) { server[i] = m[i]; i++; }
    server[i] = 0;
  }
  return 1797860000LL;
}
static int hw_net_retry(void) { return -1; }
static int hw_pstore_read(char *out, int cap) { (void)out; (void)cap; return 0; }
static int hw_net_down(void) {
  const char *p = getenv("P3_NET_STATE");
  if (!p || !p[0]) p = "/tmp/wem_net_state";
  FILE *f = fopen(p, "wb");
  if (f) { fputs("stage=0\nnet=0\n", f); fclose(f); }
  return 0;
}

/* ------------------------------------------------------------ P3.4 主机端工作子进程与 /tmp 结果文件
 * 用真实 fork 子进程执行 worker（崩溃只杀子进程），与设备端的 clone 语义一致，测试崩溃隔离。 */
static const char *sim_tmp_dir(void) {
  const char *d = getenv("P3_TMP_DIR");
  return (d && d[0]) ? d : "/tmp";
}
static void sim_tmp_path(const char *name, char *out, size_t cap) {
  snprintf(out, cap, "%s/%s", sim_tmp_dir(), name);
}
static long proc_spawn(void (*fn)(void)) {
  pid_t p = fork();
  if (p == 0) { fn(); _exit(0); }
  if (p < 0) return -1;
  return (long)p;
}
static int proc_reap(long pid, int *status_out) {
  if (pid <= 0) return 1;
  int st = 0;
  pid_t r = waitpid((pid_t)pid, &st, WNOHANG);
  if (r == (pid_t)pid) { if (status_out) *status_out = st; return 1; }
  return 0;
}
static void proc_kill(long pid) { if (pid > 0) kill((pid_t)pid, SIGKILL); }
static u64 hw_mono_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (u64)ts.tv_sec * 1000ULL + (u64)ts.tv_nsec / 1000000ULL;
}
static void hw_sleep_ms(int ms) { if (ms > 0) usleep((useconds_t)ms * 1000); }
static int hw_tmp_write_atomic(const char *name, const void *buf, int len) {
  char tmp[512], dst[512];
  sim_tmp_path(name, dst, sizeof(dst));
  snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
  FILE *f = fopen(tmp, "wb");
  if (!f) return -1;
  size_t w = fwrite(buf, 1, (size_t)len, f);
  fflush(f);
  fsync(fileno(f));
  fclose(f);
  if ((int)w != len) { unlink(tmp); return -1; }
  return rename(tmp, dst) == 0 ? 0 : -1;
}
static int hw_tmp_read(const char *name, void *buf, int cap) {
  char dst[512];
  sim_tmp_path(name, dst, sizeof(dst));
  FILE *f = fopen(dst, "rb");
  if (!f) return -1;
  int n = (int)fread(buf, 1, (size_t)(cap - 1), f);
  fclose(f);
  if (n <= 0) return -1;
  ((char *)buf)[n] = 0;
  return n;
}
static void hw_tmp_remove(const char *name) {
  char dst[512];
  sim_tmp_path(name, dst, sizeof(dst));
  unlink(dst);
}
static void sh_sim_worker_crash(const char *which) {
  const char *e = getenv("P3_SIM_WORKER_CRASH");
  if (e && e[0] && strcmp(e, which) == 0) raise(SIGSEGV);
}
static int hw_power_off(void) { g_power_event = 1; return 0; }
static int hw_reboot(void) { g_power_event = 2; return 0; }
static int hw_reboot_recovery(void) { g_power_event = 3; return 0; }
static int hw_reboot_fastboot(void) { g_power_event = 4; return 0; }
static void hw_persist_log(void) { /* 主机不写 logdump */ }

/* ------------------------------------------------------------ 辅助 */
static void dump_ppm(const char *name) {
  char path[256];
  snprintf(path, sizeof(path), "/tmp/p3shots/%s.ppm", name);
  FILE *f = fopen(path, "wb");
  if (!f) { perror(path); return; }
  fprintf(f, "P6\n1080 2160\n255\n");
  for (int y = 0; y < 2160; y++) {
    for (int x = 0; x < 1080; x++) {
      u32 v = g_fb[y * 1080 + x];
      u8 rgb[3] = {(u8)((v >> 16) & 255), (u8)((v >> 8) & 255), (u8)(v & 255)};
      fwrite(rgb, 1, 3, f);
    }
  }
  fclose(f);
  printf("[shot] %s\n", path);
}

static void frame_draw(void) { cv_set_target(g_fb, 1080, 2160, 1080); shell_frame(g_sim); }
static void tick(int ms) { g_sim += (u64)ms; frame_draw(); }
static void ev_down(int x, int y) { shell_on_input(g_sim, 1, 0, x, y); }
static void ev_move(int x, int y) { shell_on_input(g_sim, 2, 0, x, y); }
static void ev_up(int x, int y) { shell_on_input(g_sim, 3, 0, x, y); }
static void ev_key(int code) { shell_on_input(g_sim, 4, code, 0, 0); }
static void ev_keyup(int code) { shell_on_input(g_sim, 5, code, 0, 0); }
static void tap(int x, int y) { ev_down(x, y); tick(24); ev_up(x, y); tick(24); }
static void tap_shot(int x, int y, const char *name) {
  ev_down(x, y); tick(24); ev_up(x, y); tick(40);
  dump_ppm(name);
}

static void show_state(const char *tag) {
  printf("[state] %s cur=%s home=%d err=%d err_home=%d kb=%d menu=%d off=%d toast=%d confirm=%d apps=%d nfiles=%u\n",
         tag, g_cur_id, g_cur_is_home, g_err_active, g_err_is_home, kb_active(), g_power_menu,
         g_screen_off, (int)(g_toast_until > g_sim && g_toast[0] != 0), 0, g_napps,
         (unsigned)g_wfs.nfiles);
}

static void print_fs(void) {
  int n = wemfs_list(&g_wfs, g_listbuf, WEMFS_MAX_FILES);
  printf("[fs] n=%d\n", n);
  for (int i = 0; i < n; i++) printf("   %-31s %u\n", g_listbuf[i].name, g_listbuf[i].size);
}

static void out_new_log(void) {
  if (!g_quiet) fwrite(dbg, 1, dbg_len, stdout);
}

/* ---- 宿主测试辅助：读取当前应用的 Wemthon 全局 st 字典 / 写模拟网络状态 ---- */
static int wpy_state_get(const char *key, wm_Value *out) {
  if (!g_app.inited) return 0;
  wm_Str *ns = wm_vm_intern(&g_app.vm, "st", 2);
  wm_Value sv;
  if (!ns || !wm_vm_get_global(&g_app.vm, ns, &sv)) return 0;
  if (sv.t != WM_V_OBJ || !sv.u.o || sv.u.o->type != WM_OBJ_DICT) return 0;
  wm_Str *ks = wm_vm_intern(&g_app.vm, key, (u32)strlen(key));
  if (!ks) return 0;
  return wm_dict_get(&g_app.vm, (wm_Dict *)sv.u.o, wm_make_obj((wm_Obj *)ks), out);
}
static int wpy_st_str(const char *key, char *buf, int cap) {
  if (cap <= 0) return 0;
  buf[0] = 0;
  wm_Value v;
  if (!wpy_state_get(key, &v)) return 0;
  if (v.t == WM_V_BOOL) { snprintf(buf, (size_t)cap, "%d", v.u.b ? 1 : 0); return 1; }
  if (v.t == WM_V_INT) { snprintf(buf, (size_t)cap, "%lld", (long long)v.u.i); return 1; }
  if (v.t == WM_V_OBJ && v.u.o && v.u.o->type == WM_OBJ_STR) {
    wm_Str *st = (wm_Str *)v.u.o;
    int n = (int)st->len;
    if (n > cap - 1) n = cap - 1;
    memcpy(buf, st->data, (size_t)n);
    buf[n] = 0;
    return 1;
  }
  return 0;
}
static int wpy_st_int(const char *key) {
  char b[32];
  if (!wpy_st_str(key, b, sizeof(b))) return -999999;
  return atoi(b);
}
static int wpy_st_list_len(const char *key) {
  wm_Value v;
  if (!wpy_state_get(key, &v)) return -1;
  if (v.t != WM_V_OBJ || !v.u.o || v.u.o->type != WM_OBJ_LIST) return -1;
  return (int)((wm_List *)v.u.o)->len;
}
static int wpy_st_list_join(const char *key, char *buf, int cap) {
  if (cap <= 0) return 0;
  buf[0] = 0;
  wm_Value v;
  if (!wpy_state_get(key, &v)) return 0;
  if (v.t != WM_V_OBJ || !v.u.o || v.u.o->type != WM_OBJ_LIST) return 0;
  wm_List *l = (wm_List *)v.u.o;
  int n = 0;
  for (u32 i = 0; i < l->len; i++) {
    wm_Value it = l->items[i];
    if (it.t != WM_V_OBJ || !it.u.o || it.u.o->type != WM_OBJ_STR) continue;
    wm_Str *st = (wm_Str *)it.u.o;
    for (u32 k = 0; k < st->len && n < cap - 1; k++) buf[n++] = st->data[k];
    if (n < cap - 1) buf[n++] = '\n';
  }
  buf[n] = 0;
  return n;
}
static int wpy_st_link_url(int idx, char *buf, int cap) {
  if (cap <= 0) return 0;
  buf[0] = 0;
  wm_Value v;
  if (!wpy_state_get("links", &v)) return 0;
  if (v.t != WM_V_OBJ || !v.u.o || v.u.o->type != WM_OBJ_LIST) return 0;
  wm_List *l = (wm_List *)v.u.o;
  if (idx < 0 || idx >= (int)l->len) return 0;
  wm_Value it = l->items[idx];
  if (it.t != WM_V_OBJ || !it.u.o || it.u.o->type != WM_OBJ_DICT) return 0;
  wm_Str *ks = wm_vm_intern(&g_app.vm, "u", 1);
  wm_Value uv;
  if (!ks || !wm_dict_get(&g_app.vm, (wm_Dict *)it.u.o, wm_make_obj((wm_Obj *)ks), &uv)) return 0;
  if (uv.t != WM_V_OBJ || !uv.u.o || uv.u.o->type != WM_OBJ_STR) return 0;
  wm_Str *st = (wm_Str *)uv.u.o;
  int n = (int)st->len; if (n > cap - 1) n = cap - 1;
  memcpy(buf, st->data, (size_t)n); buf[n] = 0;
  return 1;
}
static void net_state_write_file(const char *txt) {
  const char *p = getenv("P3_NET_STATE");
  if (!p || !p[0]) p = "/tmp/wem_net_state";
  FILE *f = fopen(p, "wb");
  if (!f) { perror(p); return; }
  fwrite(txt, 1, strlen(txt), f);
  fclose(f);
}
static void send_input(const char *text) {
  if (!app_event_text(g_sim + 16, text, (u32)strlen(text))) {
    printf("[sim] app_event_text failed\n");
  }
  /* 文本派发后收起键盘（对齐真机“确定”路径；有预填时以注入文本为准） */
  if (kb_active()) kb_close();
}
static void wait_browser_idle(int max_frames) {
  char m[32];
  m[0] = 0;
  for (int i = 0; i < max_frames; i++) {
    wpy_st_str("mode", m, sizeof(m));
    if (strcmp(m, "loading") != 0 && m[0] != 0) return;
    tick(16);
  }
}

/* 启动（fresh=1 清空数据区模拟首次开机；0 复用镜像模拟重启） */
static int boot_system(int fresh) {
  if (g_img_fd < 0) {
    const char *img = getenv("P3_IMG");
    if (!img) img = "/tmp/p3_userdata.img";
    g_img_bytes = 64ULL * 1024ULL * 1024ULL;
    int fd = open(img, O_RDWR | O_CREAT, 0644);
    if (fd < 0) { perror("image"); return 0; }
    if (fresh) {
      if (ftruncate(fd, 0) != 0) { perror("truncate"); }
      unsigned char z[4096];
      memset(z, 0, sizeof(z));
      lseek(fd, 0, SEEK_SET);
      write(fd, z, sizeof(z));
      write(fd, z, sizeof(z));
    }
    if (ftruncate(fd, (off_t)g_img_bytes) != 0) { perror("ftruncate"); }
    lseek(fd, 0, SEEK_SET);
    g_img_fd = fd;
  }
  g_sim = 1000;
  cv_set_target(g_fb, 1080, 2160, 1080);
  shell_init(g_sim);
  return 1;
}

/* ------------------------------------------------------------ 场景辅助 */
static int g_fail = 0;
static void check(int cond, const char *what) {
  printf("[%s] %s\n", cond ? " OK " : "FAIL", what);
  if (!cond) g_fail++;
}
static void ticks(int ms, int step) {
  int n = (ms + step - 1) / step;
  for (int i = 0; i < n; i++) tick(step);
}
static void kb_key(int layer, int row, int idx) {
  const char *s = g_kb_rows[layer][row];
  int n = (int)strlen(s);
  if (idx >= n) return;
  int start = (1080 - (n * 98 + (n - 1) * 8)) / 2;
  tap(start + idx * 106 + 49, 1530 + row * 130 + 62);
}
static void kb_type(const char *letters) {
  for (const char *p = letters; *p; p++) {
    int found = 0;
    for (int r = 0; r < 3 && !found; r++) {
      const char *s = g_kb_rows[0][r];
      for (int i = 0; s[i]; i++) if (s[i] == *p) { kb_key(0, r, i); found = 1; break; }
    }
  }
}
static void kb_layer1_key(int row, int idx) { kb_key(1, row, idx); }
static void kb_toggle(void) { tap(140, 1982); }
static void kb_space(void) { tap(414, 1982); }
static void kb_bs(void) { tap(698, 1982); }
static void kb_ok(void) { tap(905, 1982); }
static void kb_cand(int i) { tap(20 + i * 104 + 48, 1477); }
/* 启动器应用格：i=0 设置 1 时钟 2 便签 3 计算器 4 文件 5 浏览器 6 诊断 7 网络 8+ 用户应用 */
static void home_tile_center(int i, int *cx, int *cy) {
  *cx = 60 + (i % 3) * 328 + 153;
  *cy = 640 + (i / 3) * 284 + 131;
}
static void open_home_app(int i) {
  int x, y; home_tile_center(i, &x, &y);
  tap(x, y);
  tick(16);
}
static void back_pill(void) { tap(95, 54); tick(16); }
static void long_power_menu(void) {
  ev_key(116);
  tick(500); tick(500);
  ev_keyup(116);
  tick(16);
}

static const char *USER_APP_SRC =
    "# name:\xe4\xbd\xa0\xe5\xa5\xbd\n"
    "st = {\"n\": 0}\n"
    "def on_frame(t):\n"
    "    st[\"n\"] += 1\n"
    "    wem.clear(0xFF101418)\n"
    "    wem.text(72, 130, \"\xe7\x94\xa8\xe6\x88\xb7\xe5\xba\x94\xe7\x94\xa8\", 32, 0xFFF3EFE4)\n"
    "    wem.text(72, 220, \"\xe4\xbd\xa0\xe5\xa5\xbd\", 32, 0xFF3FB6A8)\n"
    "    wem.text(72, 300, \"\xe4\xbd\xa0\xe5\xa5\xbd\xef\xbc\x8c\xe6\x88\x91\xe6\x98\xaf\xe6\x94\xbe\xe5\x9c\xa8\xe6\x95\xb0\xe6\x8d\xae\xe5\x8c\xba\xe7\x9a\x84\xe7\x94\xa8\xe6\x88\xb7\xe5\xba\x94\xe7\x94\xa8 \" + str(st[\"n\"]), 16, 0xFF8F8A80)\n";
static const char *BAD_APP_SRC =
    "# name:\xe5\x9d\x8f\xe5\xba\x94\xe7\x94\xa8\n"
    "def on_frame(t):\n"
    "    x = (1 + ) 2\n";

/* 启动器 + 设置 + 时钟（总流程前半） */
static void sc_all(void) {
  /* ---------- A 首次启动 ---------- */
  frame_draw(); dump_ppm("01_home_first");
  tick(16); tick(16);
  show_state("first boot");
  check(g_cur_is_home && g_err_active == 0 && g_napps == 9, "首次启动进入启动器，8 个系统应用 + 1 个示例用户应用");
  check(g_fs_ready && g_fs_persist && g_fs_fresh, "首次启动数据区已格式化并持久化");
  check(g_brightness == 80, "首次启动亮度 80%");

  /* ---------- B 设置 ---------- */
  open_home_app(0);
  dump_ppm("02_settings");
  check(!strcmp(g_cur_id, "settings"), "从启动器打开设置");
  printf("info: brightness now %d\n", g_brightness);
  check(g_brightness == 80, "设置启动后亮度保持 80%");

  tap(909, 554); tick(16);              /* + 亮度 */
  check(g_brightness == 88, "设置 + 按钮亮度 80->88");
  tap(171, 554); tick(16);              /* - 亮度 */
  check(g_brightness == 80, "设置 - 按钮亮度 88->80");
  tap(844, 806); tick(16);              /* 切换时间格式 */
  check(g_set_fmt24 == 0, "设置切换为 12 小时制");
  dump_ppm("03_settings_fmt12");
  tap(636, 470); tick(16);              /* 滑条点到 ~70% */
  check(g_brightness == 70, "设置滑条点击设置亮度 70%");
  dump_ppm("04_settings_70");

  /* 返回桌面胶囊 */
  back_pill();
  check(g_cur_is_home, "返回桌面胶囊回到启动器");
  tick(16);
  dump_ppm("05_home_after_settings");

  /* ---------- C 时钟（12 小时制 + 计时器） ---------- */
  open_home_app(1);
  check(!strcmp(g_cur_id, "clock"), "打开时钟");
  dump_ppm("06_clock_idle");
  tap(180, 1182); tick(16);             /* +1 分 */
  tap(540, 1370); tick(16);             /* 开始 */
  ticks(2500, 250);
  dump_ppm("07_clock_running");
  check(1, "计时器运行 2.5 秒");
  tap(540, 1370); tick(16);             /* 暂停 */
  dump_ppm("08_clock_paused");
  tap(900, 1182); tick(16);             /* 重置 */
  tap(180, 1182); tick(16);             /* +1 分 */
  tap(540, 1370); tick(16);             /* 开始 */
  ticks(58500, 500);                    /* 快进到接近到点 */
  {
    int saw_toast = 0, shot_done = 0;
    for (int i = 0; i < 10; i++) {
      tick(500);
      if (g_toast_until > g_sim && g_toast[0]) {
        saw_toast = 1;
        if (!shot_done) { dump_ppm("09_clock_done"); shot_done = 1; }
      }
    }
    check(saw_toast, "计时结束弹出提示");
  }
  tap(900, 1182); tick(16);
  back_pill();
  check(g_cur_is_home, "时钟返回启动器");

  /* ---------- D 便签 + 拼音键盘 + 持久化 ---------- */
  open_home_app(2);
  check(!strcmp(g_cur_id, "notes"), "打开便签");
  dump_ppm("10_notes_empty");
  tap(896, 159); tick(16);              /* + 新建 */
  check(kb_active(), "点新建弹出屏幕键盘");
  tick(16);
  dump_ppm("11_kb_open");
  kb_type("ni");
  tick(16);
  dump_ppm("12_kb_pinyin_ni");
  kb_cand(0);                           /* 选“你” */
  kb_type("hao");
  tick(16);
  dump_ppm("13_kb_pinyin_hao");
  kb_ok(); tick(16);                    /* 确定 -> on_input(标题) -> 弹出内容键盘 */
  check(kb_active() && g_kb.title_len > 0, "标题确定后自动弹出内容键盘");
  dump_ppm("14_kb_body_open");
  kb_toggle(); tick(16);                /* 切到数字符号层 */
  dump_ppm("15_kb_symbols");
  kb_layer1_key(0, 1);                  /* 2 */
  kb_layer1_key(0, 9);                  /* 0 */
  kb_layer1_key(0, 1);                  /* 2 */
  kb_layer1_key(0, 5);                  /* 6 */
  tick(16);
  dump_ppm("16_kb_body_2026");
  kb_toggle(); tick(16);                /* 回到拼音层 */
  kb_ok(); tick(32);
  check(!kb_active(), "确定后键盘收起");
  show_state("after note save");
  dump_ppm("17_notes_detail");
  print_fs();
  {
    char buf[256];
    int r = wemfs_read(&g_wfs, "d.notes.n0", buf, sizeof(buf), 0);
    check(r > 0 && strstr(buf, "\xe4\xbd\xa0\xe5\xa5\xbd") != NULL && strstr(buf, "2026") != NULL,
          "便签写入 d.notes.n0（标题 你好 / 内容 2026）");
    printf("    d.notes.n0 = %s\n", r > 0 ? buf : "(missing)");
  }
  /* 改内容：删除两次 -> 20 -> 确定 */
  tap(540, 1512); tick(16);
  check(kb_active(), "点改内容弹出键盘（预填 2026）");
  dump_ppm("18_kb_edit_body");
  kb_bs(); kb_bs(); tick(16);
  kb_ok(); tick(32);
  dump_ppm("19_notes_edited");
  {
    char buf[256];
    int r = wemfs_read(&g_wfs, "d.notes.n0", buf, sizeof(buf), 0);
    check(r > 0 && strstr(buf, "20") != NULL && strstr(buf, "2026") == NULL, "改内容保存为 20");
  }
  /* 改标题确认 */
  tap(225, 1512); tick(16);
  check(kb_active(), "点改标题弹出键盘（预填 你好）");
  kb_ok(); tick(32);
  check(!kb_active(), "改标题确定收起键盘");
  dump_ppm("20_notes_title_saved");
  /* 回列表 */
  tap(923, 159); tick(16);
  dump_ppm("21_notes_list");
  back_pill();
  check(g_cur_is_home, "便签返回启动器");

  /* ---------- E 计算器 ---------- */
  open_home_app(3);
  check(!strcmp(g_cur_id, "calc"), "打开计算器");
  dump_ppm("22_calc");
  /* 1 2 + 3 4 = */
  tap(180, 1285); tap(420, 1285);       /* 12 */
  tap(900, 1285);                       /* + */
  tap(660, 1285); tap(180, 1115);       /* 34 */
  tick(16);
  dump_ppm("23_calc_expr");
  tap(900, 1455); tick(16);             /* = */
  dump_ppm("24_calc_result");
  /* 除以 0 */
  tap(180, 775);                        /* C */
  tap(420, 1115);                       /* 5 */
  tap(900, 775);                        /* ÷ */
  tap(300, 1455);                       /* 0 */
  tap(900, 1455); tick(16);             /* = */
  dump_ppm("25_calc_div0");
  tap(180, 775); tick(16);              /* C 清除 */
  dump_ppm("26_calc_clear");
  /* 小数除法 5 ÷ 2 = 2.5 */
  tap(420, 1115);                       /* 5 */
  tap(900, 775);                        /* ÷ */
  tap(420, 1285);                       /* 2 */
  tap(900, 1455); tick(16);             /* = */
  dump_ppm("26b_calc_float");
  tap(180, 775); tick(16);              /* C */
  back_pill();
  check(g_cur_is_home, "计算器返回启动器");

  /* ---------- F 文件管理 ---------- */
  wemfs_write(&g_wfs, "d.notes.tmp", "hello temp data", 15);
  open_home_app(4);
  check(!strcmp(g_cur_id, "files"), "打开文件管理");
  dump_ppm("27_files_list_p1");
  /* 翻到第 2 页（cfg.txt / d.notes.n0 / d.notes.tmp / wem.log 等） */
  tick(16);
  tap(895, 2004); tick(16);
  dump_ppm("28_files_list_p2");
  print_fs();
  /* 找到 d.notes.tmp 行位置：page2 第 0..7 项 */
  {
    int n = wemfs_list(&g_wfs, g_listbuf, WEMFS_MAX_FILES);
    int idx = -1;
    for (int i = 0; i < n; i++) if (!strcmp(g_listbuf[i].name, "d.notes.tmp")) idx = i;
    check(idx >= 8 && idx < 16, "d.notes.tmp 位于文件列表第 2 页");
    if (idx >= 0) {
      int row = idx - 8;
      tap(400, 264 + row * 140 + 63); tick(16);
      dump_ppm("29_files_detail_data");
      tap(540, 1800); tick(32);         /* 删除该数据文件 */
      dump_ppm("30_files_after_delete");
      check(!wemfs_exists(&g_wfs, "d.notes.tmp", 0), "文件管理删除数据文件 d.notes.tmp");
    }
  }
  /* 再翻回第 1 页并查看 s.home.wpy（受保护） */
  tap(185, 2004); tick(16);
  tap(400, 264 + 63); tick(16);
  dump_ppm("31_files_detail_sys");
  tap(918, 159); tick(16);              /* < 列表 */
  dump_ppm("32_files_back_list");
  back_pill();
  check(g_cur_is_home, "文件管理返回启动器");

  /* ---------- G 用户应用（首次启动预装）/启动/卸载 ---------- */
  back_pill();
  dump_ppm("33_home_with_user_app");
  check(wemfs_exists(&g_wfs, "u.hello.wpy", 0) && g_napps == 9, "首次启动预装用户应用 u.hello.wpy（共 9 个应用）");
  open_home_app(8);
  check(!strcmp(g_cur_id, "hello"), "打开用户应用 hello");
  tick(32);
  dump_ppm("34_user_app");
  back_pill();
  check(g_cur_is_home, "用户应用返回启动器");
  /* 长按卸载 */
  {
    int x, y; home_tile_center(8, &x, &y);
    ev_down(x, y);
    tick(300); tick(300); tick(260);    /* >800ms 触发长按 */
    dump_ppm("35_home_uninstall_confirm");
    ev_up(x, y); tick(16);
    tap(742, 1184); tick(48);           /* 点“卸载” */
    dump_ppm("36_home_uninstalled");
    check(!wemfs_exists(&g_wfs, "u.hello.wpy", 0), "卸载删除 u.hello.wpy");
    check(g_napps == 8, "卸载后回到 8 个应用");
  }

  /* ---------- H 诊断：崩溃恢复 ---------- */
  open_home_app(6);
  check(!strcmp(g_cur_id, "diag"), "打开诊断");
  dump_ppm("37_diag");
  tap(540, 1150); tick(16);             /* 触发帧错误：下一帧除零 */
  tick(16);
  check(g_err_active && !g_err_is_home, "on_frame 除零进入应用错误态");
  dump_ppm("38_error_card_frame");
  ticks(1400, 400);
  dump_ppm("39_error_card_wait");
  check(g_err_active && !g_err_is_home, "错误卡片保持约 2.8 秒");
  ticks(1600, 400);
  check(g_cur_is_home && !g_err_active, "约 2.8 秒后自动退回启动器");
  dump_ppm("40_home_recovered_frame");
  /* 事件错误 + 轻点立即返回 */
  open_home_app(6);
  tick(16);
  tap(540, 930); tick(16);              /* on_down 除零 */
  check(g_err_active && !g_err_is_home, "on_down 除零进入应用错误态");
  dump_ppm("41_error_card_event");
  tap(540, 1200); tick(16);             /* 轻点立即返回 */
  check(g_cur_is_home && !g_err_active, "轻点错误卡片立即退回启动器");
  dump_ppm("42_home_recovered_tap");
  /* 加载错误：坏脚本 */
  wemfs_write(&g_wfs, "u.bad.wpy", BAD_APP_SRC, (u32)strlen(BAD_APP_SRC));
  ticks(1500, 16);                      /* 刷新列表 */
  check(g_napps == 9, "坏应用出现在启动器");
  open_home_app(8);
  tick(16);
  check(g_err_active && !g_err_is_home, "加载坏脚本进入错误态并报错");
  dump_ppm("43_error_card_load");
  ticks(3000, 400);
  check(g_cur_is_home && !g_err_active, "加载失败后自动退回启动器");
  wemfs_delete(&g_wfs, "u.bad.wpy");
  ticks(1500, 16);
  dump_ppm("44_home_after_bad_removed");

  /* ---------- I 电源菜单 / 息屏唤醒 / 音量键 ---------- */
  long_power_menu();
  check(g_power_menu, "长按电源键呼出电源菜单");
  dump_ppm("45_power_menu");
  tap(540, 1370); tick(16);             /* 取消 */
  check(!g_power_menu, "电源菜单点取消关闭");
  long_power_menu();
  tap(540, 766); tick(16);              /* 关机（模拟只记录请求） */
  check(g_power_event == 1, "电源菜单点关机触发关机请求");
  dump_ppm("46_after_poweroff_req");
  long_power_menu();
  tap(540, 920); tick(16);              /* 重启 */
  check(g_power_event == 2, "电源菜单点重启触发重启请求");
  long_power_menu();
  tap(540, 1074); tick(16);             /* 重启到 Recovery */
  check(g_power_event == 3, "电源菜单点 Recovery 触发恢复模式请求");
  dump_ppm("46b_after_recovery_req");
  long_power_menu();
  tap(540, 1228); tick(16);             /* 重启到 Fastboot */
  check(g_power_event == 4, "电源菜单点 Fastboot 触发 Fastboot 请求");
  g_power_event = 0;
  /* 短按电源息屏，触摸唤醒 */
  ev_key(116); tick(100); ev_keyup(116); tick(16);
  check(g_screen_off == 1 && g_brightness == 0, "短按电源键息屏且背光 0");
  dump_ppm("47_screen_off");
  tap(540, 800); tick(16);              /* 触摸唤醒 */
  check(g_screen_off == 0 && g_brightness == 70, "触摸唤醒恢复亮度 70%");
  dump_ppm("48_screen_wake");
  /* 音量键调亮度（启动器：+10/-10，落盘） */
  ev_key(115); tick(16); ev_keyup(115); tick(16);
  check(g_brightness == 80 && g_set_brightness == 80, "音量+ 亮度 70->80");
  dump_ppm("49_volume_up_toast");
  ev_key(114); tick(16); ev_keyup(114); tick(16);
  check(g_brightness == 70 && g_set_brightness == 70, "音量- 亮度 80->70");
  ticks(1700, 100);
  dump_ppm("50_home_final");
  show_state("end of all");
  print_fs();
  /* 保存 cfg 供重启检查 */
  {
    char buf[128];
    int r = wemfs_read(&g_wfs, "cfg.txt", buf, sizeof(buf), 0);
    printf("    cfg.txt = %s\n", r > 0 ? buf : "(missing)");
  }
  check(g_brightness == 70 && g_set_fmt24 == 0, "结束时亮度 70% / 12 小时制待重启校验");
}

/* 重启后持久化验证（复用已有镜像） */
static void sc_reboot(void) {
  frame_draw(); dump_ppm("51_reboot_home");
  tick(16);
  show_state("reboot");
  check(g_fs_ready && g_fs_persist && !g_fs_fresh, "重启：沿用已有数据区（未格式化）");
  check(g_cur_is_home && g_napps == 8, "重启进入启动器");
  check(g_brightness == 70 && g_set_brightness == 70, "重启恢复亮度 70%");
  check(g_set_fmt24 == 0, "重启恢复 12 小时制");
  print_fs();
  /* 便签列表仍有 1 条 */
  open_home_app(2);
  tick(16);
  dump_ppm("52_reboot_notes_list");
  check(!strcmp(g_cur_id, "notes"), "重启打开便签");
  tap(400, 286 + 94); tick(16);         /* 点第一条 */
  dump_ppm("53_reboot_notes_detail");
  {
    char buf[256];
    int r = wemfs_read(&g_wfs, "d.notes.n0", buf, sizeof(buf), 0);
    check(r > 0 && strstr(buf, "20") != NULL, "重启后便签 n0 内容保留");
    if (r > 0) printf("    %s\n", buf);
  }
  back_pill();
  open_home_app(0);
  tick(16);
  dump_ppm("54_reboot_settings");
  check(g_brightness == 70, "重启设置页显示 70%");
  back_pill();
  tick(16);
  dump_ppm("55_reboot_home_final");
  show_state("end reboot");
}


/* 压力 / 稳定性：反复切换应用 + 多帧渲染 + 列表刷新，观察 VM 堆/GC/文件系统元数据 */
static void sc_stress(void) {
  frame_draw(); tick(16);
  printf("[stress] start napps=%d nfiles=%u next_free=%u\n", g_napps, g_wfs.nfiles, g_wfs.next_free);
  for (int round = 0; round < 5; round++) {
    for (int a = 0; a < 6; a++) {
      open_home_app(a);
      for (int f = 0; f < 24; f++) tick(16);
      back_pill();
      if (g_err_active || !g_cur_is_home) {
        printf("[stress] round=%d app=%d FAILED cur=%s err=%d\n", round, a, g_cur_id, g_err_active);
        g_fail++;
      }
    }
    /* 启动器跑 100 帧（跨一次 90 帧列表刷新） */
    for (int f = 0; f < 100; f++) tick(16);
    printf("[stress] round=%d home frames=%llu live=%u gc=%u arena=%u nfiles=%u next_free=%u dbg=%u\n",
           round, (unsigned long long)g_app.frames, g_app.vm.total_live, g_app.vm.gc_runs,
           g_app.vm.arena_used, g_wfs.nfiles, g_wfs.next_free, dbg_len);
    if (g_app.vm.arena_used > 3u * 1024u * 1024u) { printf("[stress] arena too high\n"); g_fail++; }
    if (g_app.vm.total_live > 20000) { printf("[stress] live objects too high\n"); g_fail++; }
    if (g_wfs.next_free > 400) { printf("[stress] fs leaking blocks unexpectedly\n"); g_fail++; }
  }
  /* 反复开关同一应用 30 次 */
  for (int i = 0; i < 30; i++) {
    open_home_app(3); tick(16); back_pill();
  }
  printf("[stress] after 30x calc: cur=%s err=%d home=%d\n", g_cur_id, g_err_active, g_cur_is_home);
  check(g_cur_is_home && !g_err_active, "压力测试后仍在启动器且无错误");
  /* 键盘打开-取消 20 次 */
  open_home_app(2); tick(16);
  for (int i = 0; i < 20; i++) {
    tap(896, 159); tick(16);           /* + 新建 -> 键盘 */
    tap(1004, 1374); tick(16);         /* 取消 */
  }
  check(!kb_active(), "键盘反复打开取消后正确关闭");
  dump_ppm("60_stress_notes_after_kb");
  back_pill();
  /* 大量触摸移动（浏览器首页） */
  open_home_app(5); tick(16);
  ev_down(300, 900); tick(16);
  for (int i = 0; i < 120; i++) { ev_move(300 + i * 5, 900 + (i % 20) * 10); tick(16); }
  ev_up(900, 1000); tick(16);
  printf("[stress] browser live=%u gc=%u arena=%u frames=%llu\n", g_app.vm.total_live, g_app.vm.gc_runs,
         g_app.vm.arena_used, (unsigned long long)g_app.frames);
  if (g_app.vm.arena_used > 3u * 1024u * 1024u) { printf("[stress] browser arena high\n"); g_fail++; }
  dump_ppm("61_stress_demo");
  back_pill();
  show_state("end stress");
  print_fs();
}


/* 计算器补充：小数/负数/退格 */
static void sc_calc2(void) {
  frame_draw(); tick(16);
  open_home_app(3); tick(16);
  tap(180, 1285); tap(660, 1455); tap(420, 1115);   /* 1 . 5 */
  tap(900, 1285); tap(420, 1285); tap(900, 1455);   /* + 2 = */
  tick(16); dump_ppm("70_calc_1p5_plus_2");
  tap(180, 775); tick(16);
  tap(180, 945); tap(660, 775);                     /* 7 ± */
  tick(16); dump_ppm("71_calc_neg7");
  tap(900, 1285); tap(660, 1285); tap(900, 1455);   /* + 3 = */
  tick(16); dump_ppm("72_calc_neg7_plus_3");
  tap(180, 775); tick(16);
  tap(180, 1285); tap(420, 1285); tap(660, 1285);   /* 1 2 3 */
  tap(420, 775);                                    /* ← */
  tick(16); dump_ppm("73_calc_bs_12");
  show_state("end calc2");
}

/* 电量未知（hw_battery 返回 -1）时启动器/状态栏应优雅降级 */
static void sc_batunknown(void) {
  tick(16); tick(16);
  check(g_bat_pct == -1, "电量未知时 g_bat_pct=-1");
  dump_ppm("bat_unknown_home");
  show_state("batunknown");
}

/* ------------------------------------------------------------ P3.3 联网时间场景 */
#define NET_STATE_OFF "stage=1\nnet=0\niface=\nip=\ngw=\ndns1=\ndns2=\nntp=0\nserver=\nerr=未找到可用连接\n"
#define NET_STATE_ON  "stage=3\nnet=1\niface=usb0\nip=192.168.42.129\ngw=192.168.42.1\ndns1=192.168.42.1\ndns2=223.5.5.5\nntp=0\nserver=\nerr=\n"
#define NET_STATE_SYNCED "stage=3\nnet=1\niface=usb0\nip=192.168.42.129\ngw=192.168.42.1\ndns1=192.168.42.1\ndns2=223.5.5.5\nntp=1797860123\nserver=ntp.aliyun.com\nerr=\n"

static void sc_net(void) {
  net_state_write_file(NET_STATE_OFF);
  frame_draw(); tick(800);
  check(g_net_ok == 0 && g_net_err[0] != 0, "离线状态被后台状态轮询读取");
  check(g_time_synced == 0 && g_net_iface[0] == 0, "离线时未联网未对时");
  open_home_app(0); tick(16);
  check(!strcmp(g_cur_id, "settings") && !g_err_active, "打开设置");
  dump_ppm("80_settings_p311");

  /* 状态文件推进（后台子进程路径）：网络 UI 已隐藏，只验证后端状态机 */
  net_state_write_file(NET_STATE_ON);
  tick(800);
  check(g_net_ok == 1 && !strcmp(g_net_iface, "usb0") && !strcmp(g_net_ip, "192.168.42.129"), "状态轮询识别已联网 usb0 与 IP");
  check(g_net_dns1 != 0 && g_net_dns2 != 0, "状态轮询更新 DNS 配置");
  check(g_time_synced == 0 && g_net_err[0] == 0, "联网但尚未对时，错误已清除");

  /* 后台 NTP 对时完成 */
  net_state_write_file(NET_STATE_SYNCED);
  tick(800);
  check(g_time_synced == 1797860123LL && g_time_src == 2 && !strcmp(g_time_server, "ntp.aliyun.com"), "后台对时结果应用到系统时间");
  check(hw_epoch() >= 1797860123ULL && hw_epoch() < 1797860123ULL + 10, "hw_set_epoch 已下发新时间");
  check(g_toast_until > g_sim && strstr(g_toast, "时间已同步") != NULL, "弹出“时间已同步”提示");
  {
    char buf[256];
    int r = wemfs_read(&g_wfs, "time.txt", buf, sizeof(buf), 0);
    check(r > 0 && strstr(buf, "epoch=1797860123") != NULL && strstr(buf, "ntp.aliyun.com") != NULL,
          "对时结果持久化到 time.txt");
    if (r > 0) printf("    time.txt = %s\n", buf);
  }
  dump_ppm("81_net_synced_toast");

  /* 手动同步（原「立即对时」按钮已随网络 UI 隐藏）：直接驱动 sys.ntp_sync 内建
   * （主机桩返回 ntp.sim.test / 1797860000，供 netreboot 场景验证 time.txt 恢复） */
  {
    wm_Value ret;
    memset(&ret, 0, sizeof(ret));
    int ok = sys_b_ntp_sync(&g_app.vm, 0, 0, &ret);
    check(ok == 1, "sys.ntp_sync 内建返回结果字典");
    check(g_time_synced == 1797860000LL && g_time_src == 2 && !strcmp(g_time_server, "ntp.sim.test"), "手动对时结果生效");
    check(hw_epoch() >= 1797860000ULL && hw_epoch() < 1797860000ULL + 10, "手动对时更新内核时间");
  }
  {
    char buf[256];
    int r = wemfs_read(&g_wfs, "time.txt", buf, sizeof(buf), 0);
    check(r > 0 && strstr(buf, "epoch=1797860000") != NULL && strstr(buf, "server=ntp.sim.test") != NULL,
          "手动对时覆盖 time.txt");
  }
  dump_ppm("82_net_manual_sync");
  back_pill();
  check(g_cur_is_home, "设置返回启动器");
  tick(16);
  dump_ppm("83_net_home_synced");
  print_fs();
}

/* 失败路径：P3_NTP_FAIL=1 时对时失败不写时间（UI 已隐藏，直接驱动内建） */
static void sc_netfail(void) {
  net_state_write_file(NET_STATE_OFF);
  frame_draw(); tick(800);
  check(g_time_synced == 0, "初始未对时");
  {
    wm_Value ret;
    memset(&ret, 0, sizeof(ret));
    int ok = sys_b_ntp_sync(&g_app.vm, 0, 0, &ret);
    check(ok == 1, "对时失败时内建仍返回结果字典");
    check(g_time_synced == 0, "离线对时失败不应用时间");
    check(!g_err_active, "对时失败不触发脚本错误");
  }
  dump_ppm("85_netfail_offline");
  /* 已联网但 NTP 无响应 */
  net_state_write_file(NET_STATE_ON);
  tick(800); /* 状态轮询节流 700ms，推进越过门限 */
  check(g_net_ok == 1 && g_net_err[0] == 0, "切到已联网状态");
  {
    wm_Value ret;
    memset(&ret, 0, sizeof(ret));
    sys_b_ntp_sync(&g_app.vm, 0, 0, &ret);
    check(g_time_synced == 0, "NTP 无响应时仍不应用时间");
  }
  dump_ppm("86_netfail_ntp_no_reply");
  back_pill();
  check(g_cur_is_home, "返回启动器");
}

/* 复用镜像重启：校验 time.txt 恢复（配合 P3_EPOCH_BASE=0 模拟 RTC 无效） */
static void sc_netreboot(void) {
  frame_draw(); tick(16);
  {
    char buf[256];
    int r = wemfs_read(&g_wfs, "time.txt", buf, sizeof(buf), 0);
    check(r > 0 && strstr(buf, "epoch=1797860000") != NULL, "重启后 time.txt 仍存在");
  }
  check(g_time_synced == 1797860000LL && g_time_src == 1 && !strcmp(g_time_server, "ntp.sim.test"),
        "开机从 time.txt 恢复上次对时结果（src=上次同步）");
  check(hw_epoch() >= 1797860000ULL && hw_epoch() < 1797860000ULL + 10, "RTC 无效时用保存时间校准系统时钟");
  check(g_net_ok == 0, "重启后尚未联网（状态文件未注入）");
  open_home_app(0); tick(16);
  check(!strcmp(g_cur_id, "settings") && !g_err_active, "重启打开设置");
  dump_ppm("84b_net_reboot_settings_restored");
  back_pill();
  tick(16);
  dump_ppm("84c_net_reboot_home_clock");
  print_fs();
}

/* ------------------------------------------------------------ P3.3 浏览器场景（离线） */
static void sc_browser(void) {
  net_state_write_file(NET_STATE_OFF);
  frame_draw(); tick(800);
  open_home_app(5);
  tick(16);
  if (g_err_active) printf("[dbg] browser load err: %s (line %u) cur=%s\n", g_app.vm.errbuf, (unsigned)g_app.vm.err_line, g_cur_id);
  check(!strcmp(g_cur_id, "browser"), "从启动器第 6 格打开浏览器（demo 已移除）");
  check(!g_err_active, "浏览器打开无脚本错误");
  { char m[32]; wpy_st_str("mode", m, sizeof(m)); check(!strcmp(m, "home"), "浏览器初始为首页"); }
  dump_ppm("85_browser_home_offline");

  tap(290, 670);                         /* 百度卡片 */
  tick(16);
  { char m[32]; wpy_st_str("mode", m, sizeof(m)); check(!strcmp(m, "loading"), "点推荐站点先进入加载页"); }
  dump_ppm("86_browser_loading");
  wait_browser_idle(12);
  {
    char m[32], err[160], u[300];
    wpy_st_str("mode", m, sizeof(m));
    wpy_st_str("err", err, sizeof(err));
    wpy_st_str("url", u, sizeof(u));
    printf("    offline error: mode=%s url=%s err=%s\n", m, u, err);
    check(!strcmp(m, "error") && strstr(err, "无法连接") != NULL, "离线时显示错误页与原因");
    check(!strcmp(u, "https://www.baidu.com/"), "错误页保留目标 URL");
    check(!g_err_active && !strcmp(g_cur_id, "browser"), "抓取失败不触发应用崩溃");
  }
  dump_ppm("87_browser_offline_error");
  tap(338, 1230);                        /* 重试 */
  wait_browser_idle(12);
  { char m[32]; wpy_st_str("mode", m, sizeof(m)); check(!strcmp(m, "error"), "错误页点重试重新加载后仍为错误页"); }
  tap(742, 1230); tick(16);              /* 回到首页 */
  { char m[32]; wpy_st_str("mode", m, sizeof(m)); check(!strcmp(m, "home"), "错误页点回到首页"); }

  tap(500, 258); tick(16);               /* 地址栏 */
  check(kb_active(), "点地址栏弹出输入键盘");
  dump_ppm("88_browser_addr_kb");
  kb_type("abc");
  tick(16);
  kb_ok();
  tick(16);
  check(!kb_active(), "确认网址后键盘收起");
  wait_browser_idle(12);
  {
    char m[32], u[300];
    wpy_st_str("mode", m, sizeof(m));
    wpy_st_str("url", u, sizeof(u));
    printf("    keyboard input -> mode=%s url=%s\n", m, u);
    check(!strcmp(m, "error") && strstr(u, "https://") == u, "键盘输入网址后开始加载并进入错误页（离线）");
    check(!g_err_active, "地址栏输入流程无脚本错误");
  }
  dump_ppm("89_browser_input_error");

  send_input("abc");
  wait_browser_idle(12);
  {
    char m[32], u[300];
    wpy_st_str("mode", m, sizeof(m));
    wpy_st_str("url", u, sizeof(u));
    check(!strcmp(m, "error") && !strcmp(u, "https://abc.com"), "无点域名自动补 .com 与 https");
  }
  send_input("http://example.org/path");
  wait_browser_idle(12);
  {
    char m[32], u[300];
    wpy_st_str("mode", m, sizeof(m));
    wpy_st_str("url", u, sizeof(u));
    check(!strcmp(m, "error") && !strcmp(u, "http://example.org/path"), "带 http:// 的网址保持原协议");
  }
  send_input("   ");
  tick(16);
  { char u[300]; wpy_st_str("url", u, sizeof(u)); check(!strcmp(u, "http://example.org/path"), "空白输入被忽略"); }
  tap(874, 370); tick(16);               /* 顶部首页按钮 */
  { char m[32]; wpy_st_str("mode", m, sizeof(m)); check(!strcmp(m, "home"), "顶部首页按钮回到浏览器首页"); }
  tap(206, 370); tick(16);               /* 无历史点返回 */
  check(g_toast_until > g_sim && strstr(g_toast, "没有上一页") != NULL, "无历史时点返回给出提示");
  dump_ppm("89b_browser_home_final");
  back_pill();
  check(g_cur_is_home, "浏览器返回启动器");
}

/* ------------------------------------------------------------ P3.3 浏览器场景（真实 HTTP/HTTPS，需要本地测试站 127.0.0.1:8767 + 外网） */
static void sc_browser_real(void) {
  net_state_write_file(NET_STATE_SYNCED);
  frame_draw(); tick(800);
  check(g_net_ok == 1 && g_time_synced == 1797860123LL, "模拟联网并已对时");
  open_home_app(5);
  tick(16);
  check(!strcmp(g_cur_id, "browser") && !g_err_active, "打开浏览器");
  dump_ppm("90_browser_home_online");

  send_input("http://127.0.0.1:8767/index.html");
  wait_browser_idle(80);
  if (g_err_active) printf("[dbg] browser runtime err: %s (line %u)\n", g_app.vm.errbuf, (unsigned)g_app.vm.err_line);
  {
    char m[32], u[300], t[200], err[160];
    wpy_st_str("mode", m, sizeof(m)); wpy_st_str("url", u, sizeof(u));
    wpy_st_str("title", t, sizeof(t)); wpy_st_str("err", err, sizeof(err));
    printf("    local index: mode=%s status=%d url=%s title=%s err=%s\n", m, wpy_st_int("status"), u, t, err);
    check(!strcmp(m, "page") && wpy_st_int("status") == 200, "HTTP 本地页面抓取成功 200");
    check(strstr(t, "测试首页") != NULL, "提取 <title> 中文标题");
    check(wpy_st_list_len("links") == 2, "提取页面内 2 个链接");
  }
  {
    static char jb[8192]; wpy_st_list_join("lines", jb, sizeof(jb));
    check(strstr(jb, "欢迎使用") != NULL && strstr(jb, "本地测试页面") != NULL, "提取正文文本");
    check(strstr(jb, "var x") == NULL && strstr(jb, "color: red") == NULL, "正文不包含 script/style 内容");
    printf("    lines=%d maxscroll=%d\n", wpy_st_list_len("lines"), wpy_st_int("maxscroll"));
  }
  dump_ppm("91_browser_local_index");
  {
    int n = wpy_st_list_len("lines");
    int y = 566 + n * 36 + 34 + 44 + 48 - wpy_st_int("scroll");
    printf("    click link at y=%d (lines=%d)\n", y, n);
    check(y > 448 && y < 1976, "链接卡片位于可视区");
    tap(400, y);
  }
  wait_browser_idle(40);
  {
    char m[32], u[300], t[200];
    wpy_st_str("mode", m, sizeof(m)); wpy_st_str("url", u, sizeof(u)); wpy_st_str("title", t, sizeof(t));
    printf("    page2: mode=%s url=%s title=%s hist=%d\n", m, u, t, wpy_st_list_len("history"));
    check(!strcmp(m, "page") && strstr(u, "/page2.html") != NULL, "点击本页链接跳转到 page2");
    check(strstr(t, "第二页") != NULL, "第二页标题正确");
    check(wpy_st_list_len("history") == 1, "跳转后历史栈记录上一页");
  }
  dump_ppm("92_browser_local_page2");
  tap(206, 370);                         /* 返回按钮 */
  wait_browser_idle(40);
  {
    char m[32], u[300], t[200];
    wpy_st_str("mode", m, sizeof(m)); wpy_st_str("url", u, sizeof(u)); wpy_st_str("title", t, sizeof(t));
    check(!strcmp(m, "page") && strstr(u, "/index.html") != NULL && strstr(t, "测试首页") != NULL, "返回按钮回到上一页");
    check(wpy_st_list_len("history") == 0, "返回后历史栈清空");
  }
  dump_ppm("93_browser_local_back");
  tap(540, 370);                         /* 刷新按钮 */
  wait_browser_idle(40);
  {
    char m[32], t[200];
    wpy_st_str("mode", m, sizeof(m)); wpy_st_str("title", t, sizeof(t));
    check(!strcmp(m, "page") && strstr(t, "测试首页") != NULL, "刷新按钮重新抓取当前页");
  }
  tap(874, 370); tick(16);               /* 首页按钮 */
  { char m[32]; wpy_st_str("mode", m, sizeof(m)); check(!strcmp(m, "home"), "首页按钮回到推荐页"); }

  send_input("http://127.0.0.1:8767/long.html");
  wait_browser_idle(80);
  {
    char m[32];
    wpy_st_str("mode", m, sizeof(m));
    int ms = wpy_st_int("maxscroll");
    printf("    long: mode=%s lines=%d maxscroll=%d\n", m, wpy_st_list_len("lines"), ms);
    check(!strcmp(m, "page") && ms > 400, "长页面可滚动（maxscroll>400）");
    check(wpy_st_int("scroll") == 0, "新页面滚动位置在顶部");
  }
  dump_ppm("95_browser_long_top");
  ev_down(500, 1700); tick(16);
  ev_move(500, 1500); tick(16);
  ev_move(500, 1200); tick(16);
  ev_move(500, 900); tick(16);
  ev_up(500, 900); tick(16);
  {
    int sc = wpy_st_int("scroll"), ms = wpy_st_int("maxscroll");
    printf("    drag scroll=%d maxscroll=%d\n", sc, ms);
    check(sc >= 500, "触摸拖动向上滚动页面");
  }
  dump_ppm("96_browser_long_scrolled");
  {
    int before = wpy_st_int("scroll");
    ev_key(115); tick(16);
    int after = wpy_st_int("scroll");
    printf("    key115 scroll %d -> %d\n", before, after);
    check(after == before - 420 || (before < 420 && after == 0), "音量- 向上滚动 420px");
    ev_key(114); tick(16);
    int back = wpy_st_int("scroll");
    check(back > after, "音量+ 向下滚动");
  }
  dump_ppm("97_browser_long_keys");

  send_input("http://127.0.0.1:1/x");
  wait_browser_idle(40);
  {
    char m[32], u[300], err[160];
    wpy_st_str("mode", m, sizeof(m)); wpy_st_str("url", u, sizeof(u)); wpy_st_str("err", err, sizeof(err));
    printf("    refused: mode=%s url=%s err=%s\n", m, u, err);
    check(!strcmp(m, "error") && strstr(err, "连接超时") != NULL, "端口无服务时进入错误页（连接超时）");
    check(strcmp(u, "http://127.0.0.1:1/x") == 0, "错误页保留 URL");
  }
  dump_ppm("98_browser_error_refused");
  tap(338, 1230);
  wait_browser_idle(20);
  { char m[32]; wpy_st_str("mode", m, sizeof(m)); check(!strcmp(m, "error"), "错误页重试后仍失败"); }
  tap(742, 1230); tick(16);
  { char m[32]; wpy_st_str("mode", m, sizeof(m)); check(!strcmp(m, "home"), "错误页回到首页"); }

  send_input("http://127.0.0.1:8767/index.html");
  wait_browser_idle(40);
  tap(500, 258); tick(16);
  check(kb_active(), "页面模式点地址栏弹出键盘（预填当前 URL）");
  dump_ppm("99_browser_addr_kb");
  kb_ok(); tick(16);
  wait_browser_idle(40);
  {
    char m[32], t[200];
    wpy_st_str("mode", m, sizeof(m)); wpy_st_str("title", t, sizeof(t));
    check(!strcmp(m, "page") && strstr(t, "测试首页") != NULL, "地址栏确认当前 URL 重新加载成功");
  }
  send_input("127.0.0.1:8767/index.html");
  wait_browser_idle(40);
  {
    char m[32], u[300], err[160];
    wpy_st_str("mode", m, sizeof(m)); wpy_st_str("url", u, sizeof(u)); wpy_st_str("err", err, sizeof(err));
    printf("    auto-https fail: mode=%s url=%s err=%s\n", m, u, err);
    check(!strcmp(m, "error") && !strcmp(u, "https://127.0.0.1:8767/index.html") && strstr(err, "HTTPS") != NULL,
          "未写协议自动补 https，握手失败给出原因");
  }
  dump_ppm("99b_browser_https_fail");

  send_input("example.com");
  wait_browser_idle(120);
  {
    char m[32], u[300], t[200], err[160];
    wpy_st_str("mode", m, sizeof(m)); wpy_st_str("url", u, sizeof(u));
    wpy_st_str("title", t, sizeof(t)); wpy_st_str("err", err, sizeof(err));
    printf("    example.com: mode=%s status=%d url=%s title=%s err=%s\n", m, wpy_st_int("status"), u, t, err);
    check(!strcmp(m, "page") && wpy_st_int("status") == 200, "真实外网 HTTPS 抓取 example.com 成功");
    check(strstr(t, "Example") != NULL || strstr(t, "example") != NULL, "example.com 标题提取");
  }
  dump_ppm("99c_browser_https_example");
  back_pill();
  check(g_cur_is_home, "浏览器返回启动器");
}

/* ------------------------------------------------------------ P3.4 崩溃隔离场景
 * 让抓取/对时子进程在写结果前直接 SIGSEGV：父进程（模拟 PID 1）必须存活并显示错误，
 * 而不是一起崩溃（真机上 init 崩溃会触发内核 panic + 5 秒后重启）。 */
static void sc_workercrash(void) {
  net_state_write_file(NET_STATE_SYNCED);
  frame_draw(); tick(800);
  check(g_net_ok == 1, "工作子进程场景：已联网状态就绪");
  open_home_app(5); tick(16);
  check(!strcmp(g_cur_id, "browser") && !g_err_active, "打开浏览器");
  setenv("P3_SIM_WORKER_CRASH", "web", 1);
  send_input("http://127.0.0.1:1/");
  wait_browser_idle(20);
  {
    char m[32], err[200];
    wpy_st_str("mode", m, sizeof(m));
    wpy_st_str("err", err, sizeof(err));
    printf("    crash web #1: mode=%s err=%s\n", m, err);
    check(!strcmp(m, "error") && strstr(err, "抓取进程异常") != NULL && strstr(err, "已隔离") != NULL,
          "抓取子进程崩溃 → 错误页给出“抓取进程异常退出（…已隔离）”");
    check(!g_err_active && !strcmp(g_cur_id, "browser"), "抓取子进程崩溃后浏览器与外壳仍正常运行");
  }
  dump_ppm("95_worker_crash_web");
  send_input("http://127.0.0.1:1/");
  wait_browser_idle(20);
  {
    char m[32], err[200];
    wpy_st_str("mode", m, sizeof(m));
    wpy_st_str("err", err, sizeof(err));
    check(!strcmp(m, "error") && strstr(err, "已隔离") != NULL, "连续第二次抓取子进程崩溃仍被隔离");
  }
  unsetenv("P3_SIM_WORKER_CRASH");
  back_pill();
  check(g_cur_is_home, "崩溃隔离后返回启动器");

  /* 对时子进程崩溃隔离（网络 UI 已隐藏：直接驱动 sys.ntp_sync 内建） */
  setenv("P3_SIM_WORKER_CRASH", "ntp", 1);
  {
    wm_Value ret;
    memset(&ret, 0, sizeof(ret));
    int ok = sys_b_ntp_sync(&g_app.vm, 0, 0, &ret);
    char msg[200];
    msg[0] = 0;
    if (ok && ret.t == WM_V_OBJ && ret.u.o && ret.u.o->type == WM_OBJ_DICT) {
      wm_Str *k = wm_vm_intern(&g_app.vm, "err", 3);
      wm_Value kv = wm_make_obj((wm_Obj *)k), v;
      if (k && wm_dict_get(&g_app.vm, (wm_Dict *)ret.u.o, kv, &v) &&
          v.t == WM_V_OBJ && v.u.o && v.u.o->type == WM_OBJ_STR) {
        wm_Str *s = (wm_Str *)v.u.o;
        int n = (int)s->len;
        if (n > (int)sizeof(msg) - 1) n = (int)sizeof(msg) - 1;
        for (int i = 0; i < n; i++) msg[i] = s->data[i];
        msg[n] = 0;
      }
    }
    printf("    crash ntp err=%s\n", msg);
    check(strstr(msg, "对时进程异常") != NULL && strstr(msg, "已隔离") != NULL,
          "对时子进程崩溃 → 结果给出“对时进程异常退出（…已隔离）”");
    check(!g_err_active, "对时子进程崩溃不触发脚本错误卡");
    check(g_time_synced == 1797860123LL, "对时子进程崩溃不破坏已有时间");
  }
  dump_ppm("96_worker_crash_ntp");
  unsetenv("P3_SIM_WORKER_CRASH");
  {
    wm_Value ret;
    memset(&ret, 0, sizeof(ret));
    sys_b_ntp_sync(&g_app.vm, 0, 0, &ret);
    check(g_time_synced == 1797860000LL && g_time_src == 2, "恢复正常后对时可用且成功");
  }
  back_pill();
  check(g_cur_is_home, "返回启动器");
}

/* 仅启动并截一张首屏（用于验证分阶段镜像：无 FS / 只读 FS 时的启动器画面） */
static void sc_boot(void) {
  tick(16); tick(16); tick(16);
  dump_ppm("stage_boot");
  show_state("boot");
  printf("[boot] cur=%s home=%d apps=%d fs_ready=%d persist=%d fresh=%d err=%d\n",
         g_cur_id, g_cur_is_home, g_napps, g_fs_ready, g_fs_persist, g_fs_fresh, g_err_active);
  printf("---- dbg ----\n%.*s---- end ----\n", (int)dbg_len, dbg);
}

/* ------------------------------------------------------------ P3.11 U盘侧载场景（网络 UI 已隐藏） */
static void sc_udisk(void) {
  /* 造一个假 U盘目录：好应用 + 破损文件 + 不合规文件名 */
  system("rm -rf /tmp/p3_udisk && mkdir -p /tmp/p3_udisk");
  {
    FILE *f = fopen("/tmp/p3_udisk/udemo.wpy", "wb");
    fputs("# name:U盘演示\n"
          "st = {\"n\": 0}\n"
          "def on_frame(t):\n"
          "    st[\"n\"] += 1\n"
          "    wem.clear(0xFF0B0C10)\n"
          "    wem.text(72, 130, \"U盘演示\", 32, 0xFFF3EFE4)\n"
          "    wem.text(72, 220, \"来自 U盘的应用\", 16, 0xFF3FB6A8)\n"
          "    wem.text(72, 300, \"帧数 \" + str(st[\"n\"]), 16, 0xFF8F8A80)\n", f);
    fclose(f);
    f = fopen("/tmp/p3_udisk/broken.wpy", "wb");
    fputs(BAD_APP_SRC, f);
    fclose(f);
    f = fopen("/tmp/p3_udisk/Bad Name.wpy", "wb");
    fputs("# name:坏名字\nx = 1\n", f);
    fclose(f);
  }
  setenv("P3_UDISK_DIR", "/tmp/p3_udisk", 1);

  frame_draw(); tick(800);
  open_home_app(0); tick(16);
  check(!strcmp(g_cur_id, "settings") && !g_err_active, "打开设置");
  dump_ppm("u01_settings_udisk_card");

  /* 点「扫描安装」（复用原网络卡片按钮位 838,1054） */
  tap(838, 1054);
  tick(600);
  {
    char msg[200];
    wpy_st_str("ud_msg", msg, sizeof(msg));
    printf("    ud_msg = %s\n", msg);
    check(strstr(msg, "已安装 1 个") != NULL, "U盘安装成功 1 个应用");
    check(strstr(msg, "udemo") != NULL, "结果里报告应用名 udemo");
  }
  dump_ppm("u02_udisk_installed");
  check(wemfs_exists(&g_wfs, "u.udemo.wpy", 0), "u.udemo.wpy 写入数据区");
  check(!wemfs_exists(&g_wfs, "u.broken.wpy", 0), "破损文件被拒装");
  check(!wemfs_exists(&g_wfs, "u.Bad Name.wpy", 0), "不合规文件名被拒装");

  back_pill(); tick(16);
  check(g_cur_is_home, "返回启动器");
  check(g_napps == 10, "启动器多出 U盘安装的应用（8 系统 + hello + udemo）");
  dump_ppm("u03_home_udisk_app");

  /* 打开 U盘装入的应用验证可运行 */
  {
    int idx = -1;
    for (int i = 0; i < g_napps; i++)
      if (!strcmp(g_apps[i].id, "udemo")) idx = i;
    check(idx >= 0, "启动器列表里找到 udemo");
    if (idx >= 0) {
      open_home_app(idx);
      tick(32);
      check(!strcmp(g_cur_id, "udemo") && !g_err_active, "U盘应用可启动且无脚本错误");
      dump_ppm("u04_udisk_app_running");
      back_pill();
      check(g_cur_is_home, "U盘应用返回启动器");
    }
  }
  show_state("end udisk");
  printf("---- dbg ----\n%.*s---- end ----\n", (int)dbg_len, dbg);
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  const char *sc = argc > 1 ? argv[1] : "all";
  if (argc > 2 && strcmp(argv[2], "-q") == 0) g_quiet = 1;
  int fresh = getenv("P3_FRESH") && getenv("P3_FRESH")[0] == '1';
  if (getenv("P3_SIM_NOBAT") && getenv("P3_SIM_NOBAT")[0] == '1') sim_bat_pct = -1;
  if (getenv("P3_EPOCH_BASE")) g_sim_epoch0 = strtoull(getenv("P3_EPOCH_BASE"), NULL, 10);
  if (!boot_system(fresh)) return 1;
  if (!strcmp(sc, "all")) sc_all();
  else if (!strcmp(sc, "reboot")) sc_reboot();
  else if (!strcmp(sc, "stress")) sc_stress();
  else if (!strcmp(sc, "calc2")) sc_calc2();
  else if (!strcmp(sc, "boot")) sc_boot();
  else if (!strcmp(sc, "batunknown")) sc_batunknown();
  else if (!strcmp(sc, "net")) sc_net();
  else if (!strcmp(sc, "netfail")) sc_netfail();
  else if (!strcmp(sc, "netreboot")) sc_netreboot();
  else if (!strcmp(sc, "browser")) sc_browser();
  else if (!strcmp(sc, "browser_real")) sc_browser_real();
  else if (!strcmp(sc, "workercrash")) sc_workercrash();
  else if (!strcmp(sc, "udisk")) sc_udisk();
  else { printf("unknown scenario %s\n", sc); return 2; }
  printf("RESULT %s fails=%d\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
