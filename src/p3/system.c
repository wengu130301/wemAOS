/* wemAOS P3 系统外壳：
 *  - wemfs 数据区挂载、设置持久化、系统应用种子
 *  - 应用管理：单进程内每个应用独立 VM，切换时重建，数据按应用 id 隔离
 *  - 输入路由：触摸/按键/屏幕键盘/返回桌面/电源菜单
 *  - 系统浮层：返回桌面胶囊、状态栏（时钟/电量）、提示条、电源菜单、错误卡片
 *  - sys 模块：时间/日期/电量/亮度/设置/存储/应用/文件/提示
 */
#include "hw.h"
#include "sys_sources.h"
#include "net/netcore.h"
#include "net/netdev.h"
#include "net/crypto.h"
#include "net/fwload.h"
#include "net/wifi.h"
#include "net/cell.h"

#define SH_MAX_APPS 32
#define SH_VERSION "P3.14"

/* 启动检查点：写日志并立刻刷到 logdump 分区（设备端 flush 由 tail.c 注入；主机端 sim.c 提供空实现）。
 * 即使 init 在后续步骤崩溃/挂死，logdump 里也能看到最后到达的检查点。 */
static void flush_debug_to_logdump(void);
#define P3_CKPT(tag) do { dstr("ckpt " tag "\n"); flush_debug_to_logdump(); } while (0)

typedef struct {
  char id[16];
  char name[28];
  char glyph[8];
  u32 color;
  u8 is_user;
} sh_App;

static sh_App g_apps[SH_MAX_APPS];
static int g_napps;

static char g_cur_id[16];
static int g_cur_is_home;
static char g_pending_launch[16];
static u64 g_now_ms;
static u64 shell_now_fn(void) { return g_now_ms; }

static wemfs g_wfs;
static int g_fs_ready;
static int g_fs_persist;
static int g_fs_fresh;
static char g_src_buf[WEMFS_MAX_FILE + 1];
static wemfs_info g_listbuf[WEMFS_MAX_FILES];

static int g_set_brightness;
static int g_set_fmt24;
static int g_bat_pct;
static int g_bat_chg;
static u64 g_bat_ms;

static int g_screen_off;
static int g_power_menu;
static u64 g_power_down_t;
static int g_power_fired;
static int g_power_woke;
static int g_ignore_touch;
static char g_toast[160];
static u32 g_toast_len;
static u64 g_toast_until;
static void shell_toast_c(const char *msg, u32 len);

/* P3.3 联网时间 / 网络状态（设备端由后台子进程写 /tmp/wem_net_state，主机端可由测试注入） */
static i64 g_time_synced;
static char g_time_server[64];
static int g_time_src;            /* 0 未对时 / 1 上次同步恢复 / 2 NTP */
static int g_net_ok;
static int g_net_stage;
static char g_net_iface[16];
static char g_net_ip[24];
static char g_net_err[96];
static u32 g_net_dns1, g_net_dns2;
static u64 g_net_poll_t;
static i64 g_net_ntp_seen;
static const char *const g_ntp_servers[] = {
  "ntp.aliyun.com", "cn.ntp.org.cn", "ntp.tencent.com", "time.windows.com", "pool.ntp.org", "203.107.6.88"
};
#define SH_NTP_NSRV 6

static int g_err_active;
static int g_err_is_home;
static u64 g_err_time;

/* ------------------------------------------------------------ 小工具 */
static int sh_len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int sh_streq(const char *a, const char *b) {
  while (*a && *b) { if (*a != *b) return 0; a++; b++; }
  return *a == *b;
}
static int sh_starts(const char *s, const char *pre) {
  while (*pre) { if (*s != *pre) return 0; s++; pre++; }
  return 1;
}
static int sh_ends(const char *s, const char *suf) {
  int sl = sh_len(s), fl = sh_len(suf);
  if (fl > sl) return 0;
  return sh_streq(s + sl - fl, suf);
}
static void sh_copy(char *dst, const char *src, int cap) {
  int i = 0;
  while (src[i] && i < cap - 1) { dst[i] = src[i]; i++; }
  dst[i] = 0;
}
static int sh_utoa(char *dst, u64 v) {
  char tmp[24];
  int n = 0;
  if (v == 0) { dst[0] = '0'; return 1; }
  while (v) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
  for (int i = 0; i < n; i++) dst[i] = tmp[n - 1 - i];
  return n;
}
static int sh_seqi(const char *a, const char *b) {
  while (*a && *b) { if (*a != *b) return 0; a++; b++; }
  return *a == *b;
}
static int sh_cmp(const char *a, const char *b) {
  while (*a && *b && *a == *b) { a++; b++; }
  return (int)(u8)*a - (int)(u8)*b;
}

/* ------------------------------------------------------------ 系统应用表 */
typedef struct {
  const char *id;
  const char *name;
  const char *glyph;
  u32 color;
  const char *src;
  u32 len;
} sh_SysApp;

static const sh_SysApp g_systab[] = {
  {"home", "启动器", "瓷", 0xFFE1552A, g_src_home, (u32)sizeof(g_src_home)},
  {"settings", "设置", "设", 0xFFFFD08C, g_src_settings, (u32)sizeof(g_src_settings)},
  {"clock", "时钟", "钟", 0xFF3FB6A8, g_src_clock, (u32)sizeof(g_src_clock)},
  {"notes", "便签", "签", 0xFFE1552A, g_src_notes, (u32)sizeof(g_src_notes)},
  {"calc", "计算器", "算", 0xFF6E8FD8, g_src_calc, (u32)sizeof(g_src_calc)},
  {"files", "文件", "文", 0xFFB89B72, g_src_files, (u32)sizeof(g_src_files)},
  {"browser", "浏览器", "览", 0xFFD9A441, g_src_browser, (u32)sizeof(g_src_browser)},
  {"diag", "诊断", "诊", 0xFF6B7A8F, g_src_diag, (u32)sizeof(g_src_diag)},
  /* 网络入口（P3.11 隐藏，P3.14 恢复）：追加在表尾，避免打乱既有图标位置 */
  {"net", "网络", "网", 0xFF4FA3D9, g_src_net, (u32)sizeof(g_src_net)},
};
#define SH_NSYS ((int)(sizeof(g_systab) / sizeof(g_systab[0])))

static int sh_valid_id(const char *s, int len) {
  if (len < 1 || len > 12) return 0;
  for (int i = 0; i < len; i++) {
    char c = s[i];
    int ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!ok) return 0;
  }
  return 1;
}
static void sh_first_utf8(const char *s, char *out, int cap) {
  out[0] = 0;
  if (!s || !s[0]) return;
  u8 c = (u8)s[0];
  int n = 1;
  if ((c & 0xE0) == 0xC0) n = 2;
  else if ((c & 0xF0) == 0xE0) n = 3;
  else if ((c & 0xF8) == 0xF0) n = 4;
  int l = 0;
  while (s[l] && l < n && l < cap - 1) { out[l] = s[l]; l++; }
  out[l] = 0;
}
static void sh_name_from_src(const char *src, u32 len, const char *id, char *out, int cap) {
  sh_copy(out, id, cap);
  if (len < 5) return;
  /* 在文件开头连续注释/空行里找 "name:显示名"；系统种子脚本前面可能拼了 lib.wpy 的多行注释 */
  u32 pos = 0;
  for (int line = 0; line < 400 && pos < len; line++) {
    u32 e = pos;
    while (e < len && src[e] != '\n' && src[e] != '\r') e++;
    if (e > pos && src[pos] == '#') {
      for (u32 i = pos + 1; i + 5 <= e && i < pos + 80; i++) {
        if (src[i] == 'n' && src[i + 1] == 'a' && src[i + 2] == 'm' &&
            src[i + 3] == 'e' && src[i + 4] == ':') {
          u32 p = i + 5;
          while (p < e && (src[p] == ' ' || src[p] == '\t')) p++;
          u32 q = p;
          while (q < e && q - p < (u32)(cap - 1)) q++;
          while (q > p && (src[q - 1] == ' ' || src[q - 1] == '\t')) q--;
          u32 n = q - p;
          if (n > (u32)(cap - 1)) {
            n = (u32)(cap - 1);
            while (n > 0 && ((u8)src[p + n] & 0xC0) == 0x80) n--;
          }
          if (n > 0) {
            for (u32 j = 0; j < n; j++) out[j] = src[p + j];
            out[n] = 0;
          }
          return;
        }
      }
    }
    else if (e > pos) {
      break; /* 遇到正文代码，头部注释已结束 */
    }
    pos = e;
    while (pos < len && (src[pos] == '\n' || src[pos] == '\r')) pos++;
  }
}

static void apps_add(const char *id, const char *name, const char *glyph, u32 color, int is_user) {
  if (g_napps >= SH_MAX_APPS) return;
  for (int i = 0; i < g_napps; i++)
    if (sh_streq(g_apps[i].id, id)) return;
  sh_App *a = &g_apps[g_napps++];
  sh_copy(a->id, id, sizeof(a->id));
  sh_copy(a->name, name, sizeof(a->name));
  sh_copy(a->glyph, glyph, sizeof(a->glyph));
  a->color = color;
  a->is_user = (u8)(is_user ? 1 : 0);
}

static void apps_scan(void) {
  g_napps = 0;
  for (int i = 0; i < SH_NSYS; i++) {
    if (sh_streq(g_systab[i].id, "home")) continue;
    apps_add(g_systab[i].id, g_systab[i].name, g_systab[i].glyph, g_systab[i].color, 0);
  }
  if (!g_fs_ready) return;
  int n = wemfs_list(&g_wfs, g_listbuf, WEMFS_MAX_FILES);
  for (int i = 0; i < n; i++) {
    const char *nm = g_listbuf[i].name;
    if (!sh_starts(nm, "u.") || !sh_ends(nm, ".wpy")) continue;
    int nl = sh_len(nm);
    int idlen = nl - 4 - 2;
    if (!sh_valid_id(nm + 2, idlen)) continue;
    char id[16];
    for (int k = 0; k < idlen; k++) id[k] = nm[2 + k];
    id[idlen] = 0;
    char disp[28];
    sh_copy(disp, id, sizeof(disp));
    u32 rl = 0;
    int r = wemfs_read(&g_wfs, nm, g_src_buf, (u32)sizeof(g_src_buf), &rl);
    if (r >= 0) sh_name_from_src(g_src_buf, rl, id, disp, sizeof(disp));
    char glyph[8];
    sh_first_utf8(disp, glyph, sizeof(glyph));
    if (!glyph[0]) sh_copy(glyph, "件", sizeof(glyph));
    apps_add(id, disp, glyph, 0xFF3FB6A8, 1);
  }
}

/* ------------------------------------------------------------ U盘侧载（P3.11） */
#include "udisk.h"

/* ------------------------------------------------------------ 日志 */
static void persist_log(void) {
  hw_persist_log();
  if (g_fs_ready) {
    u32 n = dbg_len;
    if (n > 120u * 1024u) n = 120u * 1024u;
    wemfs_write(&g_wfs, "wem.log", dbg, n);
  }
}
static void log_app_error(const char *when) {
  dstr("app error app="); dstr(g_cur_id[0] ? g_cur_id : "?");
  dstr(" when="); dstr(when);
  dstr(" line="); dnum((long)g_app.vm.err_line);
  dstr(" fn="); dstr(g_app.vm.err_fn[0] ? g_app.vm.err_fn : "<module>");
  dstr(" msg="); dstr(g_app.vm.errbuf); dstr("\n");
}

/* ------------------------------------------------------------ 设置 */
static void settings_defaults(void) {
  g_set_brightness = 80;
  g_set_fmt24 = 1;
}
static void apply_brightness(void) {
  if (g_screen_off) hw_set_brightness(0);
  else hw_set_brightness(g_set_brightness);
}
static int sh_kv_int(const char *buf, int len, const char *key, int *out) {
  int kl = sh_len(key);
  for (int i = 0; i + kl <= len; i++) {
    if (i > 0 && buf[i - 1] != '\n') continue;
    int m = 1;
    for (int j = 0; j < kl; j++) if (buf[i + j] != key[j]) { m = 0; break; }
    if (!m) continue;
    int p = i + kl, v = 0, any = 0;
    while (p < len && buf[p] >= '0' && buf[p] <= '9') { v = v * 10 + (buf[p] - '0'); p++; any = 1; }
    if (any) { *out = v; return 1; }
  }
  return 0;
}
static void settings_load(void) {
  settings_defaults();
  if (!g_fs_ready) return;
  static char b[512];
  int n = wemfs_read(&g_wfs, "cfg.txt", b, (u32)sizeof(b), 0);
  if (n < 0) return;
  int v = 0;
  if (sh_kv_int(b, n, "brightness=", &v)) {
    if (v < 5) v = 5;
    if (v > 100) v = 100;
    g_set_brightness = v;
  }
  if (sh_kv_int(b, n, "fmt24=", &v)) g_set_fmt24 = v ? 1 : 0;
}
static void settings_save(void) {
  if (!g_fs_ready) return;
  char b[96];
  int n = 0;
  const char *p = "brightness=";
  while (*p) b[n++] = *p++;
  n += sh_utoa(b + n, (u64)g_set_brightness);
  const char *q = "\nfmt24=";
  while (*q) b[n++] = *q++;
  n += sh_utoa(b + n, (u64)g_set_fmt24);
  b[n++] = '\n';
  wemfs_write(&g_wfs, "cfg.txt", b, (u32)n);
}

/* ------------------------------------------------------------ 联网时间状态 */
static int sh_kv_text(const char *buf, int len, const char *key, char *out, int cap) {
  int kl = sh_len(key);
  for (int i = 0; i + kl <= len; i++) {
    if (i > 0 && buf[i - 1] != '\n') continue;
    int m = 1;
    for (int j = 0; j < kl; j++) if (buf[i + j] != key[j]) { m = 0; break; }
    if (!m) continue;
    int p = i + kl, q = 0;
    while (p < len && buf[p] != '\n' && buf[p] != '\r' && q < cap - 1) out[q++] = buf[p++];
    out[q] = 0;
    return 1;
  }
  return 0;
}
static void time_persist(void) {
  if (!g_fs_ready) return;
  char b[160];
  int n = 0;
  const char *a = "epoch=";
  while (*a) b[n++] = *a++;
  n += sh_utoa(b + n, (u64)g_time_synced);
  const char *c = "\nserver=";
  while (*c) b[n++] = *c++;
  for (int i = 0; g_time_server[i] && n < 150; i++) b[n++] = g_time_server[i];
  b[n++] = '\n';
  wemfs_write(&g_wfs, "time.txt", b, (u32)n);
}
static void time_apply(i64 ep, const char *server, int src, int persist) {
  if (ep <= 1700000000LL) return;
  hw_set_epoch(ep);
  g_time_synced = ep;
  g_time_src = src;
  sh_copy(g_time_server, server ? server : "", sizeof(g_time_server));
  if (persist) time_persist();
  dstr("time sync ep="); dnum((long)ep); dstr(" src="); dnum(src);
  dstr(" server="); dstr(g_time_server); dstr("\n");
}
static void time_restore(void) {
  if (!g_fs_ready) return;
  char b[192], sv[64];
  int n = wemfs_read(&g_wfs, "time.txt", b, sizeof(b), 0);
  if (n <= 0) return;
  int v = 0;
  if (!sh_kv_int(b, n, "epoch=", &v)) return;
  i64 ep = (i64)v;
  if (ep <= 1700000000LL) return;
  sv[0] = 0;
  sh_kv_text(b, n, "server=", sv, sizeof(sv));
  if (hw_epoch() < 1700000000ULL) hw_set_epoch(ep);
  g_time_synced = ep;
  g_time_src = 1;
  sh_copy(g_time_server, sv, sizeof(g_time_server));
  dstr("time restored ep="); dnum((long)ep); dstr(" server="); dstr(g_time_server); dstr("\n");
}
static void net_state_poll(int force) {
  if (!force) {
    if (g_net_poll_t && g_now_ms - g_net_poll_t < 700) return;
  }
  g_net_poll_t = g_now_ms;
  char b[1024];
  int n = hw_read_state(b, sizeof(b));
  if (n <= 0) return;
  if (n > (int)sizeof(b) - 1) n = (int)sizeof(b) - 1;
  b[n] = 0;
  /* 只采信完整的一行结尾状态（设备端用 tmp+rename 原子替换，半写内容直接丢弃） */
  if (b[n - 1] != '\n') return;
  int v = 0, changed = 0;
  char sv[96];
  if (sh_kv_int(b, n, "net=", &v)) { int ok = v ? 1 : 0; if (ok != g_net_ok) { g_net_ok = ok; changed = 1; } }
  if (sh_kv_text(b, n, "stage=", sv, sizeof(sv))) { int stg = 0; for (int i = 0; sv[i]; i++) if (sv[i] >= '0' && sv[i] <= '9') stg = stg * 10 + (sv[i] - '0'); if (stg != g_net_stage) { g_net_stage = stg; changed = 1; } }
  if (sh_kv_text(b, n, "iface=", sv, sizeof(sv)) && !sh_streq(sv, g_net_iface)) { sh_copy(g_net_iface, sv, sizeof(g_net_iface)); changed = 1; }
  if (sh_kv_text(b, n, "ip=", sv, sizeof(sv)) && !sh_streq(sv, g_net_ip)) { sh_copy(g_net_ip, sv, sizeof(g_net_ip)); changed = 1; }
  if (sh_kv_text(b, n, "err=", sv, sizeof(sv)) && !sh_streq(sv, g_net_err)) { sh_copy(g_net_err, sv, sizeof(g_net_err)); changed = 1; }
  u32 d1 = 0, d2 = 0;
  char tmp[24];
  if (sh_kv_text(b, n, "dns1=", tmp, sizeof(tmp))) n_parse_ip(tmp, &d1);
  if (sh_kv_text(b, n, "dns2=", tmp, sizeof(tmp))) n_parse_ip(tmp, &d2);
  if (d1 || d2) {
    if (d1 != g_net_dns1 || d2 != g_net_dns2) {
      g_net_dns1 = d1; g_net_dns2 = d2;
      net_set_dns(d1, d2);
      changed = 1;
    }
  }
  int ntp = 0;
  if (sh_kv_int(b, n, "ntp=", &ntp) && (i64)ntp > 1700000000LL && (i64)ntp != g_net_ntp_seen) {
    g_net_ntp_seen = (i64)ntp;
    sv[0] = 0;
    sh_kv_text(b, n, "server=", sv, sizeof(sv));
    time_apply((i64)ntp, sv, 2, 1);
    shell_toast_c("时间已同步", 15);
    changed = 1;
  }
  if (changed) {
    dstr("net state ok="); dnum(g_net_ok); dstr(" iface="); dstr(g_net_iface);
    dstr(" ip="); dstr(g_net_ip); dstr(" err="); dstr(g_net_err); dstr("\n");
  }
}

/* ------------------------------------------------------------ 时间/日期 */
static i64 sh_local_epoch(void) { return (i64)hw_epoch() + 8 * 3600; }
static void sh_clock_str(char *out, int with_sec) {
  i64 e = sh_local_epoch();
  int sod = (int)(e % 86400);
  if (sod < 0) sod += 86400;
  int h = sod / 3600, m = (sod / 60) % 60, s = sod % 60;
  int n = 0;
  if (!g_set_fmt24) {
    const char *ap = h < 12 ? "AM " : "PM ";
    while (*ap) out[n++] = *ap++;
    int h12 = h % 12;
    if (h12 == 0) h12 = 12;
    h = h12;
  }
  out[n++] = (char)('0' + h / 10);
  out[n++] = (char)('0' + h % 10);
  out[n++] = ':';
  out[n++] = (char)('0' + m / 10);
  out[n++] = (char)('0' + m % 10);
  if (with_sec) {
    out[n++] = ':';
    out[n++] = (char)('0' + s / 10);
    out[n++] = (char)('0' + s % 10);
  }
  out[n] = 0;
}
static void sh_civil_from_days(i64 z, int *yy, int *mm, int *dd) {
  z += 719468;
  i64 era = (z >= 0 ? z : z - 146096) / 146097;
  u32 doe = (u32)(z - era * 146097);
  u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  i64 y = (i64)yoe + era * 400;
  u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  u32 mp = (5 * doy + 2) / 153;
  u32 d = doy - (153 * mp + 2) / 5 + 1;
  u32 m = mp + (mp < 10 ? 3 : (u32)-9);
  *yy = (int)(y + (m <= 2 ? 1 : 0));
  *mm = (int)m;
  *dd = (int)d;
}
static i64 sh_local_days(void) {
  i64 e = sh_local_epoch();
  i64 d = e / 86400;
  if (e < 0 && e % 86400) d--;
  return d;
}
static void sh_date_str(char *out, int cn) {
  int y, m, d;
  sh_civil_from_days(sh_local_days(), &y, &m, &d);
  int n = 0;
  char tmp[8];
  int tn = sh_utoa(tmp, (u64)y);
  for (int i = 0; i < tn; i++) out[n++] = tmp[i];
  if (cn) {
    const char *s1 = "年"; while (*s1) out[n++] = *s1++;
    tn = sh_utoa(tmp, (u64)m); for (int i = 0; i < tn; i++) out[n++] = tmp[i];
    const char *s2 = "月"; while (*s2) out[n++] = *s2++;
    tn = sh_utoa(tmp, (u64)d); for (int i = 0; i < tn; i++) out[n++] = tmp[i];
    const char *s3 = "日"; while (*s3) out[n++] = *s3++;
  } else {
    out[n++] = '-';
    out[n++] = (char)('0' + m / 10); out[n++] = (char)('0' + m % 10);
    out[n++] = '-';
    out[n++] = (char)('0' + d / 10); out[n++] = (char)('0' + d % 10);
  }
  out[n] = 0;
}
static const char *sh_weekday_str(void) {
  static const char *names[7] = {"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"};
  i64 days = sh_local_days();
  int wd = (int)(((days % 7) + 4 + 7) % 7);
  return names[wd & 7];
}

/* ------------------------------------------------------------ 平台数据读取 */
static void battery_update(u64 now) {
  if (g_bat_pct >= 0 && now - g_bat_ms < 1500) return;
  g_bat_ms = now;
  int pct = -1, chg = 0;
  hw_battery(&pct, &chg);
  g_bat_pct = pct;
  g_bat_chg = chg;
}

/* ------------------------------------------------------------ VM 容器构造 */
static wm_List *sh_list_new(wm_VM *vm, wm_Value *slot) {
  wm_List *l = (wm_List *)wm_obj_alloc(vm, WM_OBJ_LIST, (u32)sizeof(wm_List));
  if (!l) return 0;
  l->len = 0; l->cap = 0; l->items = 0;
  *slot = wm_make_obj((wm_Obj *)l);
  if (vm->nroots >= WM_ROOT_MAX) return 0;
  vm->roots[vm->nroots++] = slot;
  return l;
}
static wm_Dict *sh_dict_new(wm_VM *vm, wm_Value *slot) {
  wm_Dict *d = (wm_Dict *)wm_obj_alloc(vm, WM_OBJ_DICT, (u32)sizeof(wm_Dict));
  if (!d) return 0;
  d->len = 0; d->cap = 0; d->ents = 0;
  *slot = wm_make_obj((wm_Obj *)d);
  if (vm->nroots >= WM_ROOT_MAX) return 0;
  vm->roots[vm->nroots++] = slot;
  return d;
}
static int sh_list_add_str(wm_VM *vm, wm_List *l, const char *s, u32 len) {
  wm_Str *st = wm_vm_new_str(vm, s, len);
  if (!st) return 0;
  wm_Value v = wm_make_obj((wm_Obj *)st);
  if (vm->nroots >= WM_ROOT_MAX) return 0;
  vm->roots[vm->nroots++] = &v;
  int ok = wm_list_append(vm, l, v);
  vm->nroots--;
  return ok;
}
static int sh_dict_put_val(wm_VM *vm, wm_Dict *d, const char *key, wm_Value val) {
  wm_Str *ks = wm_vm_new_str(vm, key, (u32)sh_len(key));
  if (!ks) return 0;
  wm_Value kv = wm_make_obj((wm_Obj *)ks);
  wm_Value vv = val;
  if (vm->nroots + 2 > WM_ROOT_MAX) {
    /* 根表满：宁可报错也不能静默丢键，否则 wemthon 取键会变成「字典中不存在该键」 */
    wm_err(vm, "根表已满（字典构造失败）", 0);
    return 0;
  }
  vm->roots[vm->nroots++] = &kv;
  vm->roots[vm->nroots++] = &vv;
  int ok = wm_dict_set(vm, d, kv, vv);
  vm->nroots--;
  vm->nroots--;
  return ok;
}
static int sh_dict_put_str(wm_VM *vm, wm_Dict *d, const char *key, const char *s, u32 len) {
  wm_Str *vs = wm_vm_new_str(vm, s, len);
  if (!vs) return 0;
  wm_Value vv = wm_make_obj((wm_Obj *)vs);
  if (vm->nroots >= WM_ROOT_MAX) return 0;
  vm->roots[vm->nroots++] = &vv;
  int ok = sh_dict_put_val(vm, d, key, vv);
  vm->nroots--;
  return ok;
}
static int sh_dict_put_int(wm_VM *vm, wm_Dict *d, const char *key, i64 v) {
  return sh_dict_put_val(vm, d, key, wm_make_int(v));
}

/* ------------------------------------------------------------ 应用数据（wem.*） */
static int sh_data_validate(const char *name, u32 nlen, char *out, int cap) {
  if (nlen < 1 || nlen > 16) return 0;
  for (u32 i = 0; i < nlen; i++) {
    char c = name[i];
    int ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!ok) return 0;
  }
  /* d.<appid>.<name>，总长 <= 31 */
  int idl = sh_len(g_cur_id);
  if (2 + idl + 1 + (int)nlen > 31) return 0;
  int k = 0;
  out[k++] = 'd';
  out[k++] = '.';
  for (int i = 0; i < idl; i++) out[k++] = g_cur_id[i];
  out[k++] = '.';
  for (u32 i = 0; i < nlen; i++) out[k++] = name[i];
  out[k] = 0;
  return k < cap;
}
static int shell_fs_read_app(const char *name, u32 nlen, char **out, u32 *olen) {
  char full[40];
  if (!g_fs_ready || !g_cur_id[0]) return 0;
  if (!sh_data_validate(name, nlen, full, sizeof(full))) return 0;
  u32 rl = 0;
  int r = wemfs_read(&g_wfs, full, g_src_buf, (u32)sizeof(g_src_buf), &rl);
  if (r < 0) return 0;
  *out = g_src_buf;
  *olen = rl;
  return 1;
}
static int shell_fs_write_app(const char *name, u32 nlen, const char *data, u32 dlen) {
  char full[40];
  if (!g_fs_ready || !g_cur_id[0]) return 0;
  if (!sh_data_validate(name, nlen, full, sizeof(full))) return 0;
  return wemfs_write(&g_wfs, full, data, dlen);
}
static int shell_fs_delete_app(const char *name, u32 nlen) {
  char full[40];
  if (!g_fs_ready || !g_cur_id[0]) return 0;
  if (!sh_data_validate(name, nlen, full, sizeof(full))) return 0;
  return wemfs_delete(&g_wfs, full);
}
static int shell_fs_list_app(wm_VM *vm, wm_Value *ret) {
  wm_Value lv;
  wm_List *l = sh_list_new(vm, &lv);
  if (!l) return 0;
  if (g_fs_ready && g_cur_id[0]) {
    char pfx[24];
    int k = 0;
    pfx[k++] = 'd'; pfx[k++] = '.';
    int idl = sh_len(g_cur_id);
    for (int i = 0; i < idl; i++) pfx[k++] = g_cur_id[i];
    pfx[k++] = '.';
    pfx[k] = 0;
    int plen = k;
    int n = wemfs_list(&g_wfs, g_listbuf, WEMFS_MAX_FILES);
    for (int i = 0; i < n; i++) {
      const char *nm = g_listbuf[i].name;
      if (!sh_starts(nm, pfx)) continue;
      int nl = sh_len(nm);
      if (nl <= plen) continue;
      sh_list_add_str(vm, l, nm + plen, (u32)(nl - plen));
    }
  }
  vm->nroots--;
  *ret = lv;
  return 1;
}

/* ------------------------------------------------------------ 键盘/提示 */
static int shell_kb_open(const char *title, u32 tlen, const char *initial, u32 ilen) {
  if (!g_app.inited || g_app.vm.has_err || g_screen_off) return 0;
  kb_open(title, tlen, initial, ilen);
  dstr("kb open\n");
  return 1;
}
static void shell_toast_c(const char *msg, u32 len) {
  if (len > sizeof(g_toast) - 1) {
    len = (u32)sizeof(g_toast) - 1;
    while (len > 0 && ((u8)msg[len] & 0xC0) == 0x80) len--;
  }
  for (u32 i = 0; i < len; i++) g_toast[i] = msg[i];
  g_toast[len] = 0;
  g_toast_len = len;
  g_toast_until = g_now_ms + 1600;
}

/* ------------------------------------------------------------ 应用启动/切换 */
static void shell_app_out(const char *s) {
  dstr("[wpy "); dstr(g_cur_id[0] ? g_cur_id : "?"); dstr("] ");
  dstr(s);
  if (dbg_len > 0 && dbg[dbg_len - 1] != '\n') dstr("\n");
}

static int sh_read_src(const char *name, const char **out, u32 *outlen) {
  if (!g_fs_ready) return 0;
  u32 rl = 0;
  int r = wemfs_read(&g_wfs, name, g_src_buf, (u32)sizeof(g_src_buf), &rl);
  if (r < 0) return 0;
  *out = g_src_buf;
  *outlen = rl;
  return 1;
}
static int sh_load_source(const char *id, const char **out, u32 *outlen) {
  char name[32];
  for (int i = 0; i < SH_NSYS; i++) {
    if (!sh_streq(g_systab[i].id, id)) continue;
    int k = 0;
    name[k++] = 's'; name[k++] = '.';
    for (const char *p = id; *p; p++) name[k++] = *p;
    const char *suf = ".wpy";
    while (*suf) name[k++] = *suf++;
    name[k] = 0;
    if (sh_read_src(name, out, outlen)) return 1;
    *out = g_systab[i].src;
    *outlen = g_systab[i].len;
    return 1;
  }
  int idl = sh_len(id);
  if (!sh_valid_id(id, idl)) return 0;
  int k = 0;
  name[k++] = 'u'; name[k++] = '.';
  for (int i = 0; i < idl; i++) name[k++] = id[i];
  const char *suf = ".wpy";
  while (*suf) name[k++] = *suf++;
  name[k] = 0;
  return sh_read_src(name, out, outlen);
}

static void enter_error(u64 now, const char *when) {
  g_err_active = 1;
  g_err_time = now;
  g_err_is_home = g_cur_is_home;
  kb_close();
  g_power_menu = 0;
  g_ignore_touch = 0;
  log_app_error(when);
  persist_log();
}

static void shell_launch(u64 now, const char *id) {
  g_now_ms = now;
  sh_copy(g_cur_id, id, sizeof(g_cur_id));
  g_cur_is_home = sh_streq(id, "home") ? 1 : 0;
  g_pending_launch[0] = 0;
  g_err_active = 0;
  g_power_menu = 0;
  kb_close();
  g_toast_until = 0;
  const char *src = 0;
  u32 len = 0;
  u64 t0 = now;
  app_setup(shell_app_out, shell_now_fn);
  int ok = 0;
  if (sh_load_source(id, &src, &len)) {
    dstr("launch "); dstr(id); dstr(" bytes="); dnum((long)len); dstr("\n");
    ok = app_load(src, len, now);
  } else {
    wm_err(&g_app.vm, "无法读取应用源码", 0);
  }
  dstr("launch "); dstr(id); dstr(" ok="); dstr(ok ? "1" : "0"); dstr(" ms="); dnum((long)(now - t0));
  dstr("\n");
  if (!ok) {
    dstr("launch FAIL "); dstr(id); dstr("\n");
    enter_error(now, "load");
  }
}

static void process_pending(u64 now, int from_touch) {
  if (!g_pending_launch[0]) return;
  char id[16];
  sh_copy(id, g_pending_launch, sizeof(id));
  g_pending_launch[0] = 0;
  shell_launch(now, id);
  if (from_touch) g_ignore_touch = 1;
}

static void handle_event_fail(u64 now) {
  if (g_app.quit) {
    shell_launch(now, "home");
    g_ignore_touch = 1;
    return;
  }
  enter_error(now, "event");
}

/* ------------------------------------------------------------ sys 模块内建 */
static int sh_arg_str(wm_VM *vm, int argc, wm_Value *args, int i, const char **p, u32 *len) {
  if (i >= argc || args[i].t != WM_V_OBJ || !args[i].u.o || args[i].u.o->type != WM_OBJ_STR) {
    wm_err(vm, "参数需要字符串", 0);
    return 0;
  }
  wm_Str *s = (wm_Str *)args[i].u.o;
  *p = s->data;
  *len = s->len;
  return 1;
}
static int sh_arg_int(wm_VM *vm, int argc, wm_Value *args, int i, i64 def, i64 *out) {
  if (i >= argc) { *out = def; return 1; }
  if (!wm_value_is_num(args[i])) { wm_err(vm, "参数需要数字", 0); return 0; }
  *out = (i64)wm_to_double(args[i]);
  return 1;
}
static int sys_ret_str(wm_VM *vm, wm_Value *ret, const char *s) {
  wm_Str *st = wm_vm_new_str(vm, s, (u32)sh_len(s));
  if (!st) return 0;
  *ret = wm_make_obj((wm_Obj *)st);
  return 1;
}

static int sys_b_clock(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  char b[24];
  sh_clock_str(b, 0);
  return sys_ret_str(vm, ret, b);
}
static int sys_b_clock_sec(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  char b[24];
  sh_clock_str(b, 1);
  return sys_ret_str(vm, ret, b);
}
static int sys_b_date(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  char b[24];
  sh_date_str(b, 0);
  return sys_ret_str(vm, ret, b);
}
static int sys_b_date_cn(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  char b[40];
  sh_date_str(b, 1);
  return sys_ret_str(vm, ret, b);
}
static int sys_b_weekday(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  return sys_ret_str(vm, ret, sh_weekday_str());
}
static int sys_b_now_ms(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)vm; (void)argc; (void)args;
  *ret = wm_make_int((i64)g_now_ms);
  return 1;
}
static int sys_b_epoch(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)vm; (void)argc; (void)args;
  *ret = wm_make_int((i64)hw_epoch());
  return 1;
}
static int sys_b_battery(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)vm; (void)argc; (void)args;
  battery_update(g_now_ms);
  *ret = wm_make_int((i64)g_bat_pct);
  return 1;
}
static int sys_b_charging(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)vm; (void)argc; (void)args;
  battery_update(g_now_ms);
  *ret = wm_make_int((i64)(g_bat_chg ? 1 : 0));
  return 1;
}
static int sys_b_brightness(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)vm; (void)argc; (void)args;
  *ret = wm_make_int((i64)g_set_brightness);
  return 1;
}
static int sys_b_set_brightness(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  i64 v = 0;
  if (!sh_arg_int(vm, argc, args, 0, g_set_brightness, &v)) return 0;
  if (v < 1) v = 1;
  if (v > 100) v = 100;
  g_set_brightness = (int)v;
  apply_brightness();
  settings_save();
  *ret = wm_make_int(v);
  return 1;
}
static int sys_b_get(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *k; u32 kl;
  if (!sh_arg_str(vm, argc, args, 0, &k, &kl)) return 0;
  if (sh_streq(k, "brightness")) *ret = wm_make_int((i64)g_set_brightness);
  else if (sh_streq(k, "fmt24")) *ret = wm_make_int((i64)g_set_fmt24);
  else *ret = wm_make_int(-1);
  return 1;
}
static int sys_b_set(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *k; u32 kl; i64 v = 0;
  if (!sh_arg_str(vm, argc, args, 0, &k, &kl)) return 0;
  if (!sh_arg_int(vm, argc, args, 1, 0, &v)) return 0;
  if (sh_streq(k, "brightness")) {
    if (v < 1) v = 1;
    if (v > 100) v = 100;
    g_set_brightness = (int)v;
    apply_brightness();
    settings_save();
    *ret = wm_make_int(v);
  } else if (sh_streq(k, "fmt24")) {
    g_set_fmt24 = v ? 1 : 0;
    settings_save();
    *ret = wm_make_int((i64)g_set_fmt24);
  } else {
    *ret = wm_make_int(-1);
  }
  return 1;
}
static int sys_b_storage(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  wm_Value dv;
  wm_Dict *d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  u64 total_b = g_fs_ready ? g_wfs.total_blocks : 0;
  u64 next_b = g_fs_ready ? g_wfs.next_free : 0;
  sh_dict_put_int(vm, d, "ok", g_fs_ready ? 1 : 0);
  sh_dict_put_int(vm, d, "persist", g_fs_persist ? 1 : 0);
  sh_dict_put_int(vm, d, "fresh", g_fs_fresh ? 1 : 0);
  sh_dict_put_int(vm, d, "files", (i64)g_wfs.nfiles);
  sh_dict_put_int(vm, d, "total_mb", (i64)(total_b / 256));
  sh_dict_put_int(vm, d, "used_mb", (i64)(g_fs_ready ? g_wfs.used_blocks / 256 : 0));
  sh_dict_put_int(vm, d, "free_mb", (i64)(total_b > next_b ? (total_b - next_b) / 256 : 0));
  vm->nroots--;
  *ret = dv;
  return 1;
}
static int sys_b_list_apps(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  apps_scan();
  wm_Value lv;
  wm_List *l = sh_list_new(vm, &lv);
  if (!l) return 0;
  for (int i = 0; i < g_napps; i++) {
    wm_Value dv;
    wm_Dict *d = sh_dict_new(vm, &dv);
    if (!d) break;
    sh_dict_put_str(vm, d, "id", g_apps[i].id, (u32)sh_len(g_apps[i].id));
    sh_dict_put_str(vm, d, "name", g_apps[i].name, (u32)sh_len(g_apps[i].name));
    sh_dict_put_str(vm, d, "glyph", g_apps[i].glyph, (u32)sh_len(g_apps[i].glyph));
    sh_dict_put_int(vm, d, "color", (i64)g_apps[i].color);
    sh_dict_put_int(vm, d, "user", g_apps[i].is_user ? 1 : 0);
    wm_list_append(vm, l, dv);
    vm->nroots--; /* 弹出字典根 */
  }
  vm->nroots--;
  *ret = lv;
  return 1;
}
static int sys_b_launch(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *id; u32 il;
  if (!sh_arg_str(vm, argc, args, 0, &id, &il)) return 0;
  apps_scan();
  int found = 0;
  for (int i = 0; i < g_napps; i++)
    if (sh_streq(g_apps[i].id, id)) { found = 1; break; }
  if (!found) {
    *ret = wm_make_int(0);
    return 1;
  }
  sh_copy(g_pending_launch, id, sizeof(g_pending_launch));
  *ret = wm_make_int(1);
  return 1;
}
static void sh_delete_prefix_files(const char *pfx) {
  for (int guard = 0; guard < 128; guard++) {
    int n = wemfs_list(&g_wfs, g_listbuf, WEMFS_MAX_FILES);
    int del = 0;
    for (int i = 0; i < n; i++) {
      if (sh_starts(g_listbuf[i].name, pfx)) {
        char nm[32];
        sh_copy(nm, g_listbuf[i].name, sizeof(nm));
        wemfs_delete(&g_wfs, nm);
        del = 1;
        break;
      }
    }
    if (!del) break;
  }
}
static int sys_b_uninstall(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *id; u32 il;
  if (!sh_arg_str(vm, argc, args, 0, &id, &il)) return 0;
  *ret = wm_make_int(0);
  if (!g_fs_ready) return 1;
  if (!sh_valid_id(id, sh_len(id))) return 1;
  int is_sys = 0;
  for (int i = 0; i < SH_NSYS; i++) if (sh_streq(g_systab[i].id, id)) is_sys = 1;
  if (is_sys) return 1;
  char name[32];
  int k = 0;
  name[k++] = 'u'; name[k++] = '.';
  for (const char *p = id; *p; p++) name[k++] = *p;
  const char *suf = ".wpy";
  while (*suf) name[k++] = *suf++;
  name[k] = 0;
  u32 sz = 0;
  if (!wemfs_exists(&g_wfs, name, &sz)) return 1;
  wemfs_delete(&g_wfs, name);
  char pfx[24];
  k = 0;
  pfx[k++] = 'd'; pfx[k++] = '.';
  for (const char *p = id; *p; p++) pfx[k++] = *p;
  pfx[k++] = '.';
  pfx[k] = 0;
  sh_delete_prefix_files(pfx);
  dstr("uninstall "); dstr(id); dstr("\n");
  apps_scan();
  *ret = wm_make_int(1);
  return 1;
}
static const char *sh_kind_of(const char *nm) {
  int nl = sh_len(nm);
  if (nl > 4 && sh_ends(nm, ".wpy")) {
    if (sh_starts(nm, "s.")) return "sys";
    if (sh_starts(nm, "u.")) return "app";
  }
  if (sh_starts(nm, "d.") && nl > 2) return "data";
  return "sys";
}
static int sys_b_fs_list(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  wm_Value lv;
  wm_List *l = sh_list_new(vm, &lv);
  if (!l) return 0;
  if (g_fs_ready) {
    int n = wemfs_list(&g_wfs, g_listbuf, WEMFS_MAX_FILES);
    for (int i = 0; i < n; i++) {
      wm_Value dv;
      wm_Dict *d = sh_dict_new(vm, &dv);
      if (!d) break;
      const char *nm = g_listbuf[i].name;
      sh_dict_put_str(vm, d, "name", nm, (u32)sh_len(nm));
      sh_dict_put_int(vm, d, "size", (i64)g_listbuf[i].size);
      sh_dict_put_str(vm, d, "kind", sh_kind_of(nm), (u32)sh_len(sh_kind_of(nm)));
      wm_list_append(vm, l, dv);
      vm->nroots--;
    }
  }
  vm->nroots--;
  *ret = lv;
  return 1;
}
static int sh_name_valid(const char *s, int len) {
  if (len < 1 || len > 31) return 0;
  for (int i = 0; i < len; i++) {
    char c = s[i];
    int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
             c == '.' || c == '_' || c == '-';
    if (!ok) return 0;
  }
  return 1;
}
static int sys_b_fs_read(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *nm; u32 nl;
  if (!sh_arg_str(vm, argc, args, 0, &nm, &nl)) return 0;
  *ret = wm_none();
  if (!g_fs_ready) return 1;
  if (!sh_name_valid(nm, (int)nl)) return 1;
  char full[36];
  for (u32 i = 0; i < nl; i++) full[i] = nm[i];
  full[nl] = 0;
  u32 rl = 0;
  int r = wemfs_read(&g_wfs, full, g_src_buf, (u32)sizeof(g_src_buf), &rl);
  if (r < 0) return 1;
  u32 n = rl;
  if (n > 8000) {
    n = 8000;
    while (n > 0 && ((u8)g_src_buf[n] & 0xC0) == 0x80) n--;
  }
  wm_Str *st = wm_vm_new_str(vm, g_src_buf, n);
  if (!st) return 0;
  *ret = wm_make_obj((wm_Obj *)st);
  return 1;
}
static int sys_b_fs_delete(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *nm; u32 nl;
  if (!sh_arg_str(vm, argc, args, 0, &nm, &nl)) return 0;
  *ret = wm_make_int(0);
  if (!g_fs_ready || !sh_name_valid(nm, (int)nl)) return 1;
  if (!(nl > 2 && nm[0] == 'd' && nm[1] == '.')) return 1; /* 仅允许删数据文件 */
  char full[36];
  for (u32 i = 0; i < nl; i++) full[i] = nm[i];
  full[nl] = 0;
  *ret = wm_make_int(wemfs_delete(&g_wfs, full) ? 1 : 0);
  return 1;
}
static int sys_b_toast(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *m; u32 ml;
  if (!sh_arg_str(vm, argc, args, 0, &m, &ml)) return 0;
  shell_toast_c(m, ml);
  *ret = wm_none();
  return 1;
}
static int sys_b_version(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)vm; (void)argc; (void)args;
  return sys_ret_str(vm, ret, "wemAOS " SH_VERSION);
}

static int sh_lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int sh_tag_eq(const char *a, int n, const char *b) {
  int bl = sh_len(b);
  if (n != bl) return 0;
  for (int i = 0; i < n; i++) if (sh_lower((u8)a[i]) != b[i]) return 0;
  return 1;
}
/* ------------------------------------------------------------ HTML 取文（浏览器内核） */
#define WEB_TEXT_CAP 34000
#define WEB_MAX_LINKS 48
static char g_web_text[WEB_TEXT_CAP + 1];
static char g_web_title[160];
typedef struct { char text[96]; char url[300]; } sh_WebLink;
static sh_WebLink g_web_links[WEB_MAX_LINKS];
static int g_web_nlinks;
static int g_web_trunc;
static u8 g_web_body[70000];

typedef struct { char *b; u32 len, cap; int space, pend_nl, trunc; } hw_Out;
static void hw_out_reset(hw_Out *o, char *b, u32 cap) {
  o->b = b; o->len = 0; o->cap = cap; o->space = 0; o->pend_nl = 0; o->trunc = 0;
}
static void hw_nl(hw_Out *o, int n) {
  if (o->len == 0) return;
  if (n > o->pend_nl) o->pend_nl = n;
  o->space = 0;
}
static void hw_put(hw_Out *o, const char *s, int n) {
  if (o->pend_nl > 0) {
    if (o->len > 0 && o->len < o->cap) o->b[o->len++] = '\n';
    if (o->pend_nl > 1 && o->len < o->cap) o->b[o->len++] = '\n';
    o->pend_nl = 0;
    o->space = 0;
  }
  for (int i = 0; i < n; i++) {
    if (o->len >= o->cap) { o->trunc = 1; return; }
    o->b[o->len++] = s[i];
  }
  o->space = 0;
}
static void hw_space(hw_Out *o) {
  if (o->pend_nl > 0 || o->len == 0 || o->space) return;
  if (o->len >= o->cap) { o->trunc = 1; return; }
  o->b[o->len++] = ' ';
  o->space = 1;
}
static int sh_utf8_put(u32 cp, char *out) {
  if (cp < 0x80) { out[0] = (char)cp; return 1; }
  if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
  if (cp < 0x10000) { out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[2] = (char)(0x80 | (cp & 0x3F)); return 3; }
  out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}
typedef struct { const char *n; u32 cp; } hw_Ent;
static const hw_Ent g_ents[] = {
  {"amp", 38}, {"lt", 60}, {"gt", 62}, {"quot", 34}, {"apos", 39}, {"nbsp", 160},
  {"ensp", 8194}, {"emsp", 8195}, {"thinsp", 8201}, {"middot", 183}, {"hellip", 8230},
  {"mdash", 8212}, {"ndash", 8211}, {"ldquo", 8220}, {"rdquo", 8221}, {"lsquo", 8216}, {"rsquo", 8217},
  {"laquo", 171}, {"raquo", 187}, {"copy", 169}, {"reg", 174}, {"trade", 8482}, {"times", 215},
  {"divide", 247}, {"deg", 176}, {"plusmn", 177}, {"bull", 8226}, {"euro", 8364}, {"yen", 165},
  {"pound", 163}, {"cent", 162}, {"sect", 167}, {"para", 182}, {"micro", 181}, {"frac12", 189},
  {"frac14", 188}, {"frac34", 190}, {"larr", 8592}, {"rarr", 8594}, {"uarr", 8593}, {"darr", 8595},
  {"lsaquo", 8249}, {"rsaquo", 8250}, {"permil", 8240}, {"dagger", 8224}, {"prime", 8242},
  {"zwj", 8205}, {"zwnj", 8204}, {"shy", 173}, {"iexcl", 161}, {"iquest", 191}, {"ordf", 170}, {"ordm", 186},
  {"sup2", 178}, {"sup3", 179}, {"not", 172},
};
/* s 指向 '&' 之后；out 输出 UTF-8（NUL 结尾）；返回消耗的字节数（含结尾 ';'），失败 0 */
static int html_entity(const char *s, int avail, char *out) {
  out[0] = 0;
  if (avail < 2) return 0;
  if (s[0] == '#') {
    int i = 1, hex = 0, st;
    u32 cp = 0;
    if (i < avail && (s[i] == 'x' || s[i] == 'X')) { hex = 1; i++; }
    st = i;
    while (i < avail) {
      char ch = s[i];
      int d = -1;
      if (ch >= '0' && ch <= '9') d = ch - '0';
      else if (hex && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
      else if (hex && ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
      else if (!hex && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
      else if (!hex && ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
      if (d < 0) break;
      cp = cp * (u32)(hex ? 16 : 10) + (u32)d;
      if (cp > 0x10FFFFu || i - st > 8) return 0;
      i++;
    }
    if (i == st || i >= avail || s[i] != ';' || cp == 0) return 0;
    if (cp >= 128 && cp < 160) cp = 160;
    sh_utf8_put(cp, out);
    return i + 1;
  }
  int nl = 0;
  while (nl < avail && nl < 12 && s[nl] != ';' && s[nl] != '&' && s[nl] != ' ') nl++;
  if (nl >= avail || s[nl] != ';') return 0;
  for (unsigned k = 0; k < sizeof(g_ents) / sizeof(g_ents[0]); k++) {
    const char *e = g_ents[k].n;
    int el = sh_len(e);
    if (el != nl) continue;
    int m = 1;
    for (int q = 0; q < nl; q++) if (sh_lower(s[q]) != e[q]) { m = 0; break; }
    if (!m) continue;
    sh_utf8_put(g_ents[k].cp, out);
    return nl + 1;
  }
  return 0;
}
static int html_attr(const u8 *a, u32 alen, const char *name, char *out, int cap) {
  int nl = sh_len(name);
  u32 i = 0;
  while (i < alen) {
    while (i < alen && (a[i] == ' ' || a[i] == '\t' || a[i] == '\n' || a[i] == '\r' || a[i] == '/')) i++;
    if (i >= alen) break;
    u32 ns = i;
    while (i < alen && a[i] != '=' && a[i] != ' ' && a[i] != '\t' && a[i] != '\n' && a[i] != '\r' && a[i] != '/') i++;
    u32 ne = i;
    while (i < alen && (a[i] == ' ' || a[i] == '\t' || a[i] == '\n' || a[i] == '\r')) i++;
    if (i >= alen || a[i] != '=') continue;
    i++;
    while (i < alen && (a[i] == ' ' || a[i] == '\t' || a[i] == '\n' || a[i] == '\r')) i++;
    u32 vs = 0, ve = 0;
    if (i < alen && (a[i] == '"' || a[i] == '\'')) {
      u8 q = a[i++];
      vs = i;
      while (i < alen && a[i] != q) i++;
      ve = i;
      if (i < alen) i++;
    } else {
      vs = i;
      while (i < alen && a[i] != ' ' && a[i] != '\t' && a[i] != '\n' && a[i] != '\r') i++;
      ve = i;
    }
    if ((int)(ne - ns) != nl) continue;
    int m = 1;
    for (int k = 0; k < nl; k++) if (sh_lower(a[ns + k]) != name[k]) { m = 0; break; }
    if (!m) continue;
    int o = 0;
    for (u32 k = vs; k < ve && o < cap - 1;) {
      if (a[k] == '&') {
        char tmp[8];
        int used = html_entity((const char *)a + k + 1, (int)(ve - k - 1), tmp);
        if (used > 0) {
          for (int q = 0; tmp[q] && o < cap - 1; q++) out[o++] = tmp[q];
          k += 1 + (u32)used;
          continue;
        }
      }
      out[o++] = (char)a[k++];
    }
    out[o] = 0;
    return 1;
  }
  return 0;
}
static int sh_has_prefix_ci(const char *s, const char *p) {
  while (*p) { if (sh_lower(*s) != *p) return 0; s++; p++; }
  return 1;
}
static void sh_url_base(const char *base, char *pre, int pcap, char *host, int hcap) {
  const char *p = base;
  if (sh_has_prefix_ci(p, "https://")) { sh_copy(pre, "https://", pcap); p += 8; }
  else { sh_copy(pre, "http://", pcap); if (sh_has_prefix_ci(p, "http://")) p += 7; }
  int n = 0;
  while (*p && *p != '/' && *p != '?' && *p != '#' && n < hcap - 1) host[n++] = *p++;
  host[n] = 0;
}
/* 把相对地址解析为绝对地址；无效/脚本链接输出空串 */
static void sh_url_resolve(const char *base, const char *rel, char *out, int cap) {
  out[0] = 0;
  while (*rel == ' ' || *rel == '\t' || *rel == '\n' || *rel == '\r') rel++;
  if (!*rel) return;
  char pre[12], host[140];
  sh_url_base(base, pre, sizeof(pre), host, sizeof(host));
  if (sh_has_prefix_ci(rel, "http://") || sh_has_prefix_ci(rel, "https://")) { sh_copy(out, rel, cap); return; }
  if (sh_has_prefix_ci(rel, "javascript:") || sh_has_prefix_ci(rel, "mailto:") || rel[0] == '#' || sh_has_prefix_ci(rel, "tel:")) return;
  int n = 0;
  if (rel[0] == '/' && rel[1] == '/') {
    const char *pp = pre;
    while (*pp && n < cap - 1) out[n++] = *pp++;
    while (*rel && n < cap - 1) out[n++] = *rel++;
    out[n] = 0;
    return;
  }
  if (sh_has_prefix_ci(rel, "//")) {
    const char *sc = pre;
    while (*sc && *sc != ':' && n < cap - 1) out[n++] = *sc++;
    out[n++] = ':';
    while (*rel && n < cap - 1) out[n++] = *rel++;
    out[n] = 0;
    return;
  }
  {
    const char *pp = pre;
    const char *hp = host;
    while (*pp && n < cap - 1) out[n++] = *pp++;
    while (*hp && n < cap - 1) out[n++] = *hp++;
  }
  if (rel[0] == '/') {
    while (*rel && n < cap - 1) out[n++] = *rel++;
    out[n] = 0;
    return;
  }
  /* 相对当前目录 */
  char dir[360];
  int dn = 0, last = 0;
  const char *bp = base;
  if (sh_has_prefix_ci(bp, "https://")) bp += 8;
  else if (sh_has_prefix_ci(bp, "http://")) bp += 7;
  while (*bp && *bp != '?' && *bp != '#' && dn < (int)sizeof(dir) - 1) {
    dir[dn] = *bp;
    if (*bp == '/') last = dn;
    dn++; bp++;
  }
  for (int i = 0; i <= last && n < cap - 1; i++) out[n++] = dir[i];
  while (*rel && n < cap - 1) out[n++] = *rel++;
  out[n] = 0;
}
static void html_extract(const u8 *h, u32 n, const char *base_url) {
  g_web_text[0] = 0; g_web_title[0] = 0; g_web_nlinks = 0; g_web_trunc = 0;
  hw_Out o, to;
  hw_out_reset(&o, g_web_text, WEB_TEXT_CAP);
  char tb[160];
  hw_out_reset(&to, tb, 150);
  int in_title = 0, title_done = 0, cur_link = -1, skip = 0;
  char skip_name[12];
  skip_name[0] = 0;
  u32 i = 0;
  while (i < n) {
    u8 c = h[i];
    if (skip) {
      if (c == '<' && i + 1 < n && h[i + 1] == '/') {
        u32 j = i + 2, ns = j;
        while (j < n && ((h[j] >= 'a' && h[j] <= 'z') || (h[j] >= 'A' && h[j] <= 'Z') || (h[j] >= '0' && h[j] <= '9'))) j++;
        if (sh_tag_eq((const char *)h + ns, (int)(j - ns), skip_name)) {
          while (j < n && h[j] != '>') j++;
          i = j + 1;
          skip = 0;
          continue;
        }
      }
      i++;
      continue;
    }
    if (c != '<') {
      hw_Out *cur = in_title ? &to : &o;
      if (c == '&') {
        char tmp[8];
        int used = html_entity((const char *)h + i + 1, (int)(n - i - 1), tmp);
        if (used > 0) {
          hw_put(cur, tmp, sh_len(tmp));
          i += 1 + (u32)used;
          continue;
        }
      }
      if (c == '\r' || c == '\n' || c == '\t' || c == '\f' || c == ' ') {
        hw_space(cur);
        i++;
        continue;
      }
      if (c < 32) { i++; continue; }
      if (c < 0x80) {
        char ch = (char)c;
        hw_put(cur, &ch, 1);
        if (cur_link >= 0 && ch != ' ') {
          int tl = sh_len(g_web_links[cur_link].text);
          if (tl < 88) { g_web_links[cur_link].text[tl] = ch; g_web_links[cur_link].text[tl + 1] = 0; }
        }
        i++;
      } else {
        /* UTF-8 多字节：原样拷贝连续字节 */
        u32 st = i;
        u8 c0 = c;
        int nb = 1;
        if ((c0 & 0xE0) == 0xC0) nb = 2;
        else if ((c0 & 0xF0) == 0xE0) nb = 3;
        else if ((c0 & 0xF8) == 0xF0) nb = 4;
        if (i + (u32)nb > n) nb = 1;
        hw_put(cur, (const char *)h + st, nb);
        if (cur_link >= 0) {
          int tl = sh_len(g_web_links[cur_link].text);
          if (tl + nb < 92) {
            for (int q = 0; q < nb; q++) g_web_links[cur_link].text[tl + q] = (char)h[st + q];
            g_web_links[cur_link].text[tl + nb] = 0;
          }
        }
        i += (u32)nb;
      }
      continue;
    }
    /* 标签 */
    if (i + 3 < n && h[i + 1] == '!' && h[i + 2] == '-' && h[i + 3] == '-') {
      u32 j = i + 4;
      while (j + 2 < n && !(h[j] == '-' && h[j + 1] == '-' && h[j + 2] == '>')) j++;
      i = (j + 2 < n) ? j + 3 : n;
      continue;
    }
    if (i + 1 < n && (h[i + 1] == '!' || h[i + 1] == '?')) {
      u32 j = i + 2;
      while (j < n && h[j] != '>') j++;
      i = j + 1;
      continue;
    }
    u32 j = i + 1;
    int closing = 0;
    if (j < n && h[j] == '/') { closing = 1; j++; }
    u32 ns = j;
    while (j < n && ((h[j] >= 'a' && h[j] <= 'z') || (h[j] >= 'A' && h[j] <= 'Z') || (h[j] >= '0' && h[j] <= '9'))) j++;
    int nl = (int)(j - ns);
    if (nl <= 0 || nl > 10) { i++; continue; }
    char tag[12];
    for (int q = 0; q < nl; q++) tag[q] = (char)sh_lower(h[ns + q]);
    tag[nl] = 0;
    /* 找标签结束 '>'（跳过引号内） */
    u32 k = j;
    u8 qch = 0;
    while (k < n) {
      u8 ch = h[k];
      if (qch) { if (ch == qch) qch = 0; }
      else if (ch == '"' || ch == '\'') qch = ch;
      else if (ch == '>') break;
      k++;
    }
    if (k >= n) { i = n; break; }
    if (closing) {
      if (sh_tag_eq(tag, nl, "title")) { in_title = 0; title_done = 1; }
      else if (cur_link >= 0 && sh_tag_eq(tag, nl, "a")) cur_link = -1;
      if (sh_tag_eq(tag, nl, "p") || sh_tag_eq(tag, nl, "div") || sh_tag_eq(tag, nl, "h1") || sh_tag_eq(tag, nl, "h2") ||
          sh_tag_eq(tag, nl, "h3") || sh_tag_eq(tag, nl, "h4") || sh_tag_eq(tag, nl, "li") || sh_tag_eq(tag, nl, "tr") ||
          sh_tag_eq(tag, nl, "section") || sh_tag_eq(tag, nl, "article") || sh_tag_eq(tag, nl, "blockquote") ||
          sh_tag_eq(tag, nl, "pre") || sh_tag_eq(tag, nl, "table") || sh_tag_eq(tag, nl, "ul") || sh_tag_eq(tag, nl, "ol") ||
          sh_tag_eq(tag, nl, "header") || sh_tag_eq(tag, nl, "footer") || sh_tag_eq(tag, nl, "dt") || sh_tag_eq(tag, nl, "dd") ||
          sh_tag_eq(tag, nl, "figcaption") || sh_tag_eq(tag, nl, "aside") || sh_tag_eq(tag, nl, "main")) {
        int two = tag[0] == 'p' || tag[0] == 'h' || tag[0] == 'b' && tag[1] == 'l';
        hw_nl(&o, two ? 2 : 1);
      }
      i = k + 1;
      continue;
    }
    /* 开始标签 */
    if (sh_tag_eq(tag, nl, "script") || sh_tag_eq(tag, nl, "style") || sh_tag_eq(tag, nl, "noscript") ||
        sh_tag_eq(tag, nl, "svg") || sh_tag_eq(tag, nl, "template") || sh_tag_eq(tag, nl, "iframe") ||
        sh_tag_eq(tag, nl, "canvas") || sh_tag_eq(tag, nl, "select") || sh_tag_eq(tag, nl, "textarea") ||
        sh_tag_eq(tag, nl, "math") || sh_tag_eq(tag, nl, "object")) {
      skip = 1;
      sh_copy(skip_name, tag, sizeof(skip_name));
      i = k + 1;
      continue;
    }
    if (sh_tag_eq(tag, nl, "title") && !title_done) {
      in_title = 1;
      hw_out_reset(&to, tb, 150);
      tb[0] = 0;
      i = k + 1;
      continue;
    }
    if (sh_tag_eq(tag, nl, "br")) { hw_nl(&o, 1); i = k + 1; continue; }
    if (sh_tag_eq(tag, nl, "hr")) { hw_nl(&o, 2); i = k + 1; continue; }
    if (sh_tag_eq(tag, nl, "img")) { i = k + 1; continue; }
    if (sh_tag_eq(tag, nl, "p") || sh_tag_eq(tag, nl, "div") || sh_tag_eq(tag, nl, "h1") || sh_tag_eq(tag, nl, "h2") ||
        sh_tag_eq(tag, nl, "h3") || sh_tag_eq(tag, nl, "h4") || sh_tag_eq(tag, nl, "h5") || sh_tag_eq(tag, nl, "h6") ||
        sh_tag_eq(tag, nl, "li") || sh_tag_eq(tag, nl, "tr") || sh_tag_eq(tag, nl, "section") || sh_tag_eq(tag, nl, "article") ||
        sh_tag_eq(tag, nl, "blockquote") || sh_tag_eq(tag, nl, "pre") || sh_tag_eq(tag, nl, "table") || sh_tag_eq(tag, nl, "ul") ||
        sh_tag_eq(tag, nl, "ol") || sh_tag_eq(tag, nl, "header") || sh_tag_eq(tag, nl, "footer") || sh_tag_eq(tag, nl, "dt") ||
        sh_tag_eq(tag, nl, "dd") || sh_tag_eq(tag, nl, "figcaption") || sh_tag_eq(tag, nl, "aside") || sh_tag_eq(tag, nl, "main")) {
      int two = tag[0] == 'p';
      hw_nl(&o, two ? 2 : 1);
    }
    if (sh_tag_eq(tag, nl, "a") && g_web_nlinks < WEB_MAX_LINKS) {
      char href[560];
      if (html_attr(h + j, k - j, "href", href, sizeof(href))) {
        char absu[320];
        sh_url_resolve(base_url, href, absu, sizeof(absu));
        if (absu[0]) {
          int idx = g_web_nlinks++;
          g_web_links[idx].text[0] = 0;
          sh_copy(g_web_links[idx].url, absu, sizeof(g_web_links[idx].url));
          cur_link = idx;
        } else cur_link = -1;
      } else cur_link = -1;
    }
    i = k + 1;
  }
  g_web_trunc = o.trunc;
  /* 去掉行尾空格与结尾空行 */
  while (o.len > 0) {
    char t = o.b[o.len - 1];
    if (t == '\n' || t == ' ') o.len--;
    else break;
  }
  o.b[o.len] = 0;
  while (to.len > 0) {
    char t = tb[to.len - 1];
    if (t == '\n' || t == ' ') to.len--;
    else break;
  }
  tb[to.len] = 0;
  sh_copy(g_web_title, tb, sizeof(g_web_title));
  /* 链接空文字 -> 用 URL */
  for (int q = 0; q < g_web_nlinks; q++) {
    int tl = sh_len(g_web_links[q].text);
    while (tl > 0 && g_web_links[q].text[tl - 1] == ' ') g_web_links[q].text[--tl] = 0;
    if (tl == 0) sh_copy(g_web_links[q].text, g_web_links[q].url, sizeof(g_web_links[q].text));
  }
}


static void sh_str_copy_n(char *d, const char *s, int n, int cap) {
  int i = 0;
  if (!d || cap <= 0) return;
  while (i < n && s[i] && i < cap - 1) { d[i] = s[i]; i++; }
  d[i] = 0;
}
/* ------------------------------------------------------------ P3.5 抓取/对时子进程（按需联网）（崩溃隔离）
 * 设备上 DNS/TLS/HTTP/HTML 解析与 NCM/DHCP/NTP 走设备专用路径（无 libc 裸 syscall），
 * 全部放进 fork 出来的短命子进程执行，结果写 /tmp/wem_*.bin（tmp+rename 原子落盘）；
 * PID 1 只读文件、解析并更新界面。子进程即使段错误/被信号杀死，也只显示错误页，
 * 不会让 init 退出（init 死亡 → 内核 panic → 设备莫名重启）。 */
#define SH_WEB_RES_CAP 60000
static char g_web_req_url[700];
static char g_web_res[SH_WEB_RES_CAP];
static int g_web_need_bringup; /* 按需联网——网未就绪时子进程先拉起 USB NCM+DHCP */

typedef struct { char *b; u32 n, cap; int bad; } sh_BinW;
static void sh_bw_u32(sh_BinW *w, u32 v) {
  if (w->bad || w->n + 4 > w->cap) { w->bad = 1; return; }
  w->b[w->n++] = (char)(v & 0xff); w->b[w->n++] = (char)((v >> 8) & 0xff);
  w->b[w->n++] = (char)((v >> 16) & 0xff); w->b[w->n++] = (char)((v >> 24) & 0xff);
}
static void sh_bw_bytes(sh_BinW *w, const char *s, u32 len) {
  if (w->bad || w->n + len > w->cap) { w->bad = 1; return; }
  for (u32 i = 0; i < len; i++) w->b[w->n++] = s[i];
}
static void sh_bw_str(sh_BinW *w, const char *s, u32 len) {
  sh_bw_u32(w, len);
  sh_bw_bytes(w, s, len);
}
typedef struct { const char *b; u32 n, p; int bad; } sh_BinR;
static u32 sh_br_u32(sh_BinR *r) {
  if (r->bad || r->p + 4 > r->n) { r->bad = 1; return 0; }
  const u8 *q = (const u8 *)r->b + r->p;
  r->p += 4;
  return (u32)q[0] | ((u32)q[1] << 8) | ((u32)q[2] << 16) | ((u32)q[3] << 24);
}
static void sh_br_str(sh_BinR *r, char *out, u32 cap) {
  out[0] = 0;
  u32 len = sh_br_u32(r);
  if (r->bad || len >= cap || r->p + len > r->n) { r->bad = 1; return; }
  for (u32 i = 0; i < len; i++) out[i] = r->b[r->p + i];
  out[len] = 0;
  r->p += len;
}
/* wait4 原始状态 → 终止信号（0 表示正常退出） */
static u8 sh_result_sig(int st) { int s = st & 0x7f; return (s && s != 0x7f) ? (u8)s : 0; }
static void sh_worker_fail_msg(char *out, int cap, const char *what, int st) {
  int n = 0;
  const char *a = what;
  if (cap <= 0) return;
  while (*a && n < cap - 1) out[n++] = *a++;
  const char *b = "进程异常退出（";
  while (*b && n < cap - 1) out[n++] = *b++;
  u8 sg = sh_result_sig(st);
  if (sg) {
    const char *c = "信号 ";
    while (*c && n < cap - 1) out[n++] = *c++;
    char tb[8]; int tn = 0; int v = (int)sg;
    while (v > 0 && tn < 7) { tb[tn++] = (char)('0' + v % 10); v /= 10; }
    while (tn > 0 && n < cap - 1) out[n++] = tb[--tn];
  } else {
    const char *c = "退出状态异常";
    while (*c && n < cap - 1) out[n++] = *c++;
  }
  const char *d = "，已隔离）";
  while (*d && n < cap - 1) out[n++] = *d++;
  out[n] = 0;
}

/* 子进程入口：真实 HTTP(S) 抓取 + HTML 取文，结果序列化到 /tmp/wem_fetch.bin */
static void web_fetch_worker(void) {
  sh_sim_worker_crash("web");
  char url[700];
  int un = 0;
  while (un < 699 && g_web_req_url[un]) { url[un] = g_web_req_url[un]; un++; }
  url[un] = 0;
  u32 bl = 0; int st = 0; char err[180]; err[0] = 0; char fin[700]; fin[0] = 0;
  int r = -1;
  int skip_http = 0;
  if (g_web_need_bringup) {
    /* P3.5 按需联网：先在子进程里拉起 USB NCM+DHCP（顺带 NTP 校时写状态），失败给明确原因 */
    int rr = hw_net_retry();
    if (rr != 0) {
      int n = 0;
      const char *a = "无法连接";
      while (*a && n < (int)sizeof(err) - 1) err[n++] = *a++;
      if (g_net_err[0]) {
        const char *b = "：";
        while (*b && n < (int)sizeof(err) - 1) err[n++] = *b++;
        for (int i = 0; g_net_err[i] && n < (int)sizeof(err) - 1; i++) err[n++] = g_net_err[i];
      }
      err[n] = 0;
      skip_http = 1;
    }
  }
  if (!skip_http) {
    r = net_http_get_t(url, g_web_body, sizeof(g_web_body), &bl, &st, fin, sizeof(fin), err, sizeof(err), 7000);
  }
  int ok = 0;
  if (r == 0 && st > 0) {
    html_extract(g_web_body, bl, fin[0] ? fin : url);
    ok = 1;
  } else if (!err[0]) {
    sh_copy(err, "无法连接", sizeof(err));
  }
  u32 title_len = ok ? (u32)sh_len(g_web_title) : 0u;
  u32 text_len = ok ? (u32)sh_len(g_web_text) : 0u;
  u32 err_len = (u32)sh_len(err), fin_len = (u32)sh_len(fin);
  u32 nlinks = ok ? (u32)g_web_nlinks : 0u;
  sh_BinW w; w.b = g_web_res; w.n = 0; w.cap = sizeof(g_web_res) - 1; w.bad = 0;
  sh_bw_bytes(&w, "WF4\0", 4);
  sh_bw_u32(&w, (u32)st);
  sh_bw_u32(&w, (u32)ok);
  sh_bw_u32(&w, bl);
  sh_bw_u32(&w, ok ? (u32)(g_web_trunc ? 1 : 0) : 0u);
  sh_bw_u32(&w, nlinks);
  sh_bw_str(&w, err, err_len);
  sh_bw_str(&w, fin, fin_len);
  if (ok) {
    sh_bw_str(&w, g_web_title, title_len);
    sh_bw_str(&w, g_web_text, text_len);
    for (u32 i = 0; i < nlinks && !w.bad; i++) {
      u32 tl = (u32)sh_len(g_web_links[i].text), ul = (u32)sh_len(g_web_links[i].url);
      sh_bw_str(&w, g_web_links[i].text, tl);
      sh_bw_str(&w, g_web_links[i].url, ul);
    }
  }
  if (!w.bad) hw_tmp_write_atomic("wem_fetch.bin", g_web_res, (int)w.n);
}

static int sys_b_web_get(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *url; u32 ul;
  if (!sh_arg_str(vm, argc, args, 0, &url, &ul)) return 0;
  static char u[700];
  while (ul > 0 && (url[0] == ' ' || url[0] == '\n')) { url++; ul--; }
  while (ul > 0 && (url[ul - 1] == ' ' || url[ul - 1] == '\n')) ul--;
  if (ul == 0 || ul >= sizeof(u)) { ul = ul >= sizeof(u) ? sizeof(u) - 1 : ul; }
  sh_str_copy_n(u, url, (int)ul, sizeof(u));
  if (!sh_has_prefix_ci(u, "http://") && !sh_has_prefix_ci(u, "https://")) {
    /* 没写协议：按 https 尝试 */
    char tmp[700];
    int n = 0;
    const char *p = "https://";
    while (*p && n < 690) tmp[n++] = *p++;
    for (int i = 0; u[i] && n < 699; i++) tmp[n++] = u[i];
    tmp[n] = 0;
    sh_copy(u, tmp, sizeof(u));
  }
  u32 bl = 0; int st = 0; char err[180]; err[0] = 0; char fin[700]; fin[0] = 0;
  int r = -1;
  sh_copy(g_web_req_url, u, sizeof(g_web_req_url));
  g_web_need_bringup = g_net_ok ? 0 : 1;
  hw_tmp_remove("wem_fetch.bin");
  long pid = proc_spawn(web_fetch_worker);
  int got = 0, wst = 0, exited = 0;
  if (pid < 0) {
    sh_copy(err, "无法启动抓取进程", sizeof(err));
    dstr("web_worker spawn failed\n");
  } else {
    u64 t0 = hw_mono_ms();
    for (;;) {
      int rn = hw_tmp_read("wem_fetch.bin", g_web_res, (int)sizeof(g_web_res) - 1);
      if (rn >= 44 && g_web_res[0] == 'W' && g_web_res[1] == 'F' && g_web_res[2] == '4') {
        g_web_res[rn] = 0;
        sh_BinR rd; rd.b = g_web_res; rd.n = (u32)rn; rd.p = 4; rd.bad = 0;
        st = (int)sh_br_u32(&rd);
        int ok = (int)sh_br_u32(&rd);
        bl = sh_br_u32(&rd);
        u32 tr = sh_br_u32(&rd), nl = sh_br_u32(&rd);
        char etmp[180], ftmp[700];
        etmp[0] = 0; ftmp[0] = 0;
        sh_br_str(&rd, etmp, sizeof(etmp));
        sh_br_str(&rd, ftmp, sizeof(ftmp));
        if (!ok) {
          if (!rd.bad) {
            sh_copy(err, etmp, sizeof(err));
            sh_copy(fin, ftmp, sizeof(fin));
            r = -1;
            got = 1;
          }
        } else {
          sh_br_str(&rd, g_web_title, sizeof(g_web_title));
          sh_br_str(&rd, g_web_text, (u32)sizeof(g_web_text));
          if (nl > WEB_MAX_LINKS) rd.bad = 1;
          g_web_nlinks = 0;
          for (u32 i = 0; i < nl && !rd.bad; i++) {
            sh_br_str(&rd, g_web_links[i].text, sizeof(g_web_links[i].text));
            sh_br_str(&rd, g_web_links[i].url, sizeof(g_web_links[i].url));
            if (rd.bad) break;
            g_web_nlinks = (int)i + 1;
          }
          if (!rd.bad) {
            g_web_trunc = tr ? 1 : 0;
            sh_copy(fin, ftmp, sizeof(fin));
            r = 0;
            got = 1;
          }
        }
        if (got) break;
      }
      if (!exited) {
        if (proc_reap(pid, &wst)) { exited = 1; continue; } /* 退出前最后一刻可能刚写好：下一轮再读一次 */
        if (hw_mono_ms() - t0 > 9500) break;
        hw_sleep_ms(10);
      } else break;
    }
    if (!got) {
      if (!exited) {
        proc_kill(pid);
        for (int k = 0; k < 40; k++) { if (proc_reap(pid, &wst)) break; hw_sleep_ms(5); }
        sh_copy(err, "抓取超时（已中止）", sizeof(err));
        dstr("web_worker timeout killed\n");
      } else {
        sh_worker_fail_msg(err, (int)sizeof(err), "抓取", wst);
        dstr("web_worker exited status="); dnum(wst); dstr("\n");
      }
      r = -1;
    }
  }
  /* 子进程抓取为阻塞等待：返回后刷新脚本执行预算，避免把网络耗时算作脚本死循环 */
  if (vm->has_deadline && vm->now_ms) vm->deadline_ms = vm->now_ms() + 1200;
  wm_Value dv;
  wm_Dict *d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  if (r == 0 && st > 0) {
    sh_dict_put_int(vm, d, "ok", 1);
    sh_dict_put_int(vm, d, "status", (i64)st);
    sh_dict_put_str(vm, d, "url", fin[0] ? fin : u, (u32)sh_len(fin[0] ? fin : u));
    sh_dict_put_str(vm, d, "title", g_web_title, (u32)sh_len(g_web_title));
    sh_dict_put_str(vm, d, "text", g_web_text, (u32)sh_len(g_web_text));
    sh_dict_put_int(vm, d, "trunc", g_web_trunc ? 1 : 0);
    sh_dict_put_int(vm, d, "bytes", (i64)bl);
    wm_Value lv;
    wm_List *ll = sh_list_new(vm, &lv);
    if (!ll) { vm->nroots--; return 0; }
    for (int i = 0; i < g_web_nlinks; i++) {
      wm_Value ldv;
      wm_Dict *ld = sh_dict_new(vm, &ldv);
      if (!ld) break;
      sh_dict_put_str(vm, ld, "t", g_web_links[i].text, (u32)sh_len(g_web_links[i].text));
      sh_dict_put_str(vm, ld, "u", g_web_links[i].url, (u32)sh_len(g_web_links[i].url));
      wm_list_append(vm, ll, ldv);
      vm->nroots--;
    }
    sh_dict_put_val(vm, d, "links", lv);
    vm->nroots--;
  } else {
    if (!err[0]) sh_copy(err, "无法连接", sizeof(err));
    sh_dict_put_int(vm, d, "ok", 0);
    sh_dict_put_int(vm, d, "status", (i64)st);
    sh_dict_put_str(vm, d, "url", u, (u32)sh_len(u));
    sh_dict_put_str(vm, d, "title", "", 0);
    sh_dict_put_str(vm, d, "text", "", 0);
    sh_dict_put_int(vm, d, "trunc", 0);
    sh_dict_put_int(vm, d, "bytes", 0);
    sh_dict_put_str(vm, d, "err", err, (u32)sh_len(err));
    wm_Value lv;
    wm_List *ll = sh_list_new(vm, &lv);
    if (!ll) { vm->nroots--; return 0; }
    sh_dict_put_val(vm, d, "links", lv);
    vm->nroots--;
  }
  vm->nroots--;
  *ret = dv;
  return 1;
}
static int sys_b_net_status(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  net_state_poll(1);
  wm_Value dv;
  wm_Dict *d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  char ip1[24] = "", ip2[24] = "";
  if (g_net_dns1) n_ip_str(g_net_dns1, ip1);
  if (g_net_dns2) n_ip_str(g_net_dns2, ip2);
  sh_dict_put_int(vm, d, "net_ok", g_net_ok ? 1 : 0);
  sh_dict_put_int(vm, d, "stage", g_net_stage);
  sh_dict_put_str(vm, d, "iface", g_net_iface, (u32)sh_len(g_net_iface));
  sh_dict_put_str(vm, d, "ip", g_net_ip, (u32)sh_len(g_net_ip));
  sh_dict_put_str(vm, d, "dns", ip1, (u32)sh_len(ip1));
  sh_dict_put_str(vm, d, "dns2", ip2, (u32)sh_len(ip2));
  sh_dict_put_str(vm, d, "err", g_net_err, (u32)sh_len(g_net_err));
  sh_dict_put_int(vm, d, "ntp_ok", g_time_synced > 0 ? 1 : 0);
  sh_dict_put_int(vm, d, "epoch", (i64)g_time_synced);
  sh_dict_put_int(vm, d, "src", g_time_src);
  sh_dict_put_str(vm, d, "server", g_time_server, (u32)sh_len(g_time_server));
  /* 能力标记：镜像支持 sys.log_tail（实时诊断）。应用用它判断能否读实时 dbg，
   * 旧镜像没有这个键（dget 取不到）就走 wem.log 快照老路，不会因调用未知内建而崩。 */
  sh_dict_put_int(vm, d, "log_tail", 1);
  sh_dict_put_int(vm, d, "wsc", 1);
  sh_dict_put_int(vm, d, "net_down", 1);
  vm->nroots--;
  *ret = dv;
  return 1;
}
static char g_ntp_res[320];
static int g_ntp_need_bringup;
/* 子进程入口：必要时重新拉起 USB NCM + DHCP，再做一次 NTP；结果写 /tmp/wem_ntp.bin */
static void ntp_sync_worker(void) {
  sh_sim_worker_crash("ntp");
  if (g_ntp_need_bringup) {
    int rr = hw_net_retry();
    if (rr == 0) { g_net_ok = 1; g_net_err[0] = 0; }
  }
  char srv[96]; srv[0] = 0;
  i64 ep = hw_ntp_now(srv, sizeof(srv));
  if (ep < 0) ep = 0;
  char em[160]; em[0] = 0;
  if (ep <= 0) {
    if (g_net_err[0]) sh_copy(em, g_net_err, sizeof(em));
    else sh_copy(em, "NTP 服务器无响应（请检查网络连接）", sizeof(em));
  }
  sh_BinW w; w.b = g_ntp_res; w.n = 0; w.cap = sizeof(g_ntp_res) - 1; w.bad = 0;
  sh_bw_bytes(&w, "WN4\0", 4);
  sh_bw_u32(&w, (u32)((u64)ep & 0xffffffffULL));
  sh_bw_u32(&w, (u32)(((u64)ep >> 32) & 0xffffffffULL));
  sh_bw_str(&w, srv, (u32)sh_len(srv));
  sh_bw_str(&w, em, (u32)sh_len(em));
  if (!w.bad) hw_tmp_write_atomic("wem_ntp.bin", g_ntp_res, (int)w.n);
}
static int sys_b_ntp_sync(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  i64 ep = 0; char srv[96]; srv[0] = 0; char em[160]; em[0] = 0;
  g_ntp_need_bringup = g_net_ok ? 0 : 1;
  hw_tmp_remove("wem_ntp.bin");
  long pid = proc_spawn(ntp_sync_worker);
  int got = 0, wst = 0, exited = 0;
  if (pid < 0) {
    sh_copy(em, "无法启动对时进程", sizeof(em));
    dstr("ntp_worker spawn failed\n");
  } else {
    u64 t0 = hw_mono_ms();
    for (;;) {
      int rn = hw_tmp_read("wem_ntp.bin", g_ntp_res, (int)sizeof(g_ntp_res) - 1);
      if (rn >= 20 && g_ntp_res[0] == 'W' && g_ntp_res[1] == 'N' && g_ntp_res[2] == '4') {
        g_ntp_res[rn] = 0;
        sh_BinR rd; rd.b = g_ntp_res; rd.n = (u32)rn; rd.p = 4; rd.bad = 0;
        u32 lo = sh_br_u32(&rd), hi = sh_br_u32(&rd);
        sh_br_str(&rd, srv, sizeof(srv));
        sh_br_str(&rd, em, sizeof(em));
        if (!rd.bad) {
          ep = (i64)(((u64)hi << 32) | (u64)lo);
          got = 1;
          break;
        }
      }
      if (!exited) {
        if (proc_reap(pid, &wst)) { exited = 1; continue; } /* 同上：退出后先补读一次结果文件 */
        if (hw_mono_ms() - t0 > 14000) break;
        hw_sleep_ms(10);
      } else break;
    }
    if (!got) {
      if (!exited) {
        proc_kill(pid);
        for (int k = 0; k < 40; k++) { if (proc_reap(pid, &wst)) break; hw_sleep_ms(5); }
        sh_copy(em, "对时超时（已中止）", sizeof(em));
        dstr("ntp_worker timeout killed\n");
      } else {
        sh_worker_fail_msg(em, (int)sizeof(em), "对时", wst);
        dstr("ntp_worker exited status="); dnum(wst); dstr("\n");
      }
      ep = 0;
    }
  }
  /* 子进程可能已更新联网状态文件（/tmp/wem_net_state），刷新父进程视图 */
  net_state_poll(1);
  if (ep > 0) time_apply(ep, srv, 2, 1);
  /* 子进程等待期间界面线程阻塞：返回后刷新脚本执行预算 */
  if (vm->has_deadline && vm->now_ms) vm->deadline_ms = vm->now_ms() + 1200;
  if (ep > 0) em[0] = 0;
  wm_Value dv;
  wm_Dict *d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", ep > 0 ? 1 : 0);
  sh_dict_put_int(vm, d, "epoch", ep);
  sh_dict_put_str(vm, d, "server", srv, (u32)sh_len(srv));
  sh_dict_put_str(vm, d, "err", em, (u32)sh_len(em));
  vm->nroots--;
  *ret = dv;
  return 1;
}

/* ------------------------------------------------------------ P3.6 网络慢任务：子进程 + 结果文件 + 硬超时
 * 真机 Wi-Fi 扫描要数秒、蜂窝拨号要数十秒，open(/dev/at_mdm0) 与 PIL 写 state 都可能长期阻塞，
 * 绝不能在 UI 线程同步执行（P3.6「连接蜂窝卡死」教训）。全部放进短命子进程，
 * 结果原子写 /tmp，父进程轮询收割 + 超时强杀；主机假模式毫秒级完成，brief_wait 内联等完同步返回。 */
#define NJ_SCAN 1
#define NJ_CONN 2
#define NJ_DIAL 3
#define NJ_QUERY 4
#define NJ_NETUP 5
typedef struct {
  int busy;
  int kind;
  int timeout_ms;
  long pid;
  u64 t0;
  u64 last_query_ms;
} NetJob;
static NetJob g_nj;
static char g_req_ssid[64], g_req_pass[64], g_req_apn[64];

static void nj_deadline(wm_VM *vm) {
  if (vm->has_deadline && vm->now_ms) vm->deadline_ms = vm->now_ms() + 900;
}

/* ---- 行协议：\n 分隔 ---- */
static int nj_put_str(char *b, int cap, int n, const char *s) {
  for (int i = 0; s && s[i] && n < cap - 2; i++) {
    char c = s[i];
    if (c == '\n' || c == '\r' || c == '|') c = ' ';
    b[n++] = c;
  }
  b[n++] = '\n';
  return n;
}
static int nj_put_int(char *b, int cap, int n, long v) {
  char t[24], d[24];
  int k = 0, m = 0;
  if (v < 0) { t[k++] = '-'; v = -v; }
  if (v == 0) d[m++] = '0';
  while (v > 0) { d[m++] = (char)('0' + (v % 10)); v /= 10; }
  while (m > 0) t[k++] = d[--m];
  t[k] = 0;
  return nj_put_str(b, cap, n, t);
}
static int nj_get_line(const char *b, int n, int *p, char *out, int cap) {
  int k = 0;
  while (*p < n && b[*p] != '\n') {
    if (k < cap - 1) out[k++] = b[*p];
    (*p)++;
  }
  if (*p < n) (*p)++;
  out[k] = 0;
  return k;
}
static long nj_get_int(const char *b, int n, int *p) {
  char t[24];
  long v = 0, sgn = 1;
  int i = 0;
  nj_get_line(b, n, p, t, (int)sizeof(t));
  if (t[0] == '-') { sgn = -1; i = 1; }
  for (; t[i]; i++) if (t[i] >= '0' && t[i] <= '9') v = v * 10 + (t[i] - '0');
  return v * sgn;
}
static int nj_hex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return 0;
}

static void nj_write_cell(const char *fname) {
  char b[1024];
  int n = 0;
  n = nj_put_str(b, (int)sizeof(b), n, "C1");
  n = nj_put_int(b, (int)sizeof(b), n, g_cl.connected ? 1 : 0);
  n = nj_put_int(b, (int)sizeof(b), n, g_cl.modem_up ? 1 : 0);
  n = nj_put_int(b, (int)sizeof(b), n, g_cl.sim_ready ? 1 : 0);
  n = nj_put_int(b, (int)sizeof(b), n, g_cl.registered ? 1 : 0);
  n = nj_put_int(b, (int)sizeof(b), n, (long)g_cl.signal);
  n = nj_put_str(b, (int)sizeof(b), n, g_cl.carrier);
  n = nj_put_str(b, (int)sizeof(b), n, g_cl.apn);
  n = nj_put_int(b, (int)sizeof(b), n, (long)g_cl.ip);
  n = nj_put_str(b, (int)sizeof(b), n, g_cl.err);
  hw_tmp_write_atomic(fname, b, n);
}
static void nj_wifi_scan_worker(void) {
  sh_sim_worker_crash("wifi");
  wf_scan();
  char b[6144];
  int n = 0;
  n = nj_put_str(b, (int)sizeof(b), n, "W1");
  n = nj_put_int(b, (int)sizeof(b), n, g_wf.naps);
  n = nj_put_str(b, (int)sizeof(b), n, g_wf.err);
  n = nj_put_int(b, (int)sizeof(b), n, g_wf.connected ? 1 : 0);
  n = nj_put_str(b, (int)sizeof(b), n, g_wf.ssid);
  for (int i = 0; i < g_wf.naps && i < 24; i++) {
    n = nj_put_str(b, (int)sizeof(b), n, g_wf.aps[i].ssid);
    n = nj_put_int(b, (int)sizeof(b), n, g_wf.aps[i].signal);
    n = nj_put_int(b, (int)sizeof(b), n, g_wf.aps[i].freq);
    n = nj_put_int(b, (int)sizeof(b), n, g_wf.aps[i].privacy ? 1 : 0);
    n = nj_put_int(b, (int)sizeof(b), n, g_wf.aps[i].wpa2 ? 1 : 0);
    {
      char mac[16];
      const char *hx = "0123456789abcdef";
      for (int j = 0; j < 6; j++) {
        mac[j * 2] = hx[g_wf.aps[i].bssid[j] >> 4];
        mac[j * 2 + 1] = hx[g_wf.aps[i].bssid[j] & 15];
      }
      mac[12] = 0;
      n = nj_put_str(b, (int)sizeof(b), n, mac);
    }
  }
  hw_tmp_write_atomic("wem_wfscan.bin", b, n);
}
static void nj_wifi_conn_worker(void) {
  sh_sim_worker_crash("wifi");
  wf_connect(g_req_ssid, g_req_pass);
  char b[512];
  int n = 0;
  n = nj_put_str(b, (int)sizeof(b), n, "W2");
  n = nj_put_int(b, (int)sizeof(b), n, g_wf.connected ? 1 : 0);
  n = nj_put_str(b, (int)sizeof(b), n, g_wf.err);
  n = nj_put_str(b, (int)sizeof(b), n, g_wf.ssid);
  hw_tmp_write_atomic("wem_wfconn.bin", b, n);
}
static void nj_cell_dial_worker(void) {
  sh_sim_worker_crash("cell");
  if (g_req_apn[0]) cl_set_apn(g_req_apn);
  cl_dial();
  nj_write_cell("wem_cldial.bin");
}
static void nj_netup_worker(void) {
  sh_sim_worker_crash("net");
  int rr = hw_net_retry();
  /* 结果文件：N1 + ok + iface + ip + err（父进程靠 net_state 文件也能读到，这里冗余保险） */
  char b[512];
  int n = 0;
  n = nj_put_str(b, (int)sizeof(b), n, "N1");
  n = nj_put_int(b, (int)sizeof(b), n, rr == 0 ? 1 : 0);
  n = nj_put_str(b, (int)sizeof(b), n, g_net_iface);
  n = nj_put_str(b, (int)sizeof(b), n, g_net_ip);
  n = nj_put_str(b, (int)sizeof(b), n, g_net_err);
  hw_tmp_write_atomic("wem_netup.bin", b, n);
}
static void nj_cell_query_worker(void) {
  sh_sim_worker_crash("cell");
  cl_query();
  nj_write_cell("wem_clq.bin");
}

static void nj_parse_wf_scan(const char *b, int n) {
  int p = 0;
  char line[80];
  long cnt;
  nj_get_line(b, n, &p, line, (int)sizeof(line));
  cnt = nj_get_int(b, n, &p);
  nj_get_line(b, n, &p, g_wf.err, (int)sizeof(g_wf.err));
  g_wf.connected = (int)nj_get_int(b, n, &p);
  nj_get_line(b, n, &p, g_wf.ssid, (int)sizeof(g_wf.ssid));
  g_wf.naps = 0;
  if (cnt < 0) cnt = 0;
  if (cnt > 24) cnt = 24;
  for (long i = 0; i < cnt; i++) {
    wf_Ap *ap = &g_wf.aps[g_wf.naps];
    for (int j = 0; j < (int)sizeof(*ap); j++) ((u8 *)ap)[j] = 0;
    nj_get_line(b, n, &p, ap->ssid, (int)sizeof(ap->ssid));
    ap->signal = (int)nj_get_int(b, n, &p);
    ap->freq = (int)nj_get_int(b, n, &p);
    ap->privacy = (int)nj_get_int(b, n, &p);
    ap->wpa2 = (int)nj_get_int(b, n, &p);
    {
      char mac[16];
      nj_get_line(b, n, &p, mac, (int)sizeof(mac));
      for (int j = 0; j < 6; j++) ap->bssid[j] = (u8)(nj_hex(mac[j * 2]) * 16 + nj_hex(mac[j * 2 + 1]));
    }
    g_wf.naps++;
  }
}
static void nj_parse_cell(const char *b, int n) {
  int p = 0;
  char line[24];
  nj_get_line(b, n, &p, line, (int)sizeof(line));
  g_cl.connected = (int)nj_get_int(b, n, &p);
  g_cl.modem_up = (int)nj_get_int(b, n, &p);
  g_cl.sim_ready = (int)nj_get_int(b, n, &p);
  g_cl.registered = (int)nj_get_int(b, n, &p);
  g_cl.signal = (int)nj_get_int(b, n, &p);
  nj_get_line(b, n, &p, g_cl.carrier, (int)sizeof(g_cl.carrier));
  nj_get_line(b, n, &p, g_cl.apn, (int)sizeof(g_cl.apn));
  g_cl.ip = (u32)nj_get_int(b, n, &p);
  nj_get_line(b, n, &p, g_cl.err, (int)sizeof(g_cl.err));
}
static const char *nj_fname(int kind) {
  if (kind == NJ_NETUP) return "wem_netup.bin";
  if (kind == NJ_SCAN) return "wem_wfscan.bin";
  if (kind == NJ_CONN) return "wem_wfconn.bin";
  if (kind == NJ_DIAL) return "wem_cldial.bin";
  return "wem_clq.bin";
}
static const char *nj_kind_str(int k) {
  if (k == NJ_SCAN) return "scan";
  if (k == NJ_CONN) return "conn";
  if (k == NJ_DIAL) return "dial";
  if (k == NJ_QUERY) return "query";
  if (k == NJ_NETUP) return "netup";
  return "";
}
static void nj_reap_wait(long pid) {
  int st = 0;
  for (int k = 0; k < 10; k++) {
    if (proc_reap(pid, &st)) return;
    hw_sleep_ms(5);
  }
}
/* 轮询：结果落盘→解析；进程异常退出→报错；超时→强杀。返回 1=任务结束 */
static int nj_poll(void) {
  static char b[6144];
  const char *fname;
  int n;
  if (!g_nj.busy) return 0;
  fname = nj_fname(g_nj.kind);
  n = hw_tmp_read(fname, b, (int)sizeof(b) - 1);
  if (n <= 0) {
    int wst = 0;
    if (!proc_reap(g_nj.pid, &wst)) {
      if (hw_mono_ms() - g_nj.t0 <= (u64)g_nj.timeout_ms) return 0;
      proc_kill(g_nj.pid);
      nj_reap_wait(g_nj.pid);
      if (g_nj.kind == NJ_SCAN || g_nj.kind == NJ_CONN)
        wf_scpy(g_wf.err, "超时（已中止）", (int)sizeof(g_wf.err));
      else if (g_nj.kind == NJ_NETUP)
        sh_copy(g_net_err, "超时（已中止）", sizeof(g_net_err));
      else
        cl_scpy(g_cl.err, "超时（已中止）", (int)sizeof(g_cl.err));
      g_nj.busy = 0;
      g_nj.pid = 0;
      return 1;
    }
    n = hw_tmp_read(fname, b, (int)sizeof(b) - 1); /* 刚退出可能刚 rename */
    if (n <= 0) {
      if (g_nj.kind == NJ_SCAN || g_nj.kind == NJ_CONN)
        wf_scpy(g_wf.err, "网络任务进程异常退出", (int)sizeof(g_wf.err));
      else if (g_nj.kind == NJ_NETUP)
        sh_copy(g_net_err, "网络任务进程异常退出", sizeof(g_net_err));
      else
        cl_scpy(g_cl.err, "网络任务进程异常退出", (int)sizeof(g_cl.err));
      g_nj.busy = 0;
      g_nj.pid = 0;
      return 1;
    }
  }
  hw_tmp_remove(fname);
  nj_reap_wait(g_nj.pid);
  if (g_nj.kind == NJ_SCAN) {
    nj_parse_wf_scan(b, n);
  } else if (g_nj.kind == NJ_CONN) {
    int p = 0;
    char line[24];
    nj_get_line(b, n, &p, line, (int)sizeof(line));
    g_wf.connected = (int)nj_get_int(b, n, &p);
    nj_get_line(b, n, &p, g_wf.err, (int)sizeof(g_wf.err));
    nj_get_line(b, n, &p, g_wf.ssid, (int)sizeof(g_wf.ssid));
  } else if (g_nj.kind == NJ_NETUP) {
    /* N1 + ok + iface + ip + err，与 nj_netup_worker 的写入格式对应 */
    int p = 0;
    char line[24];
    int ok;
    nj_get_line(b, n, &p, line, (int)sizeof(line));
    ok = (int)nj_get_int(b, n, &p);
    nj_get_line(b, n, &p, g_net_iface, (int)sizeof(g_net_iface));
    nj_get_line(b, n, &p, g_net_ip, (int)sizeof(g_net_ip));
    nj_get_line(b, n, &p, g_net_err, (int)sizeof(g_net_err));
    g_net_ok = ok ? 1 : 0;
  } else {
    nj_parse_cell(b, n);
    g_nj.last_query_ms = hw_mono_ms();
  }
  g_nj.busy = 0;
  g_nj.pid = 0;
  return 1;
}
static int nj_start(int kind, int timeout_ms) {
  void (*fn)(void);
  long pid;
  if (g_nj.busy) return -1;
  if (g_nj.pid > 0) { int st = 0; proc_reap(g_nj.pid, &st); g_nj.pid = 0; }
  fn = nj_cell_query_worker;
  if (kind == NJ_SCAN) { hw_tmp_remove("wem_wfscan.bin"); fn = nj_wifi_scan_worker; }
  else if (kind == NJ_CONN) { hw_tmp_remove("wem_wfconn.bin"); fn = nj_wifi_conn_worker; }
  else if (kind == NJ_DIAL) { hw_tmp_remove("wem_cldial.bin"); fn = nj_cell_dial_worker; }
  else if (kind == NJ_NETUP) { hw_tmp_remove("wem_netup.bin"); fn = nj_netup_worker; }
  else hw_tmp_remove("wem_clq.bin");
  pid = proc_spawn(fn);
  if (pid < 0) return -1;
  g_nj.busy = 1;
  g_nj.kind = kind;
  g_nj.pid = pid;
  g_nj.t0 = hw_mono_ms();
  g_nj.timeout_ms = timeout_ms;
  return 0;
}
/* 内联短等：假模式毫秒级完成→同步返回；真机慢任务超窗后交给 UI 轮询 */
static void nj_brief_wait(int ms) {
  u64 t0 = hw_mono_ms();
  while (hw_mono_ms() - t0 < (u64)ms) {
    if (nj_poll()) return;
    hw_sleep_ms(10);
  }
}
static void nj_cancel(void) {
  if (g_nj.busy && g_nj.pid > 0) {
    proc_kill(g_nj.pid);
    nj_reap_wait(g_nj.pid);
  }
  g_nj.busy = 0;
  g_nj.pid = 0;
}

/* ------------------------------------------------------------ P3.6 Wi-Fi / SIM */
/* wifi_scan(mode)：mode=="new" 开新扫描；否则只轮询/取上次结果 */
static int sys_b_wifi_scan(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *mode = 0;
  u32 ml = 0;
  int want_new, busy, n, i;
  wm_Value dv, lv;
  wm_Dict *d;
  wm_List *lst;
  sh_arg_str(vm, argc, args, 0, &mode, &ml);
  want_new = (mode && mode[0] == 'n') ? 1 : 0;
  nj_deadline(vm);
  nj_poll();
  if (want_new && !g_nj.busy) {
    if (nj_start(NJ_SCAN, 12000) == 0) nj_brief_wait(600);
  }
  busy = g_nj.busy ? 1 : 0;
  n = busy ? 0 : g_wf.naps;
  d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", (!busy && n > 0) ? 1 : 0);
  sh_dict_put_int(vm, d, "busy", busy);
  sh_dict_put_str(vm, d, "job", nj_kind_str(g_nj.kind), (u32)sh_len(nj_kind_str(g_nj.kind)));
  sh_dict_put_int(vm, d, "count", n);
  sh_dict_put_str(vm, d, "err", busy ? "" : g_wf.err, (u32)sh_len(busy ? "" : g_wf.err));
  sh_dict_put_int(vm, d, "connected", g_wf.connected ? 1 : 0);
  sh_dict_put_str(vm, d, "ssid", g_wf.ssid, (u32)sh_len(g_wf.ssid));
  /* aps: list of dicts */
  lv = wm_none();
  lst = sh_list_new(vm, &lv);
  if (lst) {
    for (i = 0; i < n && i < 24; i++) {
      wm_Value av;
      wm_Dict *ad = sh_dict_new(vm, &av);
      if (!ad) break;
      sh_dict_put_str(vm, ad, "ssid", g_wf.aps[i].ssid, (u32)sh_len(g_wf.aps[i].ssid));
      sh_dict_put_int(vm, ad, "signal", g_wf.aps[i].signal);
      sh_dict_put_int(vm, ad, "freq", g_wf.aps[i].freq);
      sh_dict_put_int(vm, ad, "privacy", g_wf.aps[i].privacy ? 1 : 0);
      sh_dict_put_int(vm, ad, "wpa2", g_wf.aps[i].wpa2 ? 1 : 0);
      {
        char bssid[24];
        int bn = 0;
        int j;
        for (j = 0; j < 6; j++) {
          u8 x = g_wf.aps[i].bssid[j];
          const char *hx = "0123456789ABCDEF";
          if (j) bssid[bn++] = ':';
          bssid[bn++] = hx[x >> 4];
          bssid[bn++] = hx[x & 15];
        }
        bssid[bn] = 0;
        sh_dict_put_str(vm, ad, "bssid", bssid, (u32)bn);
      }
      /* av 仍在 roots 中（sh_dict_new 压栈），append 后弹出 */
      wm_list_append(vm, lst, av);
      vm->nroots--;
    }
  }
  sh_dict_put_val(vm, d, "aps", lv);
  if (lst) vm->nroots--; /* 列表根：只有 sh_list_new 成功时才压过栈 */
  vm->nroots--;          /* 字典根 */
  *ret = dv;
  return 1;
}

static int sys_b_wifi_connect(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *ssid = 0; u32 sl = 0;
  const char *pass = 0; u32 pl = 0;
  int busy;
  wm_Value dv;
  wm_Dict *d;
  sh_arg_str(vm, argc, args, 0, &ssid, &sl);
  sh_arg_str(vm, argc, args, 1, &pass, &pl);
  if (!ssid) ssid = "";
  if (!pass) pass = "";
  nj_deadline(vm);
  if (!ssid[0] || (pass[0] && sh_len(pass) < 8) || g_nj.busy) {
    const char *em = "缺少 SSID";
    if (ssid[0]) {
      em = (pass[0] && sh_len(pass) < 8) ? "密码至少 8 位" : "有其他网络任务进行中";
    }
    d = sh_dict_new(vm, &dv);
    if (!d) return 0;
    sh_dict_put_int(vm, d, "ok", 0);
    sh_dict_put_int(vm, d, "busy", 0);
    sh_dict_put_str(vm, d, "err", em, (u32)sh_len(em));
    sh_dict_put_str(vm, d, "ssid", ssid, (u32)sh_len(ssid));
    sh_dict_put_int(vm, d, "connected", g_wf.connected ? 1 : 0);
    vm->nroots--; *ret = dv; return 1;
  }
  sh_copy(g_req_ssid, ssid, sizeof(g_req_ssid));
  sh_copy(g_req_pass, pass, sizeof(g_req_pass));
  if (nj_start(NJ_CONN, 20000) != 0) {
    d = sh_dict_new(vm, &dv);
    if (!d) return 0;
    sh_dict_put_int(vm, d, "ok", 0);
    sh_dict_put_int(vm, d, "busy", 0);
    sh_dict_put_str(vm, d, "err", "无法启动连接进程", 18);
    vm->nroots--; *ret = dv; return 1;
  }
  nj_brief_wait(600);
  busy = g_nj.busy ? 1 : 0;
  d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", (!busy && g_wf.connected) ? 1 : 0);
  sh_dict_put_int(vm, d, "busy", busy);
  sh_dict_put_str(vm, d, "job", "conn", 4);
  sh_dict_put_str(vm, d, "ssid", g_wf.ssid, (u32)sh_len(g_wf.ssid));
  sh_dict_put_str(vm, d, "err", busy ? "" : g_wf.err, (u32)sh_len(busy ? "" : g_wf.err));
  sh_dict_put_int(vm, d, "connected", g_wf.connected ? 1 : 0);
  vm->nroots--; *ret = dv;
  return 1;
}

static int sys_b_wifi_disconnect(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  nj_deadline(vm);
  nj_cancel();
  wf_disconnect();
  wm_Value dv;
  wm_Dict *d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", 1);
  vm->nroots--; *ret = dv;
  return 1;
}

/* wifi_status()：收割 Wi-Fi 任务进度（连接中 busy=1） */
static int sys_b_wifi_status(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  int busy;
  wm_Value dv;
  wm_Dict *d;
  nj_deadline(vm);
  nj_poll();
  busy = (g_nj.busy && (g_nj.kind == NJ_SCAN || g_nj.kind == NJ_CONN)) ? 1 : 0;
  d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", (!busy && g_wf.connected) ? 1 : 0);
  sh_dict_put_int(vm, d, "busy", busy);
  sh_dict_put_str(vm, d, "job", nj_kind_str(g_nj.kind), (u32)sh_len(nj_kind_str(g_nj.kind)));
  sh_dict_put_str(vm, d, "ssid", g_wf.ssid, (u32)sh_len(g_wf.ssid));
  sh_dict_put_str(vm, d, "err", g_wf.err, (u32)sh_len(g_wf.err));
  sh_dict_put_int(vm, d, "iface", g_wf.ifindex);
  vm->nroots--; *ret = dv;
  return 1;
}

/* cell_status()：纯读缓存 + 节流后台刷新（绝不在 UI 线程同步发 AT，P3.6 卡死教训） */
static int sys_b_cell_status(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  int busy;
  wm_Value dv;
  wm_Dict *d;
  nj_deadline(vm);
  nj_poll();
  if (!g_nj.busy && g_cl.modem_up &&
      hw_mono_ms() - g_nj.last_query_ms > 15000) {
    if (nj_start(NJ_QUERY, 12000) == 0) {
      g_nj.last_query_ms = hw_mono_ms();
      nj_brief_wait(400); /* 假模式即时完成；真机超窗后转后台 */
    }
  }
  busy = g_nj.busy ? 1 : 0;
  d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", (g_cl.modem_up && g_cl.sim_ready) ? 1 : 0);
  sh_dict_put_int(vm, d, "busy", busy);
  sh_dict_put_str(vm, d, "job", nj_kind_str(g_nj.kind), (u32)sh_len(nj_kind_str(g_nj.kind)));
  sh_dict_put_int(vm, d, "modem_up", g_cl.modem_up ? 1 : 0);
  sh_dict_put_int(vm, d, "sim_ready", g_cl.sim_ready ? 1 : 0);
  sh_dict_put_int(vm, d, "registered", g_cl.registered ? 1 : 0);
  sh_dict_put_int(vm, d, "signal", g_cl.signal);
  sh_dict_put_str(vm, d, "carrier", g_cl.carrier, (u32)sh_len(g_cl.carrier));
  sh_dict_put_str(vm, d, "apn", g_cl.apn, (u32)sh_len(g_cl.apn));
  sh_dict_put_int(vm, d, "connected", g_cl.connected ? 1 : 0);
  {
    char ips[24];
    ips[0] = 0;
    if (g_cl.ip) {
      /* 主机序 IP 转点分 */
      u32 x = g_cl.ip;
      int n = 0;
      for (int seg = 3; seg >= 0; seg--) {
        u32 v = (x >> (seg * 8)) & 255;
        char t[4]; int tk = 0;
        if (v >= 100) t[tk++] = (char)('0' + v / 100);
        if (v >= 10) t[tk++] = (char)('0' + (v / 10) % 10);
        t[tk++] = (char)('0' + v % 10);
        for (int k = 0; k < tk && n < 20; k++) ips[n++] = t[k];
        if (seg > 0 && n < 20) ips[n++] = '.';
      }
      ips[n] = 0;
    }
    sh_dict_put_str(vm, d, "ip", ips, (u32)sh_len(ips));
  }
  sh_dict_put_str(vm, d, "err", g_cl.err, (u32)sh_len(g_cl.err));
  vm->nroots--; *ret = dv;
  return 1;
}

static int sys_b_cell_connect(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  const char *apn = 0; u32 al = 0;
  int busy;
  wm_Value dv;
  wm_Dict *d;
  sh_arg_str(vm, argc, args, 0, &apn, &al);
  nj_deadline(vm);
  nj_poll();
  if (g_nj.busy) {
    d = sh_dict_new(vm, &dv);
    if (!d) return 0;
    sh_dict_put_int(vm, d, "ok", 0);
    sh_dict_put_int(vm, d, "busy", 0);
    sh_dict_put_str(vm, d, "err", "有其他网络任务进行中", 18);
    vm->nroots--; *ret = dv; return 1;
  }
  g_req_apn[0] = 0;
  if (apn && apn[0]) sh_copy(g_req_apn, apn, sizeof(g_req_apn));
  if (nj_start(NJ_DIAL, 30000) != 0) {
    d = sh_dict_new(vm, &dv);
    if (!d) return 0;
    sh_dict_put_int(vm, d, "ok", 0);
    sh_dict_put_int(vm, d, "busy", 0);
    sh_dict_put_str(vm, d, "err", "无法启动拨号进程", 18);
    vm->nroots--; *ret = dv; return 1;
  }
  nj_brief_wait(600);
  busy = g_nj.busy ? 1 : 0;
  d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", (!busy && g_cl.connected) ? 1 : 0);
  sh_dict_put_int(vm, d, "busy", busy);
  sh_dict_put_str(vm, d, "job", "dial", 4);
  sh_dict_put_int(vm, d, "connected", g_cl.connected ? 1 : 0);
  sh_dict_put_str(vm, d, "apn", g_cl.apn, (u32)sh_len(g_cl.apn));
  sh_dict_put_str(vm, d, "err", busy ? "" : g_cl.err, (u32)sh_len(busy ? "" : g_cl.err));
  vm->nroots--; *ret = dv;
  return 1;
}

static int sys_b_cell_disconnect(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  nj_deadline(vm);
  nj_cancel();
  cl_disconnect();
  wm_Value dv;
  wm_Dict *d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", 1);
  vm->nroots--; *ret = dv;
  return 1;
}

/* net_up()：显式拉起 USB 网络共享（NCM gadget + DHCP）。后台任务，返回 busy。
 * 结果经 net_state 文件回传；net_status() 可读 iface/ip/err。 */
static int sys_b_net_up(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  wm_Value dv;
  wm_Dict *d;
  nj_deadline(vm);
  nj_poll();
  if (g_nj.busy) {
    d = sh_dict_new(vm, &dv);
    if (!d) return 0;
    sh_dict_put_int(vm, d, "ok", 0);
    sh_dict_put_int(vm, d, "busy", 1);
    sh_dict_put_str(vm, d, "err", "有其他网络任务进行中", 18);
    vm->nroots--; *ret = dv; return 1;
  }
  if (g_net_ok) {
    d = sh_dict_new(vm, &dv);
    if (!d) return 0;
    sh_dict_put_int(vm, d, "ok", 1);
    sh_dict_put_int(vm, d, "busy", 0);
    sh_dict_put_str(vm, d, "iface", g_net_iface, (u32)sh_len(g_net_iface));
    sh_dict_put_str(vm, d, "ip", g_net_ip, (u32)sh_len(g_net_ip));
    sh_dict_put_str(vm, d, "err", "", 0);
    vm->nroots--; *ret = dv; return 1;
  }
  if (nj_start(NJ_NETUP, 20000) != 0) {
    d = sh_dict_new(vm, &dv);
    if (!d) return 0;
    sh_dict_put_int(vm, d, "ok", 0);
    sh_dict_put_int(vm, d, "busy", 0);
    sh_dict_put_str(vm, d, "err", "无法启动联网进程", 16);
    vm->nroots--; *ret = dv; return 1;
  }
  nj_brief_wait(600);
  d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", g_net_ok ? 1 : 0);
  sh_dict_put_int(vm, d, "busy", g_nj.busy ? 1 : 0);
  sh_dict_put_str(vm, d, "iface", g_net_iface, (u32)sh_len(g_net_iface));
  sh_dict_put_str(vm, d, "ip", g_net_ip, (u32)sh_len(g_net_ip));
  sh_dict_put_str(vm, d, "err", g_net_err, (u32)sh_len(g_net_err));
  vm->nroots--; *ret = dv;
  return 1;
}

/* net_down()：关闭 USB 联网（解绑 wem0 NCM gadget）并清空联网状态。
 * 若 net_up 任务仍在跑先中止；其他网络任务进行中则拒绝，避免互相踩 UDC。 */
static int sys_b_net_down(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  wm_Value dv;
  wm_Dict *d;
  const char *em = "";
  int ok = 0;
  nj_deadline(vm);
  nj_poll();
  if (g_nj.busy) {
    if (g_nj.kind != NJ_NETUP) {
      em = "有其他网络任务进行中";
    } else {
      nj_cancel();
    }
  }
  if (!em[0]) {
    int rr = hw_net_down();
    g_net_ok = 0;
    g_net_stage = 0;
    g_net_iface[0] = 0;
    g_net_ip[0] = 0;
    g_net_err[0] = 0;
    g_net_dns1 = 0;
    g_net_dns2 = 0;
    if (rr == 0) ok = 1;
    else em = "解绑 USB 网卡失败";
  }
  d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", ok);
  sh_dict_put_int(vm, d, "busy", 0);
  sh_dict_put_str(vm, d, "err", em, (u32)sh_len(em));
  vm->nroots--;
  *ret = dv;
  return 1;
}

/* U盘侧载入口：挂上 U盘 → 扫描 *.wpy → 校验 → 装入 u.<id>.wpy → 刷新启动器
 * 返回 {ok, count, names, err}。同步阻塞约 1–3 秒（角色切换后等 U盘枚举）。 */
static int sys_b_udisk_install(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  char mnt[64], names[120], err[160];
  names[0] = 0; err[0] = 0;
  int count = 0;
  dstr("udisk: install begin\n");
  if (!g_fs_ready) {
    sh_copy(err, "数据区未就绪", sizeof(err));
  } else if (!udisk_open_mnt(mnt, (int)sizeof(mnt))) {
    sh_copy(err, "未发现 U盘（检查 OTG 转接头与 U盘格式）", sizeof(err));
    dstr("udisk: no disk\n");
  } else {
    count = udisk_scan_install(mnt, names, (int)sizeof(names), err, (int)sizeof(err));
    udisk_close_mnt(mnt);
    if (count > 0) apps_scan();
  }
  dstr("udisk: install end count="); dnum(count); dstr("\n");
  wm_Value dv;
  wm_Dict *d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", count > 0 ? 1 : 0);
  sh_dict_put_int(vm, d, "count", count);
  sh_dict_put_str(vm, d, "names", names, (u32)sh_len(names));
  sh_dict_put_str(vm, d, "err", err, (u32)sh_len(err));
  vm->nroots--;
  *ret = dv;
  return 1;
}

/* sys.log_tail(n)：返回实时诊断缓冲（dbg）尾部 n 字节（默认 4000，上限 16000）。
 * 真机上 dbg 只在电源动作或应用出错时才落盘（persist_log），界面想看 fwload / nd: /
 * MISSING 这类证据必须等一次重启——这正是网络问题长期「无日志盲改」的根因。
 * 本内建让设置 / 诊断 / netcheck 随时能读到当前证据，不必重启。 */
static int sys_b_log_tail(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  i64 want = 4000;
  if (!sh_arg_int(vm, argc, args, 0, 4000, &want)) return 0;
  if (want < 256) want = 256;
  if (want > 16000) want = 16000;
  u32 n = dbg_len;
  u32 start = 0;
  if ((u32)want < n) start = n - (u32)want;
  /* 对齐到 UTF-8 字符边界，避免返回半个汉字 */
  while (start > 0 && ((u8)dbg[start] & 0xC0) == 0x80) start--;
  wm_Str *st = wm_vm_new_str(vm, dbg + start, n - start);
  if (!st) return 0;
  *ret = wm_make_obj((wm_Obj *)st);
  return 1;
}

/* sys.log_flush()：立即把 dbg 落盘（数据区 wem.log + logdump 分区），返回是否写入数据区。
 * 供界面在关键动作后主动保存证据，避免「测完忘了重启，日志没落盘」。 */
static int sys_b_log_flush(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  persist_log();
  *ret = wm_make_int(g_fs_ready ? 1 : 0);
  return 1;
}

#include "net/wsc.h"

static int wsc_sys_reboot(int recovery) {
  persist_log();
  if (recovery) return hw_reboot_recovery();
  return hw_reboot();
}
static void wsc_token_load(void) {
  char b[32]; int n = -1;
  if (g_fs_ready) n = wemfs_read(&g_wfs, "wsc.txt", b, (u32)sizeof(b), 0);
  if (n == 6 && b[0] >= '0' && b[0] <= '9') {
    for (int i = 0; i < 6; i++) if (b[i] < '0' || b[i] > '9') n = -1;
  } else n = -1;
  if (n != 6) {
    u8 r[6]; n_rand_bytes(r, 6);
    for (int i = 0; i < 6; i++) g_wsc_token[i] = (char)('0' + r[i] % 10);
    g_wsc_token[6] = 0;
    if (g_fs_ready) wemfs_write(&g_wfs, "wsc.txt", g_wsc_token, 6);
  } else { for (int i = 0; i < 6; i++) g_wsc_token[i] = b[i]; g_wsc_token[6] = 0; }
  g_wsc_reboot_fn = wsc_sys_reboot;
  g_wsc_persist_fn = persist_log;
}
static int sys_b_wsc_start(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  wsc_token_load();
  int r = wsc_start();
  wm_Value dv; wm_Dict *d = sh_dict_new(vm, &dv);
  if (!d) return 0;
  sh_dict_put_int(vm, d, "ok", r == 0 ? 1 : 0);
  sh_dict_put_str(vm, d, "transport", "usb-functionfs", 13);
  sh_dict_put_int(vm, d, "vid", 0x2a70);
  sh_dict_put_int(vm, d, "pid", 0x5743);
  sh_dict_put_str(vm, d, "code", g_wsc_token, 6);
  sh_dict_put_str(vm, d, "err", g_wsc_err, (u32)sh_len(g_wsc_err));
  vm->nroots--; *ret = dv; return 1;
}
static int sys_b_wsc_status(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  char b[512]; int n = wsc_status_text(b, (int)sizeof(b));
  wm_Str *s = wm_vm_new_str(vm, b, (u32)n);
  if (!s) return 0;
  *ret = wm_make_obj((wm_Obj *)s); return 1;
}
static int sys_b_wsc_stop(wm_VM *vm, int argc, wm_Value *args, wm_Value *ret) {
  (void)argc; (void)args;
  wsc_stop(); *ret = wm_make_int(1); return 1;
}
static wm_Builtin sys_f_wsc_start = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_wsc_start, "wsc_start" };
static wm_Builtin sys_f_wsc_status = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_wsc_status, "wsc_status" };
static wm_Builtin sys_f_wsc_stop = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_wsc_stop, "wsc_stop" };
static wm_Builtin sys_f_log_tail = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_log_tail, "log_tail" };
static wm_Builtin sys_f_log_flush = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_log_flush, "log_flush" };
static wm_Builtin sys_f_clock = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_clock, "clock" };
static wm_Builtin sys_f_clock_sec = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_clock_sec, "clock_sec" };
static wm_Builtin sys_f_date = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_date, "date" };
static wm_Builtin sys_f_date_cn = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_date_cn, "date_cn" };
static wm_Builtin sys_f_weekday = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_weekday, "weekday" };
static wm_Builtin sys_f_now_ms = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_now_ms, "now_ms" };
static wm_Builtin sys_f_epoch = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_epoch, "epoch" };
static wm_Builtin sys_f_battery = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_battery, "battery" };
static wm_Builtin sys_f_charging = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_charging, "charging" };
static wm_Builtin sys_f_brightness = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_brightness, "brightness" };
static wm_Builtin sys_f_set_brightness = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_set_brightness, "set_brightness" };
static wm_Builtin sys_f_get = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_get, "get" };
static wm_Builtin sys_f_set = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_set, "set" };
static wm_Builtin sys_f_storage = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_storage, "storage" };
static wm_Builtin sys_f_list_apps = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_list_apps, "list_apps" };
static wm_Builtin sys_f_launch = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_launch, "launch" };
static wm_Builtin sys_f_uninstall = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_uninstall, "uninstall" };
static wm_Builtin sys_f_fs_list = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_fs_list, "fs_list" };
static wm_Builtin sys_f_fs_read = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_fs_read, "fs_read" };
static wm_Builtin sys_f_fs_delete = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_fs_delete, "fs_delete" };
static wm_Builtin sys_f_toast = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_toast, "toast" };
static wm_Builtin sys_f_version = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_version, "version" };
static wm_Builtin sys_f_web_get = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_web_get, "web_get" };
static wm_Builtin sys_f_net_status = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_net_status, "net_status" };
static wm_Builtin sys_f_ntp_sync = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_ntp_sync, "ntp_sync" };
static wm_Builtin sys_f_wifi_scan = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_wifi_scan, "wifi_scan" };
static wm_Builtin sys_f_wifi_connect = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_wifi_connect, "wifi_connect" };
static wm_Builtin sys_f_wifi_disconnect = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_wifi_disconnect, "wifi_disconnect" };
static wm_Builtin sys_f_wifi_status = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_wifi_status, "wifi_status" };
static wm_Builtin sys_f_cell_status = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_cell_status, "cell_status" };
static wm_Builtin sys_f_cell_connect = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_cell_connect, "cell_connect" };
static wm_Builtin sys_f_cell_disconnect = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_cell_disconnect, "cell_disconnect" };
static wm_Builtin sys_f_net_up = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_net_up, "net_up" };
static wm_Builtin sys_f_net_down = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_net_down, "net_down" };
static wm_Builtin sys_f_udisk_install = { {0, WM_OBJ_BUILTIN, 0, 0xFF, 0}, sys_b_udisk_install, "udisk_install" };

static const wm_ModuleAttr sys_attrs[] = {
  {"clock", &sys_f_clock.h, 0},
  {"clock_sec", &sys_f_clock_sec.h, 0},
  {"date", &sys_f_date.h, 0},
  {"date_cn", &sys_f_date_cn.h, 0},
  {"weekday", &sys_f_weekday.h, 0},
  {"now_ms", &sys_f_now_ms.h, 0},
  {"epoch", &sys_f_epoch.h, 0},
  {"battery", &sys_f_battery.h, 0},
  {"charging", &sys_f_charging.h, 0},
  {"brightness", &sys_f_brightness.h, 0},
  {"set_brightness", &sys_f_set_brightness.h, 0},
  {"get", &sys_f_get.h, 0},
  {"set", &sys_f_set.h, 0},
  {"storage", &sys_f_storage.h, 0},
  {"list_apps", &sys_f_list_apps.h, 0},
  {"launch", &sys_f_launch.h, 0},
  {"uninstall", &sys_f_uninstall.h, 0},
  {"fs_list", &sys_f_fs_list.h, 0},
  {"fs_read", &sys_f_fs_read.h, 0},
  {"fs_delete", &sys_f_fs_delete.h, 0},
  {"toast", &sys_f_toast.h, 0},
  {"version", &sys_f_version.h, 0},
  {"web_get", &sys_f_web_get.h, 0},
  {"net_status", &sys_f_net_status.h, 0},
  {"ntp_sync", &sys_f_ntp_sync.h, 0},
  {"wifi_scan", &sys_f_wifi_scan.h, 0},
  {"wifi_connect", &sys_f_wifi_connect.h, 0},
  {"wifi_disconnect", &sys_f_wifi_disconnect.h, 0},
  {"wifi_status", &sys_f_wifi_status.h, 0},
  {"cell_status", &sys_f_cell_status.h, 0},
  {"cell_connect", &sys_f_cell_connect.h, 0},
  {"cell_disconnect", &sys_f_cell_disconnect.h, 0},
  {"net_up", &sys_f_net_up.h, 0},
  {"net_down", &sys_f_net_down.h, 0},
  {"udisk_install", &sys_f_udisk_install.h, 0},
  {"wsc_start", &sys_f_wsc_start.h, 0},
  {"wsc_status", &sys_f_wsc_status.h, 0},
  {"wsc_stop", &sys_f_wsc_stop.h, 0},
  {"log_tail", &sys_f_log_tail.h, 0},
  {"log_flush", &sys_f_log_flush.h, 0},
};
static wm_Module g_sys_module = {
  {0, WM_OBJ_MODULE, 0, 0xFF, 0}, "sys", sys_attrs, (int)(sizeof(sys_attrs) / sizeof(sys_attrs[0]))
};
static void sys_register_module(wm_VM *vm) {
  wm_vm_register_module(vm, &g_sys_module);
}

/* ------------------------------------------------------------ 浮层绘制 */
static void draw_error_overlay(void) {
  app_draw_error((int)g_cv.w, (int)g_cv.h);
  const char *note = g_err_is_home ? "启动器出错 · 系统无法继续，详情见 logdump 日志"
                                   : "即将自动返回桌面 · 轻点屏幕立即返回";
  u32 nl = (u32)sh_len(note);
  int w = cv_text_width(note, nl, 16);
  cv_text((1080 - w) / 2, 1346, note, nl, 16, 0xFFB9A69A);
}
static void draw_toast(u64 now) {
  if (now >= g_toast_until || !g_toast[0]) return;
  int tw = cv_text_width(g_toast, g_toast_len, 16);
  int w = tw + 64;
  if (w > 1000) w = 1000;
  int x = (1080 - w) / 2;
  cv_round_rect((float)x, 196.0f, (float)w, 64.0f, 32.0f, 0xF0181A1F);
  cv_ring((float)(x + w - 30), 228.0f, 24.0f, 1.6f, 0x55E1552A);
  cv_text(x + (w - tw) / 2, 218, g_toast, g_toast_len, 16, 0xFFF3EFE4);
}
static void draw_pill_status(void) {
  /* 返回桌面胶囊 */
  cv_round_rect(20.0f, 26.0f, 154.0f, 56.0f, 28.0f, 0xCC14161B);
  cv_ring(20.0f + 28.0f, 54.0f, 6.0f, 2.0f, 0xFFE1552A);
  const char *lbl = "返回桌面";
  u32 ll = (u32)sh_len(lbl);
  int lw = cv_text_width(lbl, ll, 16);
  cv_text(20 + 44 + (110 - lw) / 2, 44, lbl, ll, 16, 0xFFF3EFE4);
  /* 右侧时钟 + 电量 */
  char tb[24];
  sh_clock_str(tb, 0);
  u32 tl = (u32)sh_len(tb);
  int tw = cv_text_width(tb, tl, 16);
  cv_text(1044 - tw, 44, tb, tl, 16, 0xFFD8D2C6);
  int b = g_bat_pct;
  char pb[16];
  int pn = 0;
  if (b < 0) {
    pb[0] = '-'; pb[1] = '-'; pb[2] = '%'; pn = 3;
  } else {
    if (b > 100) b = 100;
    pn = sh_utoa(pb, (u64)b);
    pb[pn++] = '%';
  }
  int pw = cv_text_width(pb, (u32)pn, 16);
  cv_text(976 - pw, 44, pb, (u32)pn, 16, b < 0 ? 0xFF8F8A80 : 0xFFD8D2C6);
  cv_round_rect(880.0f, 40.0f, 36.0f, 20.0f, 5.0f, 0xFF3A3D45);
  int fw = b < 0 ? 0 : 30 * b / 100;
  if (fw < 2 && b > 0) fw = 2;
  if (fw > 0) cv_round_rect(883.0f, 43.0f, (float)fw, 14.0f, 3.0f, g_bat_chg ? 0xFF3FB6A8 : 0xFFD8D2C6);
  if (g_bat_chg) cv_text(852, 44, "充", 3, 16, 0xFF3FB6A8);
}
static const float g_pm_btns[5][4] = {
  {210.0f, 700.0f, 660.0f, 132.0f},   /* 关机 */
  {210.0f, 854.0f, 660.0f, 132.0f},   /* 重启 */
  {210.0f, 1008.0f, 660.0f, 132.0f},  /* 重启到 Recovery（橙狐） */
  {210.0f, 1162.0f, 660.0f, 132.0f},  /* 重启到 Fastboot */
  {210.0f, 1316.0f, 660.0f, 112.0f},  /* 取消 */
};
static void pm_button(float x, float y, float w, float h, u32 bg, const char *label) {
  cv_round_rect(x, y, w, h, 56.0f, bg);
  u32 ll = (u32)sh_len(label);
  int tw = cv_text_width(label, ll, 32);
  cv_text((int)x + ((int)w - tw) / 2, (int)y + ((int)h - 36) / 2, label, ll, 32, 0xFFF3EFE4);
}
static void draw_power_menu(void) {
  cv_rect(0, 0, 1080, 2160, 0xB8000000);
  cv_round_rect(150.0f, 520.0f, 780.0f, 1000.0f, 48.0f, 0xFF15171D);
  cv_ring(150.0f + 780.0f - 70.0f, 520.0f + 70.0f, 24.0f, 2.4f, 0x66E1552A);
  app_text(210, 570, "电源", 32, 0xFFF3EFE4);
  app_text(210, 626, "长按电源键呼出 · 轻点选择 · 返回也在这里", 16, 0xFF8F8A80);
  pm_button(g_pm_btns[0][0], g_pm_btns[0][1], g_pm_btns[0][2], g_pm_btns[0][3], 0xFF7A2E22, "关机");
  pm_button(g_pm_btns[1][0], g_pm_btns[1][1], g_pm_btns[1][2], g_pm_btns[1][3], 0xFF24303A, "重启");
  pm_button(g_pm_btns[2][0], g_pm_btns[2][1], g_pm_btns[2][2], g_pm_btns[2][3], 0xFF1F3531, "重启到 Recovery（橙狐）");
  pm_button(g_pm_btns[3][0], g_pm_btns[3][1], g_pm_btns[3][2], g_pm_btns[3][3], 0xFF2B2A22, "重启到 Fastboot");
  pm_button(g_pm_btns[4][0], g_pm_btns[4][1], g_pm_btns[4][2], g_pm_btns[4][3], 0xFF232730, "取消");
}
static int pm_hit(int i, int x, int y) {
  return x >= (int)g_pm_btns[i][0] && x <= (int)(g_pm_btns[i][0] + g_pm_btns[i][2]) &&
         y >= (int)g_pm_btns[i][1] && y <= (int)(g_pm_btns[i][1] + g_pm_btns[i][3]);
}
static void do_power_off(void) {
  dstr("power off requested\n");
  persist_log();
  if (hw_power_off() != 0) {
    dstr("power off failed\n");
    shell_toast_c("关机失败", 12);
  }
  g_power_menu = 0;
}
static void do_reboot(void) {
  dstr("reboot requested\n");
  persist_log();
  if (hw_reboot() != 0) {
    dstr("reboot failed\n");
    shell_toast_c("重启失败", 12);
  }
  g_power_menu = 0;
}
static void do_reboot_recovery(void) {
  dstr("reboot recovery requested\n");
  persist_log();
  if (hw_reboot_recovery() != 0) {
    dstr("reboot recovery failed\n");
    shell_toast_c("进入 Recovery 失败", 12);
  }
  g_power_menu = 0;
}
static void do_reboot_fastboot(void) {
  dstr("reboot fastboot requested\n");
  persist_log();
  if (hw_reboot_fastboot() != 0) {
    dstr("reboot fastboot failed\n");
    shell_toast_c("进入 Fastboot 失败", 12);
  }
  g_power_menu = 0;
}

/* ------------------------------------------------------------ 初始化 */
static void shell_init(u64 now) {
  g_now_ms = now;
  g_napps = 0;
  g_cur_id[0] = 0;
  g_cur_is_home = 0;
  g_pending_launch[0] = 0;
  g_fs_ready = 0;
  g_fs_persist = 0;
  g_fs_fresh = 0;
  g_bat_pct = -1;
  g_bat_chg = 0;
  g_bat_ms = 0;
  g_screen_off = 0;
  g_power_menu = 0;
  g_power_down_t = 0;
  g_power_fired = 0;
  g_power_woke = 0;
  g_ignore_touch = 0;
  g_toast[0] = 0;
  g_toast_len = 0;
  g_toast_until = 0;
  g_err_active = 0;
  g_err_is_home = 0;
  g_err_time = 0;
  {
    u8 *p = (u8 *)&g_wfs;
    for (u32 i = 0; i < (u32)sizeof(g_wfs); i++) p[i] = 0;
    g_wfs.fd = -1;
  }
  kb_init();
  settings_defaults();

  P3_CKPT("sh_enter");
  u64 dev_bytes = 0;
  int persist = 0;
#ifdef P3_NO_FS
  int fd = -1;
  dstr("P3_NO_FS: skip userdata (memory-only stage)\n");
#else
  int fd = hw_open_userdata(&dev_bytes, &persist);
#endif
  P3_CKPT("sh_userdata_probed");
  if (fd >= 0) {
    char why[64];
    why[0] = 0;
    if (wemfs_open(&g_wfs, fd, dev_bytes, why, sizeof(why))) {
      g_fs_ready = 1;
      g_fs_persist = persist;
      g_fs_fresh = g_wfs.fresh;
      dstr("wemfs ready persist="); dnum(persist);
      dstr(" fresh="); dnum(g_wfs.fresh);
      dstr(" files="); dnum((long)g_wfs.nfiles);
      dstr(" blocks="); dnum((long)g_wfs.total_blocks);
      dstr(" gen="); dnum((long)g_wfs.gen);
      dstr("\n");
      if (g_wfs.fresh && persist) dstr("wemfs formatted (first boot on data partition)\n");
    } else {
      dstr("wemfs open FAIL why="); dstr(why); dstr("\n");
    }
  } else {
    dstr("userdata open FAIL\n");
  }
  P3_CKPT("sh_wemfs_ready");

  if (g_fs_ready) {
    for (int i = 0; i < SH_NSYS; i++) {
      char name[32];
      int k = 0;
      name[k++] = 's'; name[k++] = '.';
      for (const char *p = g_systab[i].id; *p; p++) name[k++] = *p;
      const char *suf = ".wpy";
      while (*suf) name[k++] = *suf++;
      name[k] = 0;
      int ok = wemfs_seed(&g_wfs, name, g_systab[i].src, g_systab[i].len);
      if (!ok) { dstr("seed FAIL "); dstr(name); dstr("\n"); }
    }
    /* 首次格式化后预装示例用户应用「你好」（仅首次；卸载后重启不会恢复） */
    if (g_wfs.fresh) {
      if (wemfs_write(&g_wfs, "u.hello.wpy", g_src_hello, g_src_hello_len))
        dstr("seeded user app u.hello.wpy\n");
      else
        dstr("seed FAIL u.hello.wpy\n");
    }
  }
  settings_load();
  apply_brightness();
  time_restore();
  P3_CKPT("sh_settings_done");
  battery_update(now);
  P3_CKPT("sh_battery_done");
  /* 把原厂分区里的 Wi-Fi/基带固件挂进来，初始化 Wi-Fi / SIM 子系统（不自动拨号） */
  fw_stage_all();
  wf_init();
  cl_init();
  P3_CKPT("fw_wifi_cell_init");
  apps_scan();
  dstr("apps="); dnum(g_napps);
  dstr(" brightness="); dnum(g_set_brightness);
  dstr(" fmt24="); dnum(g_set_fmt24);
  dstr(" bat="); dnum(g_bat_pct); dstr("\n");
  P3_CKPT("sh_apps_scanned");
  P3_CKPT("sh_apps_scanned2");
  shell_launch(now, "home");
  P3_CKPT("sh_home_launched");
  net_state_poll(1);
  /* 不开机自动联网（避免启动早期绑定 USB UDC 触发内核异常导致莫名重启）。
   * 联网在用户明确操作时（设置「立即对时」/ 浏览器打开网页）由工作子进程按需执行。 */
}

/* ------------------------------------------------------------ 输入路由 */
static void shell_on_input(u64 now, int kind, int code, int x, int y) {
  g_now_ms = now;
  /* 息屏：触摸/按键唤醒 */
  if (g_screen_off) {
    if (kind == 1 || kind == 4) {
      g_screen_off = 0;
      apply_brightness();
      dstr("screen wake\n");
      if (kind == 1) g_ignore_touch = 1;
      else if (code == 116) g_power_woke = 1;
    } else if (kind == 3 && g_ignore_touch) {
      g_ignore_touch = 0;
    }
    return;
  }
  if (kind == 5) { /* 按键抬起 */
    if (code == 116) {
      u64 dur = g_power_down_t ? now - g_power_down_t : 0;
      g_power_down_t = 0;
      if (g_power_fired) { g_power_fired = 0; return; }
      if (g_power_woke) { g_power_woke = 0; return; }
      if (dur >= 40) {
        g_screen_off = 1;
        hw_set_brightness(0);
        dstr("screen off\n");
      }
    }
    return;
  }
  if (kind == 4) { /* 按键按下 */
    if (code == 116) {
      if (g_power_menu) { g_power_menu = 0; g_power_down_t = 0; return; }
      g_power_down_t = now;
      g_power_fired = 0;
      return;
    }
    if (code == 114 || code == 115) {
      if (kb_active() || g_power_menu || g_err_active) return;
      if (!app_event(now, 4, code, 0, 0)) handle_event_fail(now);
      else if (g_app.quit) { shell_launch(now, "home"); g_ignore_touch = 1; return; }
      process_pending(now, 0);
      return;
    }
    return;
  }
  /* 触摸事件 */
  if (g_err_active) {
    if (kind == 1 && !g_err_is_home) {
      shell_launch(now, "home");
      g_ignore_touch = 1;
    }
    return;
  }
  if (g_power_menu) {
    if (kind == 1) {
      if (pm_hit(0, x, y)) do_power_off();
      else if (pm_hit(1, x, y)) do_reboot();
      else if (pm_hit(2, x, y)) do_reboot_recovery();
      else if (pm_hit(3, x, y)) do_reboot_fastboot();
      else if (pm_hit(4, x, y)) g_power_menu = 0;
    }
    return;
  }
  if (kb_active()) {
    if (kind == 1) {
      int rc = kb_touch(x, y, now);
      if (rc == 1) {
        static char tmp[2048];
        u32 tl = kb_text_len();
        if (tl > sizeof(tmp) - 1) tl = (u32)sizeof(tmp) - 1;
        for (u32 i = 0; i < tl; i++) tmp[i] = kb_text()[i];
        tmp[tl] = 0;
        kb_close();
        dstr("kb done len="); dnum((long)tl); dstr("\n");
        if (!g_app.inited || g_app.vm.has_err) return;
        if (!app_event_text(now, tmp, tl)) { handle_event_fail(now); return; }
        if (g_app.quit) { shell_launch(now, "home"); return; }
        process_pending(now, 0);
      } else if (rc == 2) {
        kb_close();
        dstr("kb cancel\n");
      }
    }
    return;
  }
  if (g_ignore_touch) {
    if (kind == 3) g_ignore_touch = 0;
    return;
  }
  if (kind == 1 && !g_cur_is_home) {
    if (x >= 20 && x <= 20 + 154 && y >= 26 && y <= 26 + 56) {
      dstr("back pill\n");
      shell_launch(now, "home");
      g_ignore_touch = 1;
      return;
    }
  }
  if (!app_event(now, kind, code, x, y)) { handle_event_fail(now); return; }
  if (g_app.quit) { shell_launch(now, "home"); g_ignore_touch = 1; return; }
  process_pending(now, (kind == 1) ? 1 : 0);
}

/* ------------------------------------------------------------ 每帧渲染 */
static void shell_frame(u64 now) {
  g_now_ms = now;
  battery_update(now);
  net_state_poll(0);
  wsc_poll();

  /* 长按电源键 -> 电源菜单 */
  if (g_power_down_t && !g_power_fired && !g_screen_off && !g_power_menu &&
      now - g_power_down_t >= 850 && !g_err_active) {
    g_power_fired = 1;
    kb_close();
    g_power_menu = 1;
    dstr("power menu open\n");
  }

  if (g_err_active) {
    if (!g_err_is_home && now - g_err_time >= 2800) {
      g_err_active = 0;
      shell_launch(now, "home");
      if (g_err_active) { draw_error_overlay(); return; }
    } else {
      draw_error_overlay();
      return;
    }
  }

  /* 应用帧（最多切换两轮：退出/启动/崩溃后重画） */
  for (int pass = 0; pass < 2; pass++) {
    if (g_err_active) { draw_error_overlay(); return; }
    int ok = app_frame(now);
    if (!ok) {
      if (g_app.quit) { shell_launch(now, "home"); continue; }
      enter_error(now, "frame");
      draw_error_overlay();
      return;
    }
    if (g_app.quit) { shell_launch(now, "home"); continue; }
    if (g_pending_launch[0]) { process_pending(now, 0); continue; }
    break;
  }
  if (g_err_active) { draw_error_overlay(); return; }

  /* 系统浮层 */
  if (g_toast_until > now && g_toast[0]) draw_toast(now);
  if (!g_cur_is_home && !kb_active() && !g_power_menu) draw_pill_status();
  if (kb_active()) kb_draw(now);
  if (g_power_menu) draw_power_menu();
}
