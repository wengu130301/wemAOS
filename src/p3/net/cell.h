/* wemAOS P3.6 蜂窝数据（SIM 卡）：PIL 启动 modem + AT 口状态/拨号 + PPP
 *   1) 挂载 modem/firmware 分区放好 mba.mbn / modem.mdt（由 fwload.h 完成）
 *   2) PIL：向 /sys/bus/msm_subsys/devices/subsysN/state 写 ONLINE 启动基带
 *   3) AT 口 /dev/at_mdm0：查 SIM、信号、注册、设 APN
 *   4) 数据：优先 ATD*99# + PPP（/dev/ppp）；若已有 rmnet_data0 则直接 DHCP
 * 主机端 P3_CELL_FAKE=1 提供假状态，便于 UI 测试。
 */
#ifndef P3_CELL_H
#define P3_CELL_H

static int cl_slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }
static void cl_scpy(char *d, const char *s, int cap) {
  int n = 0;
  if (!d || cap <= 0) return;
  if (s) { while (s[n] && n < cap - 1) { d[n] = s[n]; n++; } }
  d[n] = 0;
}
static int cl_scmp(const char *a, const char *b) {
  if (!a || !b) return a == b ? 0 : (a ? 1 : -1);
  while (*a && *b && *a == *b) { a++; b++; }
  return (int)(unsigned char)*a - (int)(unsigned char)*b;
}
static int cl_shas(const char *hay, const char *needle) {
  if (!hay || !needle) return 0;
  int nl = cl_slen(needle);
  if (!nl) return 1;
  for (const char *p = hay; *p; p++) {
    int i = 0;
    while (i < nl && p[i] && p[i] == needle[i]) i++;
    if (i == nl) return 1;
  }
  return 0;
}

#ifdef WEM_HOST_BUILD
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

typedef struct {
  int modem_up;
  int sim_ready;
  int registered;
  int signal;          /* 0-31，99=未知 */
  char carrier[32];
  char apn[64];
  int connected;
  u32 ip;
  char err[160];
  int fake;
} cl_State;

static cl_State g_cl;

static void cl_init(void) {
  for (int i = 0; i < (int)sizeof(g_cl); i++) ((u8 *)&g_cl)[i] = 0;
  cl_scpy(g_cl.apn, "cmnet", (int)sizeof(g_cl.apn));
  g_cl.signal = 99;
  if (getenv("P3_CELL_FAKE")) {
    g_cl.fake = 1;
    g_cl.modem_up = 1;
    g_cl.sim_ready = 1;
    g_cl.registered = 1;
    g_cl.signal = 22;
    cl_scpy(g_cl.carrier, "中国移动", (int)sizeof(g_cl.carrier));
  }
}
static int cl_at(const char *cmd, char *resp, int cap, int timeout_ms) {
  (void)cmd; (void)timeout_ms;
  if (g_cl.fake) {
    if (cl_shas(cmd, "CPIN")) cl_scpy(resp, "+CPIN: READY", cap);
    else if (cl_shas(cmd, "CSQ")) cl_scpy(resp, "+CSQ: 22,99", cap);
    else if (cl_shas(cmd, "CREG") || cl_shas(cmd, "CEREG")) cl_scpy(resp, "+CEREG: 0,1", cap);
    else if (cl_shas(cmd, "COPS")) cl_scpy(resp, "+COPS: 0,0,\"CHINA MOBILE\"", cap);
    else if (cl_shas(cmd, "CGDCONT")) cl_scpy(resp, "OK", cap);
    else if (cl_shas(cmd, "CGATT")) cl_scpy(resp, "+CGATT: 1", cap);
    else cl_scpy(resp, "OK", cap);
    return 0;
  }
  if (resp && cap > 0) resp[0] = 0;
  return -1;
}
static int cl_query(void) {
  if (g_cl.fake) return 0;
  return -1;
}
static int cl_set_apn(const char *apn) {
  int i = 0;
  for (; apn && apn[i] && i < 63; i++) g_cl.apn[i] = apn[i];
  g_cl.apn[i] = 0;
  return g_cl.fake ? 0 : -1;
}
static int cl_bringup(void) {
  if (g_cl.fake) return 0;
  cl_scpy(g_cl.err, "主机端无蜂窝硬件", (int)sizeof(g_cl.err));
  return -1;
}
static int cl_dial(void) {
  if (g_cl.fake) {
    g_cl.connected = 1;
    g_cl.ip = 0x0a000002;
    cl_scpy(g_cl.err, "", (int)sizeof(g_cl.err));
    return 0;
  }
  cl_scpy(g_cl.err, "主机端无蜂窝硬件", (int)sizeof(g_cl.err));
  return -1;
}
static void cl_disconnect(void) { g_cl.connected = 0; }

#else /* ---------------------- 设备端 ---------------------- */

#ifndef NULL
#define NULL ((void *)0)
#endif

#define CL_SYS_openat 56
#define CL_SYS_close 57
#define CL_SYS_read 63
#define CL_SYS_write 64
#define CL_SYS_ppoll 73
#define CL_SYS_nanosleep 101
#define CL_AT_FDCWD (-100)

typedef struct {
  int modem_up;
  int sim_ready;
  int registered;
  int signal;
  char carrier[32];
  char apn[64];
  int connected;
  u32 ip;
  char err[160];
  int at_fd;
} cl_State;

static cl_State g_cl;

static void cl_path_cat(char *out, int cap, const char *a, const char *b) {
  int n = 0;
  while (a[n] && n < cap - 1) { out[n] = a[n]; n++; }
  int j = 0;
  while (b[j] && n < cap - 1) out[n++] = b[j++];
  out[n] = 0;
}

static void cl_init(void) {
  for (int i = 0; i < (int)sizeof(g_cl); i++) ((u8 *)&g_cl)[i] = 0;
  g_cl.signal = 99;
  g_cl.at_fd = -1;
  /* 默认 APN */
  const char *d = "cmnet";
  int i = 0;
  for (; d[i]; i++) g_cl.apn[i] = d[i];
  g_cl.apn[i] = 0;
}

static void cl_msleep(int ms) {
  struct { i64 s, n; } ts;
  ts.s = ms / 1000;
  ts.n = (i64)(ms % 1000) * 1000000LL;
  sc6(CL_SYS_nanosleep, (long)&ts, 0, 0, 0, 0, 0);
}
/* 单调时钟（aarch64 clock_gettime=113），用于硬预算 */
static u64 cl_now_ms(void) {
  struct { i64 s, n; } ts;
  ts.s = 0; ts.n = 0;
  sc6(113 /*SYS_clock_gettime*/, 1 /*CLOCK_MONOTONIC*/, (long)&ts, 0, 0, 0, 0);
  return (u64)ts.s * 1000ULL + (u64)ts.n / 1000000ULL;
}
static void cl_set_err(const char *em) {
  int i = 0;
  for (; em[i] && i < 159; i++) g_cl.err[i] = em[i];
  g_cl.err[i] = 0;
}

/* PIL 启动 modem 的正确入口是打开 /dev/subsys_modem（字符设备 open 会调
 * subsystem_get()，阻塞到固件加载完）；sysfs 的 state 属性是只读的，往它写
 * ONLINE 根本不会触发启动（旧实现一直在空等）。用独立栈 clone 一个子进程去
 * open 并保持 fd 打开（open 可阻塞数秒～数十秒），父进程只轮询 state。 */
static u8 cl_pil_stack[8192];
static char cl_pil_kick_path[48];
static void cl_pil_kick_fn(void) {
  long fd = sc6(CL_SYS_openat, CL_AT_FDCWD, (long)cl_pil_kick_path, 0 /*O_RDONLY*/, 0, 0, 0);
  (void)fd;
  for (;;) cl_msleep(5000);
}
static long cl_pil_kick(const char *path) {
  int i = 0;
  for (; path[i] && i < 44; i++) cl_pil_kick_path[i] = path[i];
  cl_pil_kick_path[i] = 0;
  unsigned long sp = (unsigned long)(cl_pil_stack + sizeof(cl_pil_stack));
  sp &= ~15UL;
  register long x0 __asm__("x0") = 17; /* SIGCHLD */
  register long x1 __asm__("x1") = (long)sp;
  register long x2 __asm__("x2") = (long)cl_pil_kick_fn;
  register long x8 __asm__("x8") = 220; /* SYS_clone */
  __asm__ __volatile__(
      "svc #0\n"
      "cbnz x0, 1f\n"
      "blr x2\n"
      "mov x8, #93\n"
      "mov x0, #0\n"
      "svc #0\n"
      "1:\n"
      : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory", "cc");
  return x0;
}
static int cl_read_small(const char *path, char *buf, int cap) {
  long fd = sc6(CL_SYS_openat, CL_AT_FDCWD, (long)path, 0, 0, 0, 0);
  if (fd < 0) return -1;
  long r = sc6(CL_SYS_read, fd, (long)buf, (long)(cap - 1), 0, 0, 0);
  sc6(CL_SYS_close, fd, 0, 0, 0, 0, 0);
  if (r < 0) return (int)r;
  buf[r] = 0;
  while (r > 0 && (buf[r - 1] == '\n' || buf[r - 1] == '\r' || buf[r - 1] == ' ')) buf[--r] = 0;
  return (int)r;
}
/* 找 name=="modem" 的 subsysN 的 state 路径（各 msm_subsys 设备名字/状态打进日志） */
static int cl_find_modem(char *sp, int cap) {
  const char *base = "/sys/bus/msm_subsys/devices";
  for (int n = 0; n < 8; n++) {
    char nm[160], pn[192], ps[192], namev[24], st[24];
    int k = 0;
    for (int i = 0; base[i] && k < 140; i++) nm[k++] = base[i];
    nm[k++] = '/'; nm[k++] = 's'; nm[k++] = 'u'; nm[k++] = 'b'; nm[k++] = 's'; nm[k++] = 'y'; nm[k++] = 's';
    nm[k++] = (char)('0' + n);
    nm[k] = 0;
    int kk = 0; for (int i = 0; nm[i] && kk < 170; i++) pn[kk++] = nm[i];
    pn[kk++] = '/'; pn[kk++] = 'n'; pn[kk++] = 'a'; pn[kk++] = 'm'; pn[kk++] = 'e'; pn[kk] = 0;
    int kn = 0; for (int i = 0; nm[i] && kn < 180; i++) ps[kn++] = nm[i];
    ps[kn++] = '/'; ps[kn++] = 's'; ps[kn++] = 't'; ps[kn++] = 'a'; ps[kn++] = 't'; ps[kn++] = 'e'; ps[kn] = 0;
    int ln = cl_read_small(pn, namev, (int)sizeof(namev));
    int ls = cl_read_small(ps, st, (int)sizeof(st));
    if (ln < 0 && ls < 0) continue;
    dstr("[cell] subsys"); dnum(n); dstr(" name=");
    dstr(ln >= 0 ? namev : "?"); dstr(" state="); dstr(ls >= 0 ? st : "?"); dstr("\n");
    if (ln > 0 && namev[0] == 'm' && namev[1] == 'o' && namev[2] == 'd' && namev[3] == 'e' && namev[4] == 'm') {
      int m = 0; for (int i = 0; ps[i] && m < cap - 1; i++) sp[m++] = ps[i];
      sp[m] = 0;
      return 1;
    }
  }
  return 0;
}
/* 启动 modem（PIL）。成功 ONLINE 返回 0 */
/* PIL 拉起 modem 的安全闸：固件不齐（mba.mbn / modem.mdt）绝不碰 /dev/subsys_modem，
 * 否则 PIL 失败会走子系统重启（SSR），真机表现为崩溃重启；且每次开机只试一次。 */
static int g_cl_modem_kicked = 0;
static int cl_exists(const char *p) {
  long fd = sc6(CL_SYS_openat, CL_AT_FDCWD, (long)p, 0, 0, 0, 0);
  if (fd < 0) return 0;
  sc6(CL_SYS_close, fd, 0, 0, 0, 0, 0);
  return 1;
}
static int cl_modem_fw_ready(void) {
  static const char *need[] = { "/lib/firmware/mba.mbn", "/lib/firmware/modem.mdt", 0 };
  int ok = 1;
  for (int i = 0; need[i]; i++) {
    if (!cl_exists(need[i])) {
      dstr("[cell] PIL firmware MISSING "); dstr(need[i]); dstr("\n");
      ok = 0;
    }
  }
  return ok;
}
static int cl_boot_modem(int budget_ms) {
  char sp[192], dev[48];
  u64 t0 = cl_now_ms();
  if (!cl_find_modem(sp, (int)sizeof(sp))) {
    /* 没有 msm_subsys 命名文件时按常见设备名兜底 */
    dstr("[cell] no msm_subsys modem node, try /dev/subsys_modem\n");
    int k = 0;
    const char *d0 = "/dev/subsys_modem";
    for (; d0[k]; k++) dev[k] = d0[k];
    dev[k] = 0;
  } else {
    char st[24];
    if (cl_read_small(sp, st, (int)sizeof(st)) >= 0 && st[0] == 'O' && st[1] == 'N') {
      g_cl.modem_up = 1;
      dstr("[cell] modem already ONLINE\n");
      return 0;
    }
    int k = 0;
    const char *d0 = "/dev/subsys_modem";
    for (; d0[k]; k++) dev[k] = d0[k];
    dev[k] = 0;
  }
  if (g_cl_modem_kicked) {
    dstr("[cell] modem kick already attempted this boot, skip\n");
    return -1;
  }
  if (!cl_modem_fw_ready()) {
    dstr("[cell] skip modem boot: PIL firmware incomplete (SSR risk)\n");
    return -1;
  }
  g_cl_modem_kicked = 1;
  long pid = cl_pil_kick(dev);
  dstr("[cell] pil open "); dstr(dev); dstr(" pid="); dnum(pid); dstr("\n");
  if (pid < 0) return -1;
  for (;;) {
    if (cl_now_ms() - t0 >= (u64)budget_ms) break;
    if (sp[0]) {
      char st[24];
      if (cl_read_small(sp, st, (int)sizeof(st)) >= 0 && st[0] == 'O' && st[1] == 'N') {
        g_cl.modem_up = 1;
        dstr("[cell] modem ONLINE ms="); dnum((long)(cl_now_ms() - t0)); dstr("\n");
        return 0;
      }
    }
    cl_msleep(150);
  }
  dstr("[cell] modem not ONLINE in "); dnum(budget_ms); dstr("ms\n");
  return -1;
}

/* 打开 AT 口：O_NONBLOCK——glink 通道未就绪时 open 可能永久阻塞 */
static int cl_open_at(int budget_ms) {
  static const char *ports[] = {
    "/dev/at_mdm0", "/dev/at_mdm1", "/dev/smdcntl8",
    "/dev/glinkpkt_at", "/dev/at0", NULL
  };
  u64 t0 = cl_now_ms();
  while (cl_now_ms() - t0 < (u64)budget_ms) {
    for (int i = 0; ports[i]; i++) {
      long fd = sc6(CL_SYS_openat, CL_AT_FDCWD, (long)ports[i],
                    02 /*O_RDWR*/ | 0x800 /*O_NONBLOCK*/, 0, 0, 0);
      if (fd >= 0) {
        g_cl.at_fd = (int)fd;
        return 0;
      }
    }
    cl_msleep(150);
  }
  return -1;
}

/* AT 命令：剩余预算 timeout_ms 内等 OK/ERROR/CONNECT。成功 0，失败 -1。
 * 注意：以往任何数据都算成功，导致 CONNECT 没等到也继续拨号 → 再叠加两条
 * 各 8 秒的 ATD 重试，总耗时超过 worker 40 秒硬超时被强杀（真机「40秒后
 * 显示超时连接失败」的根因）。现在严格等 OK/CONNECT/ERROR 三类终值。 */
static int cl_at(const char *cmd, char *resp, int cap, int timeout_ms) {
  if (g_cl.at_fd < 0) {
    if (cl_open_at(800) != 0) {
      if (resp && cap > 0) resp[0] = 0;
      return -1;
    }
  }
  char line[128];
  int n = 0;
  for (; cmd[n] && n < 120; n++) line[n] = cmd[n];
  line[n++] = '\r';
  sc6(CL_SYS_write, g_cl.at_fd, (long)line, n, 0, 0, 0);
  int got = 0;
  if (resp && cap > 0) resp[0] = 0;
  int waited = 0;
  char buf[256];
  while (waited < timeout_ms) {
    struct { int fd; short ev, rev; } p;
    struct { i64 s, n; } ts;
    p.fd = g_cl.at_fd; p.ev = 0x001; p.rev = 0;
    ts.s = 0; ts.n = 80 * 1000 * 1000LL;
    long pr = sc6(CL_SYS_ppoll, (long)&p, 1, (long)&ts, 0, 0, 0);
    waited += 80;
    if (pr <= 0) continue;
    long r = sc6(CL_SYS_read, g_cl.at_fd, (long)buf, sizeof(buf) - 1, 0, 0, 0);
    if (r <= 0) continue;
    int take = (int)r;
    if (take > cap - 1) take = cap - 1;
    if (resp) {
      for (int i = 0; i < take; i++) resp[got + i] = buf[i];
      got += take;
      resp[got] = 0;
    }
    /* 找终值：OK / ERROR / CONNECT */
    for (int i = 0; i < got - 1; i++) {
      if (!resp) break;
      if (resp[i] == 'O' && resp[i + 1] == 'K') return 0;
      if (resp[i] == 'E' && resp[i + 1] == 'R') return -1;
      if (resp[i] == 'C' && resp[i + 1] == 'O' && got > i + 6 &&
          resp[i + 2] == 'N' && resp[i + 3] == 'N' && resp[i + 4] == 'E' &&
          resp[i + 5] == 'C' && resp[i + 6] == 'T') return 0;
    }
    if (got >= cap - 1) break;
  }
  return -1;
}

/* 解析 +CSQ: 22,99 */
static void cl_parse_csq(const char *s) {
  const char *p = s;
  while (*p && !(*p == 'C' && p[1] == 'S' && p[2] == 'Q')) p++;
  if (!*p) return;
  while (*p && *p != ':') p++;
  if (*p == ':') p++;
  while (*p == ' ') p++;
  int v = 0, nd = 0;
  while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; nd = 1; }
  if (nd) g_cl.signal = v;
}

/* 查询状态（可传预算；默认给 2.5s，避免拖死拨号主流程） */
static int cl_query_b(int budget_ms);
static int cl_query(void) { return cl_query_b(2500); }
static int cl_query_b(int budget_ms) {
  char r[256];
  u64 t0 = cl_now_ms();
  int left = budget_ms;
  if (cl_at("AT+CPIN?", r, sizeof(r), left > 1200 ? 1200 : left) == 0) {
    if (cl_shas(r, "READY")) g_cl.sim_ready = 1;
    else g_cl.sim_ready = 0;
  }
  left = budget_ms - (int)(cl_now_ms() - t0); if (left < 200) left = 200;
  if (cl_at("AT+CSQ", r, sizeof(r), left > 800 ? 800 : left) == 0) cl_parse_csq(r);
  left = budget_ms - (int)(cl_now_ms() - t0); if (left < 200) left = 200;
  if (cl_at("AT+CEREG?", r, sizeof(r), left > 800 ? 800 : left) == 0) {
    if (cl_shas(r, ",1") || cl_shas(r, ",5")) g_cl.registered = 1;
    else g_cl.registered = 0;
  } else if (cl_at("AT+CREG?", r, sizeof(r), 600) == 0) {
    if (cl_shas(r, ",1") || cl_shas(r, ",5")) g_cl.registered = 1;
    else g_cl.registered = 0;
  }
  left = budget_ms - (int)(cl_now_ms() - t0); if (left < 150) left = 150;
  if (cl_at("AT+COPS?", r, sizeof(r), left > 900 ? 900 : left) == 0) {
    const char *q = r;
    int nq = 0;
    for (; *q && nq < 2; q++) if (*q == '"') nq++;
    if (nq == 2) {
      int i = 0;
      while (*q && *q != '"' && i < 31) g_cl.carrier[i++] = *q++;
      g_cl.carrier[i] = 0;
    }
  }
  return 0;
}

/* 设置 APN */
static int cl_set_apn(const char *apn) {
  int i = 0;
  for (; apn[i] && i < 63; i++) g_cl.apn[i] = apn[i];
  g_cl.apn[i] = 0;
  char cmd[96];
  int n = 0;
  const char *p = "AT+CGDCONT=1,\"IP\",\"";
  while (*p) cmd[n++] = *p++;
  for (int j = 0; g_cl.apn[j]; j++) cmd[n++] = g_cl.apn[j];
  cmd[n++] = '"';
  cmd[n] = 0;
  char r[128];
  return cl_at(cmd, r, sizeof(r), 1500);
}

/* ---------- 最小 PPP（LCP + IPCP）：拿真 IP，否则「已连接」是假的 ---------- */
#define CL_N_PPP 3
#define CL_TIOCSETD 0x5423
#define CL_PPPIOCGCHAN 0x80047437
#define CL_PPPIOCNEWUNIT 0xc004743e
#define CL_PPPIOCATTCHAN 0x40047438
#define CL_PPPIOCCONNECT 0x4004743a

static int cl_ppp_wr(int fd, u16 proto, const u8 *info, int ilen) {
  u8 buf[320];
  if (ilen + 2 > (int)sizeof(buf)) return -1;
  buf[0] = (u8)(proto >> 8); buf[1] = (u8)(proto & 0xff);
  for (int i = 0; i < ilen; i++) buf[2 + i] = info[i];
  long w = sc6(CL_SYS_write, fd, (long)buf, ilen + 2, 0, 0, 0);
  return w == ilen + 2 ? 0 : -1;
}
/* 读一帧：返回 info 长度，*proto 填协议；超时/错误 -1 */
static int cl_ppp_rd(int fd, u16 *proto, u8 *info, int cap, int timeout_ms) {
  u64 t0 = cl_now_ms();
  while ((int)(cl_now_ms() - t0) < timeout_ms) {
    struct { int fd; short ev, rev; } p;
    struct { i64 s, n; } ts;
    p.fd = fd; p.ev = 0x001; p.rev = 0;
    ts.s = 0; ts.n = 80 * 1000 * 1000LL;
    long pr = sc6(CL_SYS_ppoll, (long)&p, 1, (long)&ts, 0, 0, 0);
    if (pr <= 0) continue;
    u8 buf[512];
    long r = sc6(CL_SYS_read, fd, (long)buf, sizeof(buf), 0, 0, 0);
    if (r <= 0) continue;
    int o = 0;
    /* 可能带 0xff 0x03 地址/控制域 */
    if (r >= 4 && buf[0] == 0xff && buf[1] == 0x03) o = 2;
    if (r - o < 2) continue;
    *proto = (u16)((buf[o] << 8) | buf[o + 1]);
    int n = (int)r - o - 2;
    if (n > cap) n = cap;
    for (int i = 0; i < n; i++) info[i] = buf[o + 2 + i];
    return n;
  }
  return -1;
}

/* 在 AT 口上跑最小 PPP：LCP 握手 → IPCP 拿 IP/DNS → 配置 pppN。
 * 预算 budget_ms（含 LCP+IPCP 全部往返）。成功 0 并填 g_cl.ip。 */
static int cl_ppp_up(int budget_ms) {
  u64 t0 = cl_now_ms();
  u64 deadline = t0 + (u64)(budget_ms > 0 ? budget_ms : 0);
  /* 挂 N_PPP 线路规程 */
  int ldisc = CL_N_PPP;
  if (x_ioctl(g_cl.at_fd, CL_TIOCSETD, &ldisc) != 0) {
    cl_set_err("PPP 线路规程挂载失败");
    return -1;
  }
  int ch = -1;
  if (x_ioctl(g_cl.at_fd, CL_PPPIOCGCHAN, &ch) != 0 || ch < 0) {
    cl_set_err("PPP 取通道失败");
    return -1;
  }
  long ufd = sc6(CL_SYS_openat, CL_AT_FDCWD, (long)"/dev/ppp", 02, 0, 0, 0);
  if (ufd < 0) { cl_set_err("打开 /dev/ppp 失败"); return -1; }
  int unit = -1;
  if (x_ioctl((int)ufd, CL_PPPIOCNEWUNIT, &unit) != 0 || unit < 0) {
    sc6(CL_SYS_close, ufd, 0, 0, 0, 0, 0);
    cl_set_err("PPP 建单元失败");
    return -1;
  }
  long cfd = sc6(CL_SYS_openat, CL_AT_FDCWD, (long)"/dev/ppp", 02, 0, 0, 0);
  if (cfd < 0) {
    sc6(CL_SYS_close, ufd, 0, 0, 0, 0, 0);
    cl_set_err("PPP 打开通道失败");
    return -1;
  }
  if (x_ioctl((int)cfd, CL_PPPIOCATTCHAN, &ch) != 0 ||
      x_ioctl((int)cfd, CL_PPPIOCCONNECT, &unit) != 0) {
    sc6(CL_SYS_close, cfd, 0, 0, 0, 0, 0);
    sc6(CL_SYS_close, ufd, 0, 0, 0, 0, 0);
    cl_set_err("PPP 连接通道失败");
    return -1;
  }
  /* LCP：ConfReq（MRU 1500）→ 处理对端 ConfReq/ConfAck */
  u8 req[16];
  req[0] = 1; req[1] = 1; req[2] = 0; req[3] = 8;
  req[4] = 1; req[5] = 4; req[6] = 0x05; req[7] = 0xdc; /* MRU 1500 */
  cl_ppp_wr((int)cfd, 0xc021, req, 8);
  int lcp_ok = 0;
  u8 buf[256];
  while (!lcp_ok && cl_now_ms() < deadline) {
    u16 proto = 0;
    int left = (int)(deadline - cl_now_ms()); if (left < 200) break;
    int n = cl_ppp_rd((int)cfd, &proto, buf, sizeof(buf) - 1,
                      left > 1500 ? 1500 : left);
    if (n < 4 || proto != 0xc021) continue;
    u8 code = buf[0];
    if (code == 1) { /* ConfReq → ConfAck */
      u8 ack[256]; int al = n; if (al > 240) al = 240;
      for (int i = 0; i < al; i++) ack[i] = buf[i];
      ack[0] = 2;
      cl_ppp_wr((int)cfd, 0xc021, ack, al);
    } else if (code == 2) { /* ConfAck */
      lcp_ok = 1;
    } else if (code == 5) { /* TermReq */
      buf[0] = 6;
      cl_ppp_wr((int)cfd, 0xc021, buf, n);
      break;
    }
  }
  if (!lcp_ok) {
    sc6(CL_SYS_close, cfd, 0, 0, 0, 0, 0);
    sc6(CL_SYS_close, ufd, 0, 0, 0, 0, 0);
    cl_set_err("PPP LCP 协商失败");
    return -1;
  }
  /* IPCP：请求 IP + 两个 DNS（选项 3/129/131） */
  u8 ireq[32];
  int il = 0;
  ireq[il++] = 1; ireq[il++] = 2; ireq[il++] = 0; ireq[il++] = 0; /* len 稍后填 */
  ireq[il++] = 3; ireq[il++] = 6; ireq[il++] = 0; ireq[il++] = 0; ireq[il++] = 0; ireq[il++] = 0;
  ireq[il++] = (u8)129; ireq[il++] = 6; ireq[il++] = 0; ireq[il++] = 0; ireq[il++] = 0; ireq[il++] = 0;
  ireq[il++] = (u8)131; ireq[il++] = 6; ireq[il++] = 0; ireq[il++] = 0; ireq[il++] = 0; ireq[il++] = 0;
  ireq[2] = (u8)(il >> 8); ireq[3] = (u8)(il & 0xff);
  cl_ppp_wr((int)cfd, 0x8021, ireq, il);
  int ipcp_ok = 0;
  u32 ip = 0, d1 = 0, d2 = 0;
  while (!ipcp_ok && cl_now_ms() < deadline) {
    u16 proto = 0;
    int left = (int)(deadline - cl_now_ms()); if (left < 200) break;
    int n = cl_ppp_rd((int)cfd, &proto, buf, sizeof(buf) - 1, left > 1200 ? 1200 : left);
    if (n < 4 || proto != 0x8021) continue;
    u8 code = buf[0];
    if (code == 1) {
      u8 ack[256]; int al = n; if (al > 240) al = 240;
      for (int i = 0; i < al; i++) ack[i] = buf[i];
      ack[0] = 2;
      cl_ppp_wr((int)cfd, 0x8021, ack, al);
    } else if (code == 3) { /* ConfNak：对端给的地址 */
      int o = 4;
      while (o + 1 < n) {
        u8 t = buf[o]; u8 l = buf[o + 1];
        if (l < 2 || o + l > n) break;
        if (t == 3 && l >= 6) ip = ((u32)buf[o + 2] << 24) | (buf[o + 3] << 16) | (buf[o + 4] << 8) | buf[o + 5];
        if (t == 129 && l >= 6) d1 = ((u32)buf[o + 2] << 24) | (buf[o + 3] << 16) | (buf[o + 4] << 8) | buf[o + 5];
        if (t == 131 && l >= 6) d2 = ((u32)buf[o + 2] << 24) | (buf[o + 3] << 16) | (buf[o + 4] << 8) | buf[o + 5];
        o += l;
      }
      /* 用对端给的值重发 */
      il = 0;
      ireq[il++] = 1; ireq[il++] = 3; ireq[il++] = 0; ireq[il++] = 0;
      ireq[il++] = 3; ireq[il++] = 6;
      ireq[il++] = (u8)(ip >> 24); ireq[il++] = (u8)(ip >> 16);
      ireq[il++] = (u8)(ip >> 8); ireq[il++] = (u8)ip;
      ireq[il++] = (u8)129; ireq[il++] = 6;
      ireq[il++] = (u8)(d1 >> 24); ireq[il++] = (u8)(d1 >> 16);
      ireq[il++] = (u8)(d1 >> 8); ireq[il++] = (u8)d1;
      ireq[il++] = (u8)131; ireq[il++] = 6;
      ireq[il++] = (u8)(d2 >> 24); ireq[il++] = (u8)(d2 >> 16);
      ireq[il++] = (u8)(d2 >> 8); ireq[il++] = (u8)d2;
      ireq[2] = (u8)(il >> 8); ireq[3] = (u8)(il & 0xff);
      cl_ppp_wr((int)cfd, 0x8021, ireq, il);
    } else if (code == 2) { /* ConfAck */
      if (ip) ipcp_ok = 1;
    }
  }
  sc6(CL_SYS_close, cfd, 0, 0, 0, 0, 0);
  sc6(CL_SYS_close, ufd, 0, 0, 0, 0, 0);
  if (!ipcp_ok || !ip) {
    cl_set_err("PPP IPCP 未拿到 IP");
    return -1;
  }
  /* 配置 pppN：地址/掩码/点对点 + 默认路由（借 netdev 的 ioctl 路径） */
  {
    char ifn[16];
    int k = 0;
    const char *pre = "ppp";
    while (*pre) ifn[k++] = *pre++;
    if (unit >= 0 && unit < 10) ifn[k++] = (char)('0' + unit);
    else { ifn[k++] = '0'; }
    ifn[k] = 0;
    int s = nd_cfg_socket();
    if (s >= 0) {
      nd_set_ip(s, ifn, 0x8916 /*SIOCSIFADDR*/, ip);
      nd_set_ip(s, ifn, 0x891c /*SIOCSIFNETMASK*/, 0xffffffffu); /* /32 点对点 */
      nd_set_up(s, ifn);
      sc6(CL_SYS_close, s, 0, 0, 0, 0, 0);
      int idx = nd_ifindex(ifn);
      if (idx > 0) {
        /* 对端地址按惯例取本网段 .1 不可靠；直接默认路由走设备 */
        nd_add_route(0, 0, 0, idx, 0);
      }
    }
  }
  g_cl.ip = ip;
  g_cl.connected = 1;
  g_cl.err[0] = 0;
  dstr("[cell] ppp ip="); dnum((long)(ip >> 24) & 255); dstr("."); dnum((long)(ip >> 16) & 255);
  dstr("."); dnum((long)(ip >> 8) & 255); dstr("."); dnum((long)ip & 255); dstr("\n");
  return 0;
}

/* 拨号：ATD*99# + PPP。全程绝对截止时间，任何分段不得超卖剩余预算。 */
static int cl_ppp_dial(u64 deadline) {
  char r[128];
  int left;
  left = (int)(deadline - cl_now_ms()); if (left < 200) return -1;
  cl_at("AT+CGATT=1", r, sizeof(r), left > 2500 ? 2500 : left);
  left = (int)(deadline - cl_now_ms()); if (left < 200) return -1;
  cl_set_apn(g_cl.apn);
  left = (int)(deadline - cl_now_ms()); if (left < 200) return -1;
  if (cl_at("ATD*99***1#", r, sizeof(r), left > 3500 ? 3500 : left) != 0) {
    left = (int)(deadline - cl_now_ms()); if (left < 200) return -1;
    if (cl_at("ATD*99#", r, sizeof(r), left > 3500 ? 3500 : left) != 0) {
      cl_set_err("拨号失败（ATD*99# 无 CONNECT，检查 SIM/信号/APN）");
      return -1;
    }
  }
  left = (int)(deadline - cl_now_ms()); if (left < 200) return -1;
  return cl_ppp_up(left);
}

static int cl_bringup(u64 deadline) {
  u64 t0 = cl_now_ms();
  int left;
  left = (int)(deadline - t0); if (left < 200) return -1;
  if (cl_boot_modem(left > 4000 ? 4000 : left) != 0) {
    cl_set_err("基带 modem 未启动（缺固件或 PIL 失败，查 logdump [fwload]）");
    return -1;
  }
  /* PIL 刚踢完，modem 固件加载 + glink 起口要数秒，AT 口要多等一会 */
  left = (int)(deadline - cl_now_ms()); if (left < 200) return -1;
  if (cl_open_at(left > 8000 ? 8000 : left) != 0) {
    cl_set_err("未找到 AT 口（at_mdm0，基带未起或 glink 未就绪，查 logdump [cell]）");
    return -1;
  }
  dstr("[cell] at port open\n");
  left = (int)(deadline - cl_now_ms()); if (left < 200) return -1;
  cl_query_b(left > 2500 ? 2500 : left);
  g_cl.err[0] = 0;
  return 0;
}

static int cl_dial(void) {
  /* 总预算 22 秒绝对截止：PIL 在孙子进程里加载；worker 超时 30s 留 8s 余量 */
  u64 t0 = cl_now_ms();
  u64 deadline = t0 + 22000;
  dstr("[cell] dial start\n");
  if (!g_cl.modem_up || g_cl.at_fd < 0) {
    if (cl_bringup(deadline) != 0) return -1;
  }
  if (!g_cl.sim_ready) {
    int left = (int)(deadline - cl_now_ms()); if (left < 200) left = 200;
    char r[128];
    if (cl_at("AT+CPIN?", r, sizeof(r), left > 1000 ? 1000 : left) == 0 && cl_shas(r, "READY"))
      g_cl.sim_ready = 1;
    if (!g_cl.sim_ready) {
      cl_set_err("SIM 卡未就绪（CPIN，插卡/触点再试）");
      return -1;
    }
    dstr("[cell] sim ready\n");
  }
  int left = (int)(deadline - cl_now_ms()); if (left < 200) return -1;
  dstr("[cell] ppp dial, left=");
  dnum(left); dstr("ms\n");
  return cl_ppp_dial(deadline);
}

static void cl_disconnect(void) {
  if (g_cl.at_fd >= 0) {
    cl_at("ATH", 0, 0, 400);
  }
  g_cl.connected = 0;
}

#endif /* WEM_HOST_BUILD */

#endif /* P3_CELL_H */
