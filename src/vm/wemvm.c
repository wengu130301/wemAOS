/* wemVM —— wemAOS 应用测试虚拟机（macOS / Linux / Windows 原生可执行文件）
 *
 * 用途：在开发机上跑 wemAOS 的完整外壳 + Wemthon 解释器，从目录加载 .wpy 应用，
 *       渲染帧、截图、报告脚本错误。写 .wpy 的人不需要真机就能验证。
 *
 * 与 p3/host/sim.c 的关系：sim.c 是回归测试宿主（22+1 个写死场景）；
 *       wemVM 是给应用作者用的通用宿主（目录加载 + 脚本化输入 + 逐应用校验）。
 *       两者共用同一份 p1/p2/p3 源码，wemVM 不改任何设备端逻辑。
 *
 * 子进程语义（proc_spawn/reap/kill）：
 *   POSIX：fork —— 完整地址空间隔离，worker 崩溃不影响主进程。
 *   Win32：CreateThread —— 线程共享内存（worker 依赖父进程全局变量，CreateProcess 拿不到）。
 *          代价：worker 崩溃会带走整个进程；udisk_install 的「重置 VM 校验」在 Win32 上不安全，
 *          所以 wemVM 走自己的目录加载器，不经 ud_validate。
 *
 * 编译见 vm/build.sh（macOS/Linux）与 vm/build_win.sh（交叉编译 Windows）。
 */
#include "wplat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#ifndef _WIN32
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <dirent.h>
#include <time.h>
#endif

/* ------------------------------------------------------------ 调试缓冲
 * 项目源码（system.c / udisk.h / net 模块）直接调 dstr/dnum/dhex 往 dbg 里追加，
 * 与设备端 p1/head.c 的同名接口语义一致。 */
static char dbg[64 * 1024];
static u32 dbg_len;
static void dput(const char *s) {
  while (*s && dbg_len < sizeof(dbg) - 8) dbg[dbg_len++] = *s++;
}
static void dstr(const char *s) { dput(s); }
static void dnum(long v) {
  char b[24];
  int n = 0;
  unsigned long u;
  if (v < 0) { dput("-"); u = (unsigned long)(-v); } else u = (unsigned long)v;
  if (u == 0) { dput("0"); return; }
  while (u && n < 20) { b[n++] = (char)('0' + (u % 10)); u /= 10; }
  char o[24];
  int k = 0;
  while (n) o[k++] = b[--n];
  o[k] = 0;
  dput(o);
}
static void dhex(u32 v) {
  const char *hx = "0123456789abcdef";
  char b[11];
  int i = 0;
  b[i++] = '0';
  b[i++] = 'x';
  for (int j = 0; j < 8; j++) b[i++] = hx[(v >> (28 - j * 4)) & 15];
  b[i] = 0;
  dput(b);
}
static int sh_len(const char *s);
static void log_str(const char *s) { (void)s; }
static void flush_debug_to_logdump(void) { /* wemVM 不写 logdump */ (void)0; }

/* ------------------------------------------------------------ 项目源码
 * 顺序必须与 p3/host/sim.c 一致：解释器 → 画布 → 硬件契约 → 外壳 API → 文件系统 → 应用 → 键盘 → 系统。 */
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

/* ------------------------------------------------------------ 全局状态 */
#define VM_W 1080
#define VM_H 2160

static u32 g_fb[VM_W * VM_H];
static u64 g_sim = 1000;
static int g_img_fd = -1;
static u64 g_img_bytes = 0;
static int g_brightness = -1;
static int g_bat_pct = 76;
static int g_bat_chg = 0;
static int g_power_event = 0; /* 1=poweroff 2=reboot 3=recovery 4=fastboot */
static int g_quiet = 0;
static int g_fails = 0;

static void vm_printf(const char *fmt, ...) {
  if (g_quiet) return;
  va_list ap;
  va_start(ap, fmt);
  vprintf(fmt, ap);
  va_end(ap);
}
static void vm_fail(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  printf("[FAIL] ");
  vprintf(fmt, ap);
  printf("\n");
  va_end(ap);
  g_fails++;
}

/* ------------------------------------------------------------ 路径与临时目录 */
static char g_tmp_dir[512];
static char g_shot_dir[512];
static char g_data_img[512];

static int vm_mkdir_p(const char *path) {
  char tmp[512];
  int i = 0;
  snprintf(tmp, sizeof(tmp), "%s", path);
  for (i = 1; tmp[i]; i++) {
    char c = tmp[i];
    if (c == '/' || c == '\\') {
      tmp[i] = 0;
      mkdir(tmp, 0755);
      tmp[i] = c;
    }
  }
  mkdir(tmp, 0755);
  return 0;
}

static const char *vm_tmp_dir(void) {
  if (!g_tmp_dir[0]) {
    const char *e = getenv("WEMVM_TMP");
    if (e && e[0]) {
      snprintf(g_tmp_dir, sizeof(g_tmp_dir), "%s", e);
    } else {
#ifdef _WIN32
      const char *t = getenv("TEMP");
      if (!t || !t[0]) t = getenv("TMP");
      if (!t || !t[0]) t = ".";
      snprintf(g_tmp_dir, sizeof(g_tmp_dir), "%s\\wemvm", t);
#else
      snprintf(g_tmp_dir, sizeof(g_tmp_dir), "/tmp/wemvm");
#endif
    }
    vm_mkdir_p(g_tmp_dir);
  }
  return g_tmp_dir;
}

static void vm_tmp_path(const char *name, char *out, size_t cap) {
#ifdef _WIN32
  snprintf(out, cap, "%s\\%s", vm_tmp_dir(), name);
#else
  snprintf(out, cap, "%s/%s", vm_tmp_dir(), name);
#endif
}

/* ------------------------------------------------------------ 平台实现（hw.h 契约） */
static int hw_open_userdata(u64 *bytes_out, int *persist_out) {
  *bytes_out = g_img_bytes;
  *persist_out = 1;
  return g_img_fd;
}
static void hw_set_brightness(int pct) {
  g_brightness = pct;
  vm_printf("[hw] brightness=%d\n", pct);
}
static void hw_battery(int *pct, int *chg) {
  *pct = g_bat_pct;
  *chg = g_bat_chg;
}

static i64 g_epoch_base = 0;
static u64 g_epoch_t0 = 0;
static u64 g_epoch0 = 1797849000ULL;
static u64 hw_epoch(void) {
  if (g_epoch_base) return (u64)(g_epoch_base + (i64)((g_sim - g_epoch_t0) / 1000));
  return g_epoch0 + (g_sim - 1000) / 1000;
}
static int hw_set_epoch(i64 epoch) {
  if (epoch <= 1700000000LL) return -1;
  g_epoch_base = epoch;
  g_epoch_t0 = g_sim;
  return 0;
}

static int hw_read_state(char *buf, int cap) {
  char p[512];
  const char *e = getenv("WEMVM_NET_STATE");
  if (e && e[0]) {
    snprintf(p, sizeof(p), "%s", e);
  } else {
    vm_tmp_path("wem_net_state", p, sizeof(p));
  }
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
  if (getenv("WEMVM_NTP_FAIL") && getenv("WEMVM_NTP_FAIL")[0] == '1') return 0;
  if (getenv("WEMVM_REAL_NET")) {
    return net_ntp_sync(g_ntp_servers, SH_NTP_NSRV, server, cap, 1500);
  }
  if (server && cap > 8) {
    const char *m = "ntp.wemvm.test";
    int i = 0;
    while (m[i] && i < cap - 1) { server[i] = m[i]; i++; }
    server[i] = 0;
  }
  return 1797860000LL;
}
static int hw_net_retry(void) { return -1; }

static void hw_persist_log(void) { /* wemVM 不写 logdump */ }
static int hw_power_off(void) { g_power_event = 1; return 0; }
static int hw_reboot(void) { g_power_event = 2; return 0; }
static int hw_reboot_recovery(void) { g_power_event = 3; return 0; }
static int hw_reboot_fastboot(void) { g_power_event = 4; return 0; }

static u64 hw_mono_ms(void) {
#ifdef _WIN32
  static LARGE_INTEGER freq;
  LARGE_INTEGER now;
  if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&now);
  return (u64)((double)now.QuadPart * 1000.0 / (double)freq.QuadPart);
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (u64)ts.tv_sec * 1000ULL + (u64)ts.tv_nsec / 1000000ULL;
#endif
}
static void hw_sleep_ms(int ms) {
  if (ms <= 0) return;
#ifdef _WIN32
  Sleep((DWORD)ms);
#else
  usleep((useconds_t)ms * 1000);
#endif
}

static int hw_tmp_write_atomic(const char *name, const void *buf, int len) {
  char tmp[600], dst[600];
  vm_tmp_path(name, dst, sizeof(dst));
  snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
  FILE *f = fopen(tmp, "wb");
  if (!f) return -1;
  size_t w = fwrite(buf, 1, (size_t)len, f);
  fflush(f);
#ifdef _WIN32
  _commit(_fileno(f));
#else
  fsync(fileno(f));
#endif
  fclose(f);
  if ((int)w != len) {
    remove(tmp);
    return -1;
  }
  return rename(tmp, dst) == 0 ? 0 : -1;
}
static int hw_tmp_read(const char *name, void *buf, int cap) {
  char dst[600];
  vm_tmp_path(name, dst, sizeof(dst));
  FILE *f = fopen(dst, "rb");
  if (!f) return -1;
  int n = (int)fread(buf, 1, (size_t)(cap - 1), f);
  fclose(f);
  if (n <= 0) return -1;
  ((char *)buf)[n] = 0;
  return n;
}
static void hw_tmp_remove(const char *name) {
  char dst[600];
  vm_tmp_path(name, dst, sizeof(dst));
  remove(dst);
}

/* ---- worker 子进程 / 线程 ---- */
#ifdef _WIN32
typedef struct {
  HANDLE h;
  int reaped;
  int st;
} vm_slot;
static vm_slot g_slots[32];
static int g_nslots = 0;

typedef struct { void (*fn)(void); } vm_thunk;
static DWORD WINAPI vm_thread_main(LPVOID arg) {
  vm_thunk *t = (vm_thunk *)arg;
  if (t && t->fn) t->fn();
  return 0;
}
static long proc_spawn(void (*fn)(void)) {
  if (g_nslots >= (int)(sizeof(g_slots) / sizeof(g_slots[0]))) return -1;
  vm_thunk *t = (vm_thunk *)malloc(sizeof(vm_thunk));
  if (!t) return -1;
  t->fn = fn;
  HANDLE h = CreateThread(NULL, 0, vm_thread_main, t, 0, NULL);
  if (!h) { free(t); return -1; }
  int id = g_nslots++;
  g_slots[id].h = h;
  g_slots[id].reaped = 0;
  g_slots[id].st = 0;
  return (long)(id + 1);
}
static int proc_reap(long pid, int *status_out) {
  if (pid <= 0 || pid > g_nslots) return 0;
  vm_slot *s = &g_slots[pid - 1];
  if (s->reaped || !s->h) return 0; /* 与 POSIX 一致：回收过一次后恒返回 0 */
  if (WaitForSingleObject(s->h, 0) != WAIT_OBJECT_0) return 0;
  DWORD code = 0;
  GetExitCodeProcess(s->h, &code);
  /* worker 正常路径只 _exit(0)；任何非 0 都按崩溃上报（sh_result_sig 取 st & 0x7f） */
  s->st = (code == 0) ? 0 : 11;
  CloseHandle(s->h);
  s->h = NULL;
  s->reaped = 1;
  if (status_out) *status_out = s->st;
  return 1;
}
static void proc_kill(long pid) {
  if (pid <= 0 || pid > g_nslots) return;
  vm_slot *s = &g_slots[pid - 1];
  if (s->h && !s->reaped) TerminateThread(s->h, 1);
}
/* Win32 上 worker 是线程，真崩会带走整个进程；让崩溃注入变成空操作并说明。 */
static void sh_sim_worker_crash(const char *which) {
  vm_printf("[vm] worker crash injection '%s' skipped (Win32 workers are threads)\n", which);
}
#else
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
  if (r == (pid_t)pid) {
    if (status_out) *status_out = st;
    return 1;
  }
  return 0;
}
static void proc_kill(long pid) {
  if (pid > 0) kill((pid_t)pid, SIGKILL);
}
static void sh_sim_worker_crash(const char *which) {
  const char *e = getenv("WEMVM_WORKER_CRASH");
  if (e && e[0] && strcmp(e, which) == 0) raise(SIGSEGV);
}
#endif

/* ------------------------------------------------------------ 帧与输入 */
static void frame_draw(void) { cv_set_target(g_fb, VM_W, VM_H, VM_W); shell_frame(g_sim); }
static int g_want_shots = 0;
static int g_shot_every = 0;
static int g_shot_seq = 0;
static void vm_shot(const char *name);
static void tick(int ms) {
  g_sim += (u64)ms;
  frame_draw();
  if (g_shot_every > 0 && (int)((g_sim / 16ULL) % (u64)g_shot_every) == 0) {
    char nm[48];
    snprintf(nm, sizeof(nm), "f%04d", g_shot_seq++);
    vm_shot(nm);
  }
}
static void ticks(int ms, int step) {
  int n = (ms + step - 1) / step;
  for (int i = 0; i < n; i++) tick(step);
}
static void ev_down(int x, int y) { shell_on_input(g_sim, 1, 0, x, y); }
static void ev_move(int x, int y) { shell_on_input(g_sim, 2, 0, x, y); }
static void ev_up(int x, int y) { shell_on_input(g_sim, 3, 0, x, y); }
static void ev_key(int code) { shell_on_input(g_sim, 4, code, 0, 0); }
static void ev_keyup(int code) { shell_on_input(g_sim, 5, code, 0, 0); }
static void do_tap(int x, int y) {
  ev_down(x, y);
  tick(24);
  ev_up(x, y);
  tick(24);
}

/* ------------------------------------------------------------ 截图（BMP 24bit，Windows/macOS 都能直接打开） */
static void vm_shot(const char *name) {
  char path[640];
  if (!g_shot_dir[0]) snprintf(g_shot_dir, sizeof(g_shot_dir), "shots");
  vm_mkdir_p(g_shot_dir);
  snprintf(path, sizeof(path), "%s/%s.bmp", g_shot_dir, name);
  FILE *f = fopen(path, "wb");
  if (!f) {
    vm_fail("shot open %s", path);
    return;
  }
  const int W = VM_W, H = VM_H;
  const int rowbytes = W * 3;
  const int pad = (4 - (rowbytes % 4)) % 4;
  const u32 imgsize = (u32)((rowbytes + pad) * H);
  unsigned char hdr[54];
  u32 fsz = 54u + imgsize, off = 54u, dib = 40u, comp = 0u;
  i32 w = W, h = H;
  u16 planes = 1, bpp = 24;
  memset(hdr, 0, sizeof(hdr));
  hdr[0] = 'B';
  hdr[1] = 'M';
  memcpy(hdr + 2, &fsz, 4);
  memcpy(hdr + 10, &off, 4);
  memcpy(hdr + 14, &dib, 4);
  memcpy(hdr + 18, &w, 4);
  memcpy(hdr + 22, &h, 4);
  memcpy(hdr + 26, &planes, 2);
  memcpy(hdr + 28, &bpp, 2);
  memcpy(hdr + 30, &comp, 4);
  memcpy(hdr + 34, &imgsize, 4);
  fwrite(hdr, 1, 54, f);
  {
    unsigned char *row = (unsigned char *)malloc((size_t)(rowbytes + pad));
    if (!row) {
      fclose(f);
      vm_fail("shot alloc");
      return;
    }
    for (int y = H - 1; y >= 0; y--) { /* BMP 自下而上 */
      const u32 *src = g_fb + (size_t)y * W;
      for (int x = 0; x < W; x++) {
        u32 v = src[x]; /* 帧缓冲是 0xRRGGBB，BMP 要 BGR */
        row[x * 3 + 0] = (unsigned char)(v & 0xFF);
        row[x * 3 + 1] = (unsigned char)((v >> 8) & 0xFF);
        row[x * 3 + 2] = (unsigned char)((v >> 16) & 0xFF);
      }
      for (int k = 0; k < pad; k++) row[rowbytes + k] = 0;
      fwrite(row, 1, (size_t)(rowbytes + pad), f);
    }
    free(row);
  }
  fclose(f);
  vm_printf("[shot] %s\n", path);
}

/* ------------------------------------------------------------ 应用目录加载
 * 与设备端 U 盘侧载的差别：
 *   - 不经 ud_validate 的「重置 VM 编译校验」（Win32 上线程共享 VM，不安全）；
 *     改为装入后逐个 shell_launch 做真实加载校验（见 vm_check_apps）。
 *   - <dir>/lib.wpy 存在时自动拼在每个应用最前面，与内置系统应用的构建方式一致。
 *   - 文件名即应用 id：必须匹配 [a-z0-9_-]{1,12}（sh_valid_id），否则跳过并报告。
 *   - 单文件上限 WEMFS_MAX_FILE（128KB），含 lib。
 */
static char g_lib_buf[WEMFS_MAX_FILE + 1];
static int g_lib_len = 0;
static int g_lib_present = 0;

static int vm_read_file(const char *path, char *buf, int cap, int *out) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  int n = (int)fread(buf, 1, (size_t)cap, f);
  fclose(f);
  *out = n;
  return 1;
}

static int vm_ends_with(const char *s, const char *suf) {
  int ls = 0, lf = 0;
  while (s[ls]) ls++;
  while (suf[lf]) lf++;
  if (lf > ls) return 0;
  for (int i = 0; i < lf; i++)
    if (s[ls - lf + i] != suf[i]) return 0;
  return 1;
}

/* ---- 目录迭代抽象：两个平台各一份实现，循环体只写一份 ----
 * 刻意不把 #ifdef 塞进循环体：循环体里有多处 continue，
 * 如果把「推进」放在循环尾部用 #ifdef 分叉，continue 会跳过推进变成死循环。 */
#ifdef _WIN32
static WIN32_FIND_DATAA g_dfd;
static HANDLE g_dh = INVALID_HANDLE_VALUE;
static int vm_dir_open(const char *dir) {
  char pat[600];
  snprintf(pat, sizeof(pat), "%s\\*.wpy", dir);
  g_dh = FindFirstFileA(pat, &g_dfd);
  return g_dh != INVALID_HANDLE_VALUE;
}
static int vm_dir_first(void) { return g_dh != INVALID_HANDLE_VALUE; } /* FindFirstFile 已给出第一个 */
static int vm_dir_next(void) { return FindNextFileA(g_dh, &g_dfd) ? 1 : 0; }
static const char *vm_dir_name(void) { return g_dfd.cFileName; }
static void vm_dir_close(void) {
  if (g_dh != INVALID_HANDLE_VALUE) { FindClose(g_dh); g_dh = INVALID_HANDLE_VALUE; }
}
#else
static DIR *g_dh = 0;
static struct dirent *g_de = 0;
static int vm_dir_open(const char *dir) {
  g_dh = opendir(dir);
  return g_dh != 0;
}
static int vm_dir_first(void) { g_de = readdir(g_dh); return g_de != 0; }
static int vm_dir_next(void) { g_de = readdir(g_dh); return g_de != 0; }
static const char *vm_dir_name(void) { return g_de->d_name; }
static void vm_dir_close(void) {
  if (g_dh) { closedir(g_dh); g_dh = 0; }
}
#endif

static int vm_load_apps(const char *dir, int *n_ok, int *n_skip) {
  static char buf[WEMFS_MAX_FILE + 1];
  static char full[WEMFS_MAX_FILE + 1];
  char libpath[600];
  *n_ok = 0;
  *n_skip = 0;

  snprintf(libpath, sizeof(libpath), "%s/lib.wpy", dir);
  g_lib_present = 0;
  g_lib_len = 0;
  if (vm_read_file(libpath, g_lib_buf, (int)sizeof(g_lib_buf) - 1, &g_lib_len) && g_lib_len > 0) {
    g_lib_present = 1;
    vm_printf("[lib] %s (%d bytes, 自动前置到每个应用)\n", libpath, g_lib_len);
  }

  if (!vm_dir_open(dir)) {
    vm_fail("apps dir not readable: %s", dir);
    return 0;
  }
  for (int have = vm_dir_first(); have; have = vm_dir_next()) {
    const char *nm = vm_dir_name();
    if (nm[0] == '.' || !vm_ends_with(nm, ".wpy")) continue;
    if (!strcmp(nm, "lib.wpy")) continue;

    int idl = 0;
    while (nm[idl] && nm[idl] != '.') idl++;
    char id[16];
    if (idl < 1 || idl > 12) {
      vm_printf("[app] SKIP %s (id 长度须 1-12)\n", nm);
      (*n_skip)++;
      continue;
    }
    for (int i = 0; i < idl; i++) id[i] = nm[i];
    id[idl] = 0;
    if (!sh_valid_id(id, idl)) {
      vm_printf("[app] SKIP %s (id 只能含 a-z 0-9 _ -)\n", nm);
      (*n_skip)++;
      continue;
    }

    char path[640];
#ifdef _WIN32
    snprintf(path, sizeof(path), "%s\\%s", dir, nm);
#else
    snprintf(path, sizeof(path), "%s/%s", dir, nm);
#endif
    int n = 0;
    if (!vm_read_file(path, buf, (int)sizeof(buf) - 1, &n)) {
      vm_printf("[app] SKIP %s (读取失败)\n", nm);
      (*n_skip)++;
      continue;
    }
    int total = n;
    const char *payload = buf;
    if (g_lib_present) {
      if (g_lib_len + 1 + n > (int)WEMFS_MAX_FILE) {
        vm_printf("[app] SKIP %s (lib %d + 自身 %d 超过 %d 字节上限)\n",
                  nm, g_lib_len, n, (int)WEMFS_MAX_FILE);
        (*n_skip)++;
        continue;
      }
      memcpy(full, g_lib_buf, (size_t)g_lib_len);
      full[g_lib_len] = '\n';
      memcpy(full + g_lib_len + 1, buf, (size_t)n);
      total = g_lib_len + 1 + n;
      payload = full;
    } else if (n > (int)WEMFS_MAX_FILE) {
      vm_printf("[app] SKIP %s (%d 字节超过 %d 上限)\n", nm, n, (int)WEMFS_MAX_FILE);
      (*n_skip)++;
      continue;
    }

    char wname[32];
    snprintf(wname, sizeof(wname), "u.%s.wpy", id);
    if (!wemfs_seed(&g_wfs, wname, payload, (u32)total)) {
      vm_printf("[app] SKIP %s (写入数据区失败：%s)\n", nm, g_wfs.err);
      (*n_skip)++;
      continue;
    }
    vm_printf("[app] OK   %-16s id=%-12s bytes=%d%s\n", nm, id, total,
              g_lib_present ? " (含 lib)" : "");
    (*n_ok)++;
  }
  vm_dir_close();

  apps_scan();
  return 1;
}

/* ------------------------------------------------------------ 逐应用真实加载校验
 * 用与真机完全相同的 shell_launch 路径加载，再跑几帧抓 on_frame 期错误。 */
static int vm_check_app(const char *id) {
  shell_launch(g_sim, id);
  if (g_err_active) {
    vm_printf("[err] %s line=%ld fn=%s msg=%s\n", id, (long)g_app.vm.err_line,
              g_app.vm.err_fn[0] ? g_app.vm.err_fn : "<module>", g_app.vm.errbuf);
    return 0;
  }
  for (int i = 0; i < 4; i++) {
    tick(16);
    if (g_err_active) {
      vm_printf("[err] %s line=%ld fn=%s msg=%s\n", id, (long)g_app.vm.err_line,
                g_app.vm.err_fn[0] ? g_app.vm.err_fn : "<module>", g_app.vm.errbuf);
      return 0;
    }
  }
  vm_printf("[chk] %s OK\n", id);
  return 1;
}

static void vm_list_apps(void) {
  printf("[list] 共 %d 个应用\n", g_napps);
  for (int i = 0; i < g_napps; i++) {
    printf("   %-14s %-16s %s\n", g_apps[i].id, g_apps[i].name,
           g_apps[i].is_user ? "user" : "system");
  }
}

/* ------------------------------------------------------------ 启动 */
static int vm_boot(int fresh) {
  if (g_img_fd < 0) {
    if (!g_data_img[0]) snprintf(g_data_img, sizeof(g_data_img), "wemvm_data.img");
    g_img_bytes = 64ULL * 1024ULL * 1024ULL;
    int fd = open(g_data_img, O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
      vm_fail("cannot open data image %s", g_data_img);
      return 0;
    }
    if (fresh) {
      if (ftruncate(fd, 0) != 0) vm_printf("[vm] truncate warn\n");
      unsigned char z[4096];
      memset(z, 0, sizeof(z));
      lseek(fd, 0, SEEK_SET);
      if (write(fd, z, sizeof(z)) < 0) vm_printf("[vm] write warn\n");
      if (write(fd, z, sizeof(z)) < 0) vm_printf("[vm] write warn\n");
    }
    if (ftruncate(fd, (off_t)g_img_bytes) != 0) vm_printf("[vm] ftruncate warn\n");
    lseek(fd, 0, SEEK_SET);
    g_img_fd = fd;
  }
  g_sim = 1000;
  cv_set_target(g_fb, VM_W, VM_H, VM_W);
  shell_init(g_sim);
  return 1;
}

/* ------------------------------------------------------------ 输入脚本
 * 每行一条指令，# 开头为注释：
 *   wait <ms>      推进模拟时间
 *   tap <x> <y>    按下+抬起
 *   down/move/up <x> <y>
 *   key <code> / keyup <code>
 *   text <字符串>  走 app_event_text（等价于键盘输入）
 *   launch <id>    打开应用
 *   home           回到启动器
 *   shot <name>    截图
 *   state          打印外壳状态
 */
static void vm_state(const char *tag) {
  printf("[state] %s cur=%s home=%d err=%d kb=%d apps=%d files=%u\n", tag,
         g_cur_id, g_cur_is_home, g_err_active, kb_active(), g_napps,
         (unsigned)g_wfs.nfiles);
}

static int vm_run_script(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    vm_fail("script not readable: %s", path);
    return 0;
  }
  char line[1024];
  int ln = 0;
  while (fgets(line, sizeof(line), f)) {
    ln++;
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '#' || *p == '\n' || *p == '\r' || !*p) continue;
    char cmd[32] = {0};
    int i = 0;
    while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && i < 31) cmd[i++] = *p++;
    cmd[i] = 0;
    while (*p == ' ' || *p == '\t') p++;
    char *nl = p;
    while (*nl && *nl != '\n' && *nl != '\r') nl++;
    *nl = 0;

    if (!strcmp(cmd, "wait")) {
      ticks(atoi(p), 16);
    } else if (!strcmp(cmd, "tap")) {
      int x = 0, y = 0;
      sscanf(p, "%d %d", &x, &y);
      do_tap(x, y);
    } else if (!strcmp(cmd, "down")) {
      int x = 0, y = 0;
      sscanf(p, "%d %d", &x, &y);
      ev_down(x, y);
      tick(16);
    } else if (!strcmp(cmd, "move")) {
      int x = 0, y = 0;
      sscanf(p, "%d %d", &x, &y);
      ev_move(x, y);
      tick(16);
    } else if (!strcmp(cmd, "up")) {
      int x = 0, y = 0;
      sscanf(p, "%d %d", &x, &y);
      ev_up(x, y);
      tick(16);
    } else if (!strcmp(cmd, "key")) {
      ev_key(atoi(p));
      tick(16);
    } else if (!strcmp(cmd, "keyup")) {
      ev_keyup(atoi(p));
      tick(16);
    } else if (!strcmp(cmd, "text")) {
      if (!app_event_text(g_sim + 16, p, (u32)strlen(p))) vm_printf("[vm] app_event_text failed\n");
      if (kb_active()) kb_close();
      tick(16);
    } else if (!strcmp(cmd, "launch")) {
      shell_launch(g_sim, p);
      tick(16);
    } else if (!strcmp(cmd, "home")) {
      shell_launch(g_sim, "home");
      tick(16);
    } else if (!strcmp(cmd, "shot")) {
      vm_shot(p[0] ? p : "shot");
    } else if (!strcmp(cmd, "state")) {
      vm_state(p[0] ? p : "script");
    } else {
      vm_printf("[script] %s:%d 未知指令 '%s'\n", path, ln, cmd);
    }
  }
  fclose(f);
  return 1;
}

/* ------------------------------------------------------------ main */
static void vm_usage(void) {
  printf(
      "wemVM —— wemAOS 应用测试虚拟机\n"
      "\n"
      "用法: wemvm [选项]\n"
      "  --apps <dir>       从目录加载 *.wpy（默认 ./apps；lib.wpy 自动前置）\n"
      "  --no-apps          不加载外部应用，只跑内置系统应用\n"
      "  --run <id>         启动后直接打开指定应用\n"
      "  --frames <n>       启动后模拟的帧数（默认 60，每帧 16ms）\n"
      "  --script <file>    执行输入脚本（见 vm/README.md）\n"
      "  --shot <dir>       截图输出目录（默认 ./shots）；给了就会在 boot/run/final 各截一张\n"
      "  --shot-every <n>   每 n 帧额外截一张（f0000.bmp 起）\n"
      "  --data <file>      数据镜像路径（默认 ./wemvm_data.img）\n"
      "  --fresh            清空数据区（模拟首次开机）\n"
      "  --list             列出应用后退出\n"
      "  --check            逐个真实加载校验应用，报告脚本错误\n"
      "  -q                 安静模式\n"
      "  -h, --help         本帮助\n"
      "\n"
      "退出码 = 失败项数量（0 = 全部通过）\n");
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0);

  const char *apps_dir = "apps";
  const char *run_id = 0;
  const char *script = 0;
  int no_apps = 0, do_list = 0, do_check = 0, fresh = 0;
  int frames = 60;

  for (int i = 1; i < argc; i++) {
    const char *a = argv[i];
    if (!strcmp(a, "-h") || !strcmp(a, "--help")) { vm_usage(); return 0; }
    else if (!strcmp(a, "-q")) g_quiet = 1;
    else if (!strcmp(a, "--no-apps")) no_apps = 1;
    else if (!strcmp(a, "--fresh")) fresh = 1;
    else if (!strcmp(a, "--list")) do_list = 1;
    else if (!strcmp(a, "--check")) do_check = 1;
    else if (!strcmp(a, "--apps") && i + 1 < argc) apps_dir = argv[++i];
    else if (!strcmp(a, "--run") && i + 1 < argc) run_id = argv[++i];
    else if (!strcmp(a, "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
    else if (!strcmp(a, "--script") && i + 1 < argc) script = argv[++i];
    else if (!strcmp(a, "--shot") && i + 1 < argc) {
      snprintf(g_shot_dir, sizeof(g_shot_dir), "%s", argv[++i]);
      g_want_shots = 1;
    }
    else if (!strcmp(a, "--shot-every") && i + 1 < argc) g_shot_every = atoi(argv[++i]);
    else if (!strcmp(a, "--data") && i + 1 < argc) snprintf(g_data_img, sizeof(g_data_img), "%s", argv[++i]);
    else {
      printf("未知参数: %s\n\n", a);
      vm_usage();
      return 2;
    }
  }

  if (getenv("WEMVM_NOBAT") && getenv("WEMVM_NOBAT")[0] == '1') g_bat_pct = -1;
  if (getenv("WEMVM_EPOCH_BASE")) g_epoch0 = strtoull(getenv("WEMVM_EPOCH_BASE"), NULL, 10);

  if (!vm_boot(fresh)) return 1;
  frame_draw();
  tick(800);

  int n_ok = 0, n_skip = 0;
  if (!no_apps) {
    if (!vm_load_apps(apps_dir, &n_ok, &n_skip)) return 1;
    vm_printf("[vm] 已加载 %d 个应用，跳过 %d 个；启动器现有 %d 个应用\n", n_ok, n_skip, g_napps);
  }
  /* 启动器截图放在加载之后：这样图里就能看到目录里的应用。
   * 光 apps_scan() 不够——home 应用在 on_start 时才调 sys.list_apps()，
   * 所以必须重开一次 home，帧缓冲才会画出新应用。 */
  if (g_want_shots) {
    shell_launch(g_sim, "home");
    tick(32);
    vm_shot("boot");
  }

  if (do_list) {
    vm_list_apps();
    return 0;
  }

  if (do_check) {
    int bad = 0, total = 0;
    for (int i = 0; i < g_napps; i++) {
      if (!g_apps[i].is_user) continue; /* 内置系统应用不在校验范围 */
      total++;
      if (!vm_check_app(g_apps[i].id)) bad++;
    }
    printf("[check] 校验 %d 个用户应用，失败 %d 个\n", total, bad);
    return bad;
  }

  if (run_id) {
    shell_launch(g_sim, run_id);
    tick(16);
    if (g_err_active) {
      vm_printf("[err] %s line=%ld fn=%s msg=%s\n", run_id, (long)g_app.vm.err_line,
                g_app.vm.err_fn[0] ? g_app.vm.err_fn : "<module>", g_app.vm.errbuf);
      g_fails++;
    }
    if (g_want_shots) vm_shot("run");
  }

  if (script) {
    vm_run_script(script);
  } else {
    ticks(frames * 16, 16);
  }

  if (g_want_shots) vm_shot("final");

  if (g_err_active) {
    vm_printf("[err] %s line=%ld fn=%s msg=%s\n", g_cur_id, (long)g_app.vm.err_line,
              g_app.vm.err_fn[0] ? g_app.vm.err_fn : "<module>", g_app.vm.errbuf);
    g_fails++;
  }

  vm_state("end");
  printf("RESULT %s fails=%d\n", g_fails ? "FAIL" : "PASS", g_fails);
  return g_fails ? 1 : 0;
}
