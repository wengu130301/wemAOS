/* wemAOS P3.14 设备运行时尾段（接在 p3/tail_head.inc 之后）：
 *   logdump 日志写入（与 P0 相同格式 WEMLOG1）
 *   平台钩子 hw_*：userdata 分区发现/开关机/电量/背光/时间
 *   主循环：DRM 双缓冲翻页 + 输入管道 -> 系统外壳 shell_on_input/shell_frame
 */
#define P3_SYS_lseek 62
#define P3_SYS_sync 81
#define P3_SYS_reboot 142
#define P3_SYS_fsync 82
#define P3_SYS_clock_settime 112
#define LINUX_REBOOT_CMD_RESTART 0x01234567u
#define LINUX_REBOOT_CMD_POWER_OFF 0x4321fedcu
#define LINUX_REBOOT_CMD_RESTART2 0xa1b2c3d4u
#define LINUX_REBOOT_MAGIC1 0xfee1deadu
#define LINUX_REBOOT_MAGIC2 672274793u

/*__LOGDUMP__*/

/* ================================================================== 平台钩子 */
static int p3_itoa(char *dst, long v) {
  char t[24];
  int n = 0;
  if (v < 0) v = 0;
  if (v == 0) { dst[0] = '0'; dst[1] = 0; return 1; }
  while (v > 0 && n < 20) { t[n++] = (char)('0' + (v % 10)); v /= 10; }
  int k = 0;
  while (n) dst[k++] = t[--n];
  dst[k] = 0;
  return k;
}

static int p3_low_eq(const char *a, const char *b) {
  while (*a && *b) {
    char ca = *a++, cb = *b++;
    if (ca >= 'A' && ca <= 'Z') ca += 32;
    if (cb >= 'A' && cb <= 'Z') cb += 32;
    if (ca != cb) return 0;
  }
  return *a == *b;
}

/* GPT 查找分区名（不区分大小写）：返回 1 并给出分区号/首尾 LBA */
static int p3_gpt_find(const char *disk, const char *want, int *pno, u64 *first, u64 *last) {
  u8 hdr[512];
  long fd = x_open(disk, O_RDONLY);
  if (fd < 0) return 0;
  long sec = 0;
  long n = x_pread(fd, hdr, 512, 4096);
  if (n == 512 && hdr[0] == 'E' && hdr[1] == 'F' && hdr[2] == 'I') sec = 4096;
  else {
    n = x_pread(fd, hdr, 512, 512);
    if (n == 512 && hdr[0] == 'E' && hdr[1] == 'F' && hdr[2] == 'I') sec = 512;
  }
  if (!sec) { x_close(fd); return 0; }
  u64 pe = *(u64 *)(hdr + 72);
  u32 num = *(u32 *)(hdr + 80);
  u32 esz = *(u32 *)(hdr + 84);
  if (num == 0 || num > 256 || esz < 128 || esz > 512) { x_close(fd); return 0; }
  int found = 0;
  for (u32 i = 0; i < num && !found; i++) {
    u8 e[128];
    if (x_pread(fd, e, 128, (long)(pe * (u64)sec + (u64)i * esz)) != 128) break;
    int nz = 0;
    for (int k = 0; k < 16; k++) if (e[k]) { nz = 1; break; }
    if (!nz) continue;
    char nm[40];
    int j = 0;
    for (int k = 0; k < 36; k++) {
      u16 c = *(u16 *)(e + 56 + k * 2);
      if (c == 0) break;
      nm[j++] = (char)(c & 0x7f);
    }
    nm[j] = 0;
    if (p3_low_eq(nm, want)) {
      *pno = (int)i + 1;
      if (first) *first = *(u64 *)(e + 32);
      if (last) *last = *(u64 *)(e + 40);
      found = 1;
    }
  }
  x_close(fd);
  return found;
}

/* 在 /dev/sda..f、/dev/vda..f 上找指定 GPT 分区并打开（读写），返回 fd 与路径/字节数 */
static long p3_open_part(const char *want, char *path_out, int cap, u64 *bytes_out) {
  const char *letters = "abcdef";
  for (int pi = 0; pi < 2; pi++) {
    const char *pfx = (pi == 0) ? "sd" : "vd";
    for (int i = 0; i < 6; i++) {
      char disk[20];
      int k = 0;
      const char *pre = "/dev/";
      while (*pre) disk[k++] = *pre++;
      disk[k++] = pfx[0]; disk[k++] = pfx[1]; disk[k++] = letters[i]; disk[k] = 0;
      int pno = 0;
      u64 first = 0, last = 0;
      if (!p3_gpt_find(disk, want, &pno, &first, &last)) continue;
      char p[40];
      int q = 0;
      for (int z = 0; disk[z] && q < 28; z++) p[q++] = disk[z];
      q += p3_itoa(p + q, (long)pno);
      p[q] = 0;
      long fd = x_open(p, O_RDWR);
      if (fd < 0) { dstr("open "); dstr(p); dstr(" rw FAIL r="); dnum(fd); dstr("\n"); continue; }
      long sz = sc3(P3_SYS_lseek, fd, 0, 2);
      u64 bytes = (sz > 0) ? (u64)sz : ((last >= first) ? (last - first + 1) * 512ULL : 0);
      if (bytes_out) *bytes_out = bytes;
      if (path_out && cap > 0) {
        int z = 0;
        while (p[z] && z < cap - 1) { path_out[z] = p[z]; z++; }
        path_out[z] = 0;
      }
      return fd;
    }
  }
  return -1;
}

static int hw_open_userdata(u64 *bytes_out, int *persist_out) {
  *bytes_out = 0;
  *persist_out = 0;
  u64 bytes = 0;
  char path[40];
  path[0] = 0;
  long fd = x_open("/dev/block/by-name/userdata", O_RDWR);
  if (fd >= 0) {
    int z = 0;
    const char *nm = "/dev/block/by-name/userdata";
    while (nm[z] && z < (int)sizeof(path) - 1) { path[z] = nm[z]; z++; }
    path[z] = 0;
    long sz = sc3(P3_SYS_lseek, fd, 0, 2);
    if (sz > 0) bytes = (u64)sz;
  } else {
    fd = p3_open_part("userdata", path, (int)sizeof(path), &bytes);
  }
  if (fd < 0) {
    dstr("userdata: not found\n");
    return -1;
  }
  dstr("userdata: "); dstr(path); dstr(" bytes="); dnum((long)bytes); dstr("\n");
  *bytes_out = bytes;
  *persist_out = 1;
  return (int)fd;
}

/* 背光按百分比写入（0 关闭） */
static void hw_set_brightness(int pct) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  for (unsigned i = 0; i < sizeof(BL_CANDIDATES) / sizeof(BL_CANDIDATES[0]); i++) {
    char path[160];
    int n = 0;
    const char *base = BL_CANDIDATES[i];
    while (base[n] && n < 100) { path[n] = base[n]; n++; }
    const char *suf = "/max_brightness";
    int m = n, j = 0;
    while (suf[j] && m < 150) path[m++] = suf[j++];
    path[m] = 0;
    long fd = x_open(path, O_RDONLY);
    if (fd < 0) continue;
    char buf[24];
    long r = x_read(fd, buf, sizeof(buf) - 1);
    x_close(fd);
    if (r <= 0) continue;
    int L = (int)r;
    while (L > 0 && (buf[L - 1] == '\n' || buf[L - 1] == ' ' || buf[L - 1] == '\r')) L--;
    buf[L] = 0;
    long mx = 0;
    for (int k = 0; k < L; k++) if (buf[k] >= '0' && buf[k] <= '9') mx = mx * 10 + (buf[k] - '0');
    if (mx <= 0) mx = 2047;
    long v = (long)pct * mx / 100;
    if (pct > 0 && v < 1) v = 1;
    char vb[24];
    p3_itoa(vb, v);
    m = n;
    suf = "/brightness";
    j = 0;
    while (suf[j] && m < 150) path[m++] = suf[j++];
    path[m] = 0;
    write_file_str(path, vb);
    return;
  }
}

/* 电量 / 充电状态读取：见 p3/battery.h（多节点名直读 + 扫 power_supply 目录 + uevent 兜底） */
#include "battery.h"

static u64 hw_epoch(void) {
  struct timespec64 ts;
  ts.sec = 0;
  ts.nsec = 0;
  sc6(SYS_clock_gettime, 0 /* CLOCK_REALTIME */, (long)&ts, 0, 0, 0, 0);
  return (u64)ts.sec;
}
/* 设置内核系统时间（init 为 root，clock_settime 全局生效） */
static int hw_set_epoch(i64 epoch) {
  if (epoch <= 1700000000LL) return -1;
  struct timespec64 ts;
  ts.sec = epoch;
  ts.nsec = 0;
  long r = sc6(P3_SYS_clock_settime, 0 /* CLOCK_REALTIME */, (long)&ts, 0, 0, 0, 0);
  if (r < 0) { dstr("hw_set_epoch fail r="); dnum(r); dstr("\n"); return -1; }
  return 0;
}

/* ------------------------------------------------------------ P3.6 工作子进程与联网基础设施
 * 进程隔离：设备相关重活（NCM/DHCP/NTP、TLS/HTTP/HTML 提取）都在 fork 出的子进程里跑，
 * 结果写 /tmp 文件（tmp+rename 原子替换）；PID 1 只读文件。
 * 子进程即使段错误/被信号杀死，也只显示一条错误；init 不会退出，因此不会触发
 * 「Attempted to kill init」内核 panic → 5 秒后重启（真机“莫名其妙重启”的根因类别）。
 *
 * P3.6 关键变化：**不再在开机后台自动联网**。P3.3/P3.4 开机后自动建 USB NCM gadget 并
 * 抢绑 UDC，与内核 dwc3/PD/extcon 初始化竞争（或误绑另一个 UDC 控制器）可能触发内核
 * oops → panic → 5 秒重启，现象就是“莫名其妙重启”且来不及进 Recovery。现在只有用户
 * 明确操作（设置「立即对时」、浏览器打开网页）才在子进程里按需联网，开机路径完全不碰 USB。 */
#include "net/netdev.h"

#define NET_STATE_PATH "/tmp/wem_net_state"
#define NET_STATE_TMP  "/tmp/wem_net_state.tmp"
#define P3_SYS_kill        129
#define P3_SYS_renameat     38
#define P3_SYS_unlinkat     35
#define P3_SYS_rt_sigaction 134

static int net_state_append(char *b, int n, int cap, const char *key, const char *val) {
  if (!key) key = "";
  if (!val) val = "";
  while (*key && n < cap - 1) b[n++] = *key++;
  while (*val && n < cap - 1) b[n++] = *val++;
  if (n < cap - 1) b[n++] = '\n';
  return n;
}
static int net_state_append_int(char *b, int n, int cap, const char *key, long v) {
  char t[24]; p3_itoa(t, v);
  return net_state_append(b, n, cap, key, t);
}
static void net_state_write(int stage, int net_ok, const nc_NetLink *ln, i64 ntp, const char *srv, const char *err) {
  char b[512];
  int n = 0;
  n = net_state_append_int(b, n, (int)sizeof(b), "stage=", stage);
  n = net_state_append_int(b, n, (int)sizeof(b), "net=", net_ok);
  if (ln && ln->iface[0]) {
    n = net_state_append(b, n, (int)sizeof(b), "iface=", ln->iface);
    char ip[24]; n_ip_str(ln->ip, ip);
    n = net_state_append(b, n, (int)sizeof(b), "ip=", ip);
    char gw[24]; gw[0] = 0; if (ln->gw) n_ip_str(ln->gw, gw);
    n = net_state_append(b, n, (int)sizeof(b), "gw=", gw);
    char d1[24] = "", d2[24] = "";
    if (ln->dns1) n_ip_str(ln->dns1, d1);
    if (ln->dns2) n_ip_str(ln->dns2, d2);
    n = net_state_append(b, n, (int)sizeof(b), "dns1=", d1);
    n = net_state_append(b, n, (int)sizeof(b), "dns2=", d2);
  }
  if (ntp > 0) n = net_state_append_int(b, n, (int)sizeof(b), "ntp=", (long)ntp);
  if (srv && srv[0]) n = net_state_append(b, n, (int)sizeof(b), "server=", srv);
  if (err) n = net_state_append(b, n, (int)sizeof(b), "err=", err);
  long fd = sc6(SYS_openat, AT_FDCWD, (long)NET_STATE_TMP, O_WRONLY | O_CREAT | O_CLOEXEC | 01000 /*O_TRUNC*/, 0644, 0, 0);
  if (fd >= 0) {
    sc6(SYS_write, fd, (long)b, (long)n, 0, 0, 0);
    sc6(P3_SYS_fsync, fd, 0, 0, 0, 0, 0);
    sc6(SYS_close, fd, 0, 0, 0, 0, 0);
    /* 原子替换：主进程要么读到完整的旧状态、要么读到完整的新状态，不会看到半写文件 */
    sc6(P3_SYS_renameat, AT_FDCWD, (long)NET_STATE_TMP, AT_FDCWD, (long)NET_STATE_PATH, 0, 0);
  }
  for (int i = 0; i < n; i++) if (b[i] == '\n') b[i] = ' ';
  dstr("netstate: "); dstr(b); dstr("\n");
}
static int hw_read_state(char *buf, int cap) {
  long fd = sc6(SYS_openat, AT_FDCWD, (long)NET_STATE_PATH, O_RDONLY | O_CLOEXEC, 0, 0, 0);
  if (fd < 0) return -1;
  long r = sc6(SYS_read, fd, (long)buf, cap - 1, 0, 0, 0);
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  if (r <= 0) return -1;
  buf[r] = 0;
  return (int)r;
}
static i64 hw_ntp_now(char *server, int cap) {
  if (server && cap > 0) server[0] = 0;
  return net_ntp_sync(g_ntp_servers, SH_NTP_NSRV, server, cap, 1500);
}
static int string_copy_local(char *d, const char *s, int cap) {
  int i = 0;
  while (s && s[i] && i < cap - 1) { d[i] = s[i]; i++; }
  d[i] = 0;
  return i;
}
static int hw_net_down(void) {
  int r = netdev_shutdown();
  g_net_ok = 0;
  g_net_stage = 0;
  g_net_err[0] = 0;
  g_net_iface[0] = 0;
  g_net_ip[0] = 0;
  g_net_dns1 = 0;
  g_net_dns2 = 0;
  net_set_dns(0, 0);
  net_state_write(0, 0, 0, 0, "", "");
  dstr("netdown: usb gadget unbound r="); dnum(r); dstr("\n");
  return r;
}

/* 按需联网（仅在用户明确操作时、在工作子进程里调用；开机不执行）：
 * 建 USB NCM → DHCP → 配置路由/DNS → NTP 对时 → 原子写状态文件（含 ntp=，父进程据此校时）。 */
static int hw_net_retry(void) {
  nc_NetLink ln;
  int r = netdev_bringup(&ln);
  if (r != 0) {
    const char *em = r == -7 ? "UDC 已被 wsc 占用，请先停止 wsc 再开 USB 联网"
                   : r == -2 ? "未找到 USB 网络控制器"
                   : r == -3 ? "USB 网卡未出现"
                   : r == -5 ? "DHCP 未获取到地址"
                   : r == -6 ? "未检测到 USB 数据连接（请用数据线连接电脑并开启网络共享）"
                   : "网络不可用";
    string_copy_local(g_net_err, em, (int)sizeof(g_net_err));
    net_state_write(2, 0, 0, 0, "", g_net_err);
    return r;
  }
  net_set_dns(ln.dns1 ? ln.dns1 : ln.dns2, ln.dns2 && ln.dns2 != ln.dns1 ? ln.dns2 : 0);
  g_net_dns1 = ln.dns1; g_net_dns2 = ln.dns2;
  g_net_ok = 1; g_net_err[0] = 0;
  string_copy_local(g_net_iface, ln.iface, (int)sizeof(g_net_iface));
  n_ip_str(ln.ip, g_net_ip);
  /* 顺手做一次 NTP 并把 ntp= 写进状态：首次联网即自动校时（浏览器/对时都受益） */
  char srv[64];
  srv[0] = 0;
  i64 ep = net_ntp_sync(g_ntp_servers, SH_NTP_NSRV, srv, sizeof(srv), 1500);
  if (ep > 0) net_state_write(3, 1, &ln, ep, srv, "");
  else net_state_write(2, 1, &ln, 0, "", "");
  return 0;
}

/* ------------------------------------------------------------ 工作子进程（fork + 256KB 独立栈） */
static u8 g_worker_stack[256 * 1024] __attribute__((aligned(16)));

/* 子进程诊断落盘。fork 是独立地址空间，子进程 dbg 副本里的 nd:/cell: 日志
 * 随退出丢失。子进程退出前把新增的 dbg 增量追加写 /tmp/wem_dbg_worker，
 * 父进程 flush_debug_to_logdump 时并入（见 splash 注入块）。 */
static void (*g_worker_fn)(void);
static void proc_child_entry(void) {
  u32 mark = dbg_len;
  if (g_worker_fn) g_worker_fn();
  if (dbg_len > mark) {
    long fd = sc6(SYS_openat, AT_FDCWD, (long)"/tmp/wem_dbg_worker",
                  O_WRONLY | O_CREAT | 02000 /*O_APPEND*/ | O_CLOEXEC, 0644, 0, 0);
    if (fd >= 0) {
      sc6(SYS_write, fd, (long)(dbg + mark), (long)(dbg_len - mark), 0, 0, 0);
      sc6(SYS_close, fd, 0, 0, 0, 0, 0);
    }
  }
}

static long proc_spawn(void (*fn)(void)) {
  g_worker_fn = fn;
  unsigned long sp = (unsigned long)(g_worker_stack + sizeof(g_worker_stack));
  sp &= ~15UL;
  register long x0 __asm__("x0") = 17; /* SIGCHLD：fork 语义（独立地址空间） */
  register long x1 __asm__("x1") = (long)sp;
  register long x2 __asm__("x2") = (long)proc_child_entry;
  register long x8 __asm__("x8") = SYS_clone;
  __asm__ __volatile__(
      "svc #0\n"
      "cbnz x0, 1f\n"
      "blr x2\n"            /* 子进程：执行 worker，返回后 exit(0) */
      "mov x8, #93\n"
      "mov x0, #0\n"
      "svc #0\n"
      "1:\n"
      : "+r"(x0)
      : "r"(x1), "r"(x2), "r"(x8)
      : "memory", "cc");
  return x0;
}
static int proc_reap(long pid, int *status_out) {
  if (pid <= 0) return 1;
  int st = 0;
  long r = sc6(SYS_wait4, pid, (long)&st, 1 /*WNOHANG*/, 0, 0, 0);
  if (r == pid) { if (status_out) *status_out = st; return 1; }
  return 0;
}
static void proc_kill(long pid) {
  if (pid > 0) sc6(P3_SYS_kill, pid, 9 /*SIGKILL*/, 0, 0, 0, 0);
}
static u64 hw_mono_ms(void) { return time_ms(); }
static void hw_sleep_ms(int ms) { if (ms > 0) sleep_ms(ms); }

static int p3_tmp_path(char *out, int cap, const char *name, const char *suffix) {
  const char *pre = "/tmp/";
  int n = 0;
  while (*pre && n < cap - 1) out[n++] = *pre++;
  while (*name && n < cap - 1) out[n++] = *name++;
  while (suffix && *suffix && n < cap - 1) out[n++] = *suffix++;
  out[n] = 0;
  return n;
}
/* 原子写 /tmp/<name>：先写 <name>.tmp，fsync 后 rename 覆盖 */
static int hw_tmp_write_atomic(const char *name, const void *buf, int len) {
  char tmp[96], dst[96];
  if (!name || !name[0] || len < 0 || len > 200000) return -1;
  p3_tmp_path(tmp, (int)sizeof(tmp), name, ".tmp");
  p3_tmp_path(dst, (int)sizeof(dst), name, "");
  long fd = sc6(SYS_openat, AT_FDCWD, (long)tmp, O_WRONLY | O_CREAT | O_CLOEXEC | 01000, 0644, 0, 0);
  if (fd < 0) return -1;
  const char *p = (const char *)buf;
  int done = 0;
  while (done < len) {
    long w = sc6(SYS_write, fd, (long)(p + done), (long)(len - done), 0, 0, 0);
    if (w <= 0) { sc6(SYS_close, fd, 0, 0, 0, 0, 0); return -1; }
    done += (int)w;
  }
  sc6(P3_SYS_fsync, fd, 0, 0, 0, 0, 0);
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  long rn = sc6(P3_SYS_renameat, AT_FDCWD, (long)tmp, AT_FDCWD, (long)dst, 0, 0);
  return rn == 0 ? 0 : -1;
}
static int hw_tmp_read(const char *name, void *buf, int cap) {
  char dst[96];
  if (!name || !name[0] || cap <= 1) return -1;
  p3_tmp_path(dst, (int)sizeof(dst), name, "");
  long fd = sc6(SYS_openat, AT_FDCWD, (long)dst, O_RDONLY | O_CLOEXEC, 0, 0, 0);
  if (fd < 0) return -1;
  long r = sc6(SYS_read, fd, (long)buf, (long)(cap - 1), 0, 0, 0);
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  if (r <= 0) return -1;
  ((char *)buf)[r] = 0;
  return (int)r;
}
static void hw_tmp_remove(const char *name) {
  char dst[96];
  if (!name || !name[0]) return;
  p3_tmp_path(dst, (int)sizeof(dst), name, "");
  sc6(P3_SYS_unlinkat, AT_FDCWD, (long)dst, 0, 0, 0, 0);
}

/* 没有开机后台联网进程。联网只在工作子进程里按需执行（sys.ntp_sync / sys.web_get）。 */

static int hw_power_off(void) {
  sc1(P3_SYS_sync, 0);
  long r = sc4(P3_SYS_reboot, (long)LINUX_REBOOT_MAGIC1, (long)LINUX_REBOOT_MAGIC2,
               (long)LINUX_REBOOT_CMD_POWER_OFF, 0);
  return (r == 0) ? 0 : -1;
}
/* 写 Android misc 分区的 bootloader_message（BCB）：command 位于偏移 0，recovery 位于偏移 64。
 * 引导程序（ABL）看到 "boot-recovery" 会在下次启动直接进 recovery 分区（橙狐）。 */
static int hw_misc_set_bcb(const char *command, const char *recovery) {
  long fd = x_open("/dev/block/by-name/misc", O_RDWR);
  char path[40];
  path[0] = 0;
  if (fd < 0) {
    u64 bytes = 0;
    fd = p3_open_part("misc", path, (int)sizeof(path), &bytes);
  }
  if (fd < 0) { dstr("misc: not found\n"); return -1; }
  u8 b[2048];
  for (int i = 0; i < (int)sizeof(b); i++) b[i] = 0;
  if (command) {
    int k = 0;
    while (command[k] && k < 31) { b[k] = (u8)command[k]; k++; }
  }
  if (recovery) {
    int k = 0;
    while (recovery[k] && k < 767) { b[64 + k] = (u8)recovery[k]; k++; }
  }
  sc3(P3_SYS_lseek, fd, 0, 0);
  long wr = x_write(fd, b, (long)sizeof(b));
  sc1(P3_SYS_fsync, fd);
  x_close(fd);
  dstr("misc bcb cmd="); dstr(command ? command : "-"); dstr(" wr="); dnum(wr); dstr("\n");
  if (wr != (long)sizeof(b)) return -1;
  /* 回读校验 BCB 前 32 字节，确保引导程序真的能看到 boot-recovery / boot-fastboot */
  {
    long fd2 = x_open("/dev/block/by-name/misc", O_RDONLY);
    if (fd2 < 0) {
      u64 bytes2 = 0;
      fd2 = p3_open_part("misc", path, (int)sizeof(path), &bytes2);
    }
    if (fd2 >= 0) {
      u8 chk[32];
      for (int i = 0; i < 32; i++) chk[i] = 0;
      long rr = x_pread(fd2, chk, 32, 0);
      x_close(fd2);
      int match = (rr == 32);
      for (int i = 0; match && i < 32; i++) if (chk[i] != b[i]) match = 0;
      dstr("misc bcb verify="); dstr(match ? "ok\n" : "MISMATCH\n");
      if (!match) return -1;
    }
  }
  return 0;
}

static int hw_reboot_cmd(u32 cmd, const char *arg) {
  sc1(P3_SYS_sync, 0);
  long r = sc4(P3_SYS_reboot, (long)LINUX_REBOOT_MAGIC1, (long)LINUX_REBOOT_MAGIC2,
               (long)cmd, (long)(arg ? arg : ""));
  return (r == 0) ? 0 : -1;
}

static int hw_reboot(void) { return hw_reboot_cmd(LINUX_REBOOT_CMD_RESTART, 0); }

/* 重启到 Recovery（兼容两种引导方式：写 misc BCB boot-recovery + 重启原因 recovery） */
static int hw_reboot_recovery(void) {
  hw_misc_set_bcb("boot-recovery", "recovery\n");
  sc1(P3_SYS_sync, 0);
  long r = sc4(P3_SYS_reboot, (long)LINUX_REBOOT_MAGIC1, (long)LINUX_REBOOT_MAGIC2,
               (long)LINUX_REBOOT_CMD_RESTART2, (long)"recovery");
  if (r != 0) r = sc4(P3_SYS_reboot, (long)LINUX_REBOOT_MAGIC1, (long)LINUX_REBOOT_MAGIC2,
                      (long)LINUX_REBOOT_CMD_RESTART, 0);
  if (r != 0) hw_misc_set_bcb("", "");   /* 没重启成就清掉 BCB，避免下次误进 recovery */
  return (r == 0) ? 0 : -1;
}

/* 重启到 Fastboot：misc BCB boot-fastboot + 重启原因 bootloader */
static int hw_reboot_fastboot(void) {
  hw_misc_set_bcb("boot-fastboot", 0);
  sc1(P3_SYS_sync, 0);
  long r = sc4(P3_SYS_reboot, (long)LINUX_REBOOT_MAGIC1, (long)LINUX_REBOOT_MAGIC2,
               (long)LINUX_REBOOT_CMD_RESTART2, (long)"bootloader");
  if (r != 0) r = sc4(P3_SYS_reboot, (long)LINUX_REBOOT_MAGIC1, (long)LINUX_REBOOT_MAGIC2,
                      (long)LINUX_REBOOT_CMD_RESTART, 0);
  if (r != 0) hw_misc_set_bcb("", "");
  return (r == 0) ? 0 : -1;
}
static void hw_persist_log(void) {
  flush_debug_to_logdump();
}

/* ================================================================== 主循环 */
static u32 g_in_log_n;
static u32 g_in_key_n;
static u64 g_last_key_ms;

static void p3_drain_input(u64 now) {
  if (g_pipe_r < 0) return;
  for (;;) {
    struct p1_msg m;
    long n = x_read(g_pipe_r, &m, sizeof(m));
    if (n != (long)sizeof(m)) break;
    if (m.kind == 1) {
      if (g_in_log_n < 48) { g_in_log_n++; dstr("in down "); dnum(m.x); dstr(","); dnum(m.y); dstr("\n"); }
      shell_on_input(now, 1, 0, m.x, m.y);
    } else if (m.kind == 2) {
      shell_on_input(now, 2, 0, m.x, m.y);
    } else if (m.kind == 3) {
      shell_on_input(now, 3, 0, m.x, m.y);
    } else if (m.kind == 4 || m.kind == 5) {
      if (m.kind == 4 && now - g_last_key_ms > 50) {
        g_last_key_ms = now;
        if (g_in_key_n < 64) { g_in_key_n++; dstr("in key code="); dnum((long)m.code); dstr("\n"); }
      }
      shell_on_input(now, (int)m.kind, (int)m.code, 0, 0);
    }
  }
}

static void p3_trim_log(void) {
  if (dbg_len < 60 * 1024) return;
  u32 keep = dbg_len - 24 * 1024;
  while (keep < dbg_len && dbg[keep] != '\n') keep++;
  if (keep < dbg_len) keep++;
  const char *mark = "---- log trimmed (recent tail kept) ----\n";
  u32 ml = 0;
  while (mark[ml]) ml++;
  u32 n = dbg_len - keep;
  if (n + ml >= sizeof(dbg)) n = sizeof(dbg) - ml - 1;
  for (u32 i = 0; i < n; i++) dbg[ml + i] = dbg[keep + i];
  memcpy(dbg, mark, ml);
  dbg_len = n + ml;
}

static void p3_idle_forever(void) {
  for (;;) {
    p3_trim_log();
    p3_drain_input(time_ms());
    sleep_ms(50);
  }
}

/* ------------------------------------------------------------ P3.6 上一次启动的内核崩溃日志捕获
 * 内核 panic/oops（含 PID 1 被杀的 "Attempted to kill init"）会写进 ramoops/pstore，
 * dmesg-ramoops 记录会一直保留到下一次 oops——开机先把 /sys/fs/pstore 全部读进日志缓冲
 * 并立即 flush 到 logdump，真机再“莫名其妙重启”时，下一次开机的 logdump 里就带着
 * 上一次的内核回溯，无需任何额外操作就能定位。 */
struct p3_de64 {
  u64 ino;
  i64 off;
  u16 reclen;
  u8 type;
  char name[];
} __attribute__((packed));

static void p3_pstore_sanitize(const char *b, int n, int maxn) {
  if (n > maxn) n = maxn;
  for (int i = 0; i < n && dbg_len < sizeof(dbg) - 32; i++) {
    char c = b[i];
    if (c == '\n' || c == '\t') dbg[dbg_len++] = c;
    else if ((u8)c >= 32 && (u8)c < 127) dbg[dbg_len++] = c;
    else if ((u8)c >= 0x80) dbg[dbg_len++] = c; /* UTF-8 中文日志直接保留 */
    else dbg[dbg_len++] = '.';
  }
  if (dbg_len > 0 && dbg[dbg_len - 1] != '\n') dbg[dbg_len++] = '\n';
}
static void p3_pstore_dump(void) {
  static char names[1024];
  static char fbuf[8192];
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/sys/fs", 0755, 0, 0, 0);
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/sys/fs/pstore", 0755, 0, 0, 0);
  long mr = sc6(SYS_mount, (long)"pstore", (long)"/sys/fs/pstore", (long)"pstore", 0, 0, 0);
  dstr("pstore mount r="); dnum(mr); dstr("\n");
  /* 带 O_DIRECTORY 打开 sysfs 目录在本机一律 EINVAL，内核 panic/oops 记录会抓不到。
   * 逐个 flag 组合重试，并把 getdents64 的 errno 也记下来
   * （open 成功但 getdents 失败同样会导致「空目录」）。 */
  long dfd = -22;
  {
    static const long pfl[3] = {
      (long)(O_RDONLY | O_CLOEXEC | 00200000),
      (long)(O_RDONLY | O_CLOEXEC),
      (long)(O_RDONLY)
    };
    for (int i = 0; i < 3 && dfd < 0; i++) {
      dfd = sc6(SYS_openat, AT_FDCWD, (long)"/sys/fs/pstore", pfl[i], 0, 0, 0);
      dstr("pstore open dir flags#"); dnum(i); dstr(" r="); dnum(dfd); dstr("\n");
    }
  }
  if (dfd < 0) { dstr("pstore open dir FAILED (all flag combos)\n"); return; }
  int files = 0;
  for (;;) {
    long n = sc6(SYS_getdents64, dfd, (long)names, (long)sizeof(names), 0, 0, 0);
    if (n < 0) { dstr("pstore getdents64 errno="); dnum(-n); dstr("\n"); break; }
    if (n == 0) break;
    long off = 0;
    while (off < n && files < 8 && dbg_len < sizeof(dbg) - 2048) {
      struct p3_de64 *de = (struct p3_de64 *)(names + off);
      if (de->reclen < 20) break;
      const char *nm = de->name;
      if (!(nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0)))) {
        char path[160];
        int k = 0;
        const char *pre = "/sys/fs/pstore/";
        while (*pre && k < 150) path[k++] = *pre++;
        for (int i = 0; nm[i] && k < 156; i++) path[k++] = nm[i];
        path[k] = 0;
        long fd = sc6(SYS_openat, AT_FDCWD, (long)path, O_RDONLY | O_CLOEXEC, 0, 0, 0);
        dstr("== pstore "); dstr(nm); dstr(" ");
        if (fd < 0) { dstr("open r="); dnum(fd); dstr("\n"); }
        else {
          long r = sc6(SYS_read, fd, (long)fbuf, (long)(sizeof(fbuf) - 1), 0, 0, 0);
          sc6(SYS_close, fd, 0, 0, 0, 0, 0);
          dstr("len="); dnum(r); dstr("\n");
          if (r > 0) p3_pstore_sanitize(fbuf, (int)r, (int)(sizeof(fbuf) - 1));
        }
        files++;
      }
      off += de->reclen;
    }
    if (files >= 8) break;
  }
  sc6(SYS_close, dfd, 0, 0, 0, 0, 0);
  if (!files) dstr("pstore: (empty — 上一次启动无内核 oops 记录)\n");
  dstr("== pstore done files="); dnum(files); dstr("\n");
}

/* ---- 给 wsc 的 PSTORE 命令：读取当前 pstore / last_kmsg（不写入 dbg，避免被开机日志冲掉） ---- */
static int p3_has_sub(const char *s, const char *sub) {
  for (int i = 0; s[i]; i++) {
    int j = 0;
    while (sub[j] && s[i + j] == sub[j]) j++;
    if (!sub[j]) return 1;
  }
  return 0;
}
static int p3_pstore_rank(const char *nm) {
  if (p3_has_sub(nm, "dmesg")) return 0;
  if (p3_has_sub(nm, "console")) return 1;
  return 2;
}
/* 流式读取并保留最后 maxw 字节（pstore 文件不支持 lseek，panic 栈在文件末尾） */
static int p3_tail_read_fd(long fd, char *win, int maxw, char *rbuf, int rbsz) {
  int wl = 0;
  for (;;) {
    long r = sc6(SYS_read, fd, (long)rbuf, (long)rbsz, 0, 0, 0);
    if (r <= 0) break;
    int rn = (int)r;
    if (rn >= maxw) {
      for (int x = 0; x < maxw; x++) win[x] = rbuf[rn - maxw + x];
      wl = maxw;
    } else {
      int drop = wl + rn - maxw;
      if (drop > 0) {
        for (int x = drop; x < wl; x++) win[x - drop] = win[x];
        wl -= drop;
      }
      for (int x = 0; x < rn; x++) win[wl + x] = rbuf[x];
      wl += rn;
    }
  }
  return wl;
}
static int hw_pstore_read(char *out, int cap) {
  if (cap < 128) return 0;
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/sys/fs", 0755, 0, 0, 0);
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/sys/fs/pstore", 0755, 0, 0, 0);
  sc6(SYS_mount, (long)"pstore", (long)"/sys/fs/pstore", (long)"pstore", 0, 0, 0);
  long dfd = -1;
  {
    static const long pfl[3] = {
      (long)(O_RDONLY | O_CLOEXEC | 00200000),
      (long)(O_RDONLY | O_CLOEXEC),
      (long)(O_RDONLY)
    };
    for (int i = 0; i < 3 && dfd < 0; i++)
      dfd = sc6(SYS_openat, AT_FDCWD, (long)"/sys/fs/pstore", pfl[i], 0, 0, 0);
  }
  if (dfd < 0) return 0;
  static char names[1024];
  static char fn[8][48];
  int nf = 0;
  for (;;) {
    long n = sc6(SYS_getdents64, dfd, (long)names, (long)sizeof(names), 0, 0, 0);
    if (n <= 0) break;
    long off = 0;
    while (off < n && nf < 8) {
      struct p3_de64 *de = (struct p3_de64 *)(names + off);
      if (de->reclen < 20) break;
      const char *nm = de->name;
      if (!(nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0)))) {
        int k = 0;
        while (nm[k] && k < 47) { fn[nf][k] = nm[k]; k++; }
        fn[nf][k] = 0;
        nf++;
      }
      off += de->reclen;
    }
    if (nf >= 8) break;
  }
  sc6(SYS_close, dfd, 0, 0, 0, 0, 0);
  static char win[8192];
  static char rbuf[4096];
  int outn = 0;
  for (int pass = 0; pass < 3 && outn < cap - 64; pass++) {
    for (int i = 0; i < nf && outn < cap - 64; i++) {
      if (p3_pstore_rank(fn[i]) != pass) continue;
      char path[96];
      int k = 0;
      const char *pre = "/sys/fs/pstore/";
      while (*pre && k < 80) path[k++] = *pre++;
      for (int j = 0; fn[i][j] && k < 94; j++) path[k++] = fn[i][j];
      path[k] = 0;
      long fd = sc6(SYS_openat, AT_FDCWD, (long)path, O_RDONLY | O_CLOEXEC, 0, 0, 0);
      if (fd < 0) continue;
      int remain = cap - outn - 32;
      int maxw = remain > 4096 ? remain / 2 : remain;
      if (maxw > (int)sizeof(win)) maxw = (int)sizeof(win);
      if (maxw < 256) { sc6(SYS_close, fd, 0, 0, 0, 0, 0); continue; }
      int wl = p3_tail_read_fd(fd, win, maxw, rbuf, (int)sizeof(rbuf));
      sc6(SYS_close, fd, 0, 0, 0, 0, 0);
      if (wl <= 0) continue;
      out[outn++] = '\n'; out[outn++] = '='; out[outn++] = '='; out[outn++] = ' ';
      for (int j = 0; fn[i][j] && outn < cap - 2; j++) out[outn++] = fn[i][j];
      out[outn++] = ' '; out[outn++] = '='; out[outn++] = '='; out[outn++] = '\n';
      for (int j = 0; j < wl && outn < cap - 2; j++) {
        char c = win[j];
        if (c == '\n' || c == '\t') out[outn++] = c;
        else if ((u8)c >= 32) out[outn++] = c;
        else out[outn++] = '.';
      }
      if (outn > 0 && out[outn - 1] != '\n' && outn < cap - 1) out[outn++] = '\n';
    }
  }
  if (outn == 0) {
    /* 备选：旧 Android 内核的 /proc/last_kmsg */
    long fd = sc6(SYS_openat, AT_FDCWD, (long)"/proc/last_kmsg", O_RDONLY | O_CLOEXEC, 0, 0, 0);
    if (fd >= 0) {
      int maxw = cap - 32;
      if (maxw > (int)sizeof(win)) maxw = (int)sizeof(win);
      int wl = p3_tail_read_fd(fd, win, maxw, rbuf, (int)sizeof(rbuf));
      sc6(SYS_close, fd, 0, 0, 0, 0, 0);
      if (wl > 0) {
        const char *h = "== last_kmsg ==\n";
        while (*h && outn < cap - 2) out[outn++] = *h++;
        for (int j = 0; j < wl && outn < cap - 2; j++) {
          char c = win[j];
          if (c == '\n' || c == '\t') out[outn++] = c;
          else if ((u8)c >= 32) out[outn++] = c;
          else out[outn++] = '.';
        }
      }
    }
  }
  if (outn > 0) out[outn] = 0;
  return outn;
}

/* 开机动画（DRM 双缓冲自绘；头文件定义 bootanim_draw / BOOTANIM_MS） */
#include "bootanim.h"

static void p3_bootanim_play(const char *led) {
  (void)led;
  u64 t0 = time_ms();
  u32 seq = 0;
  int buf = 0;
  int flips = 0;
  int first_ok = 0;
  for (;;) {
    u64 t = time_ms() - t0;
    if (t >= (u64)BOOTANIM_MS) break;
    cv_set_target(g_fb_mem[buf], (int)g_w, (int)g_h, (int)g_pitch_px);
    bootanim_draw((u32)t);
    __asm__ __volatile__("dsb sy" ::: "memory");
    if (flips == 0) {
      /* 第一帧：CRTC 还没设过，直接 SETCRTC 上屏 */
      long sr = drm_setcrtc(buf);
      first_ok = (sr == 0);
      if (sr != 0) sleep_ms(8);
    } else {
      seq++;
      long fr = drm_page_flip(buf, seq);
      int ok = 0;
      if (fr == 0) { if (drm_wait_flip(seq, 180) == 0) ok = 1; }
      if (!ok) { drm_setcrtc(buf); sleep_ms(8); }
    }
    buf ^= 1;
    flips++;
  }
  dstr("bootanim done flips="); dnum(flips);
  dstr(" ms="); dnum((long)(time_ms() - t0));
  dstr(" first_setcrtc="); dnum(first_ok ? 0 : -1); dstr("\n");
}

#ifdef P3_STAGE_DRM
/* P3.3 阶段镜像 2（-DP3_STAGE_DRM）：只验证 P3 init 本体 + DRM 双缓冲翻页 + 背光，
 * 不进外壳、不打开 userdata/WEMFS。屏幕显示「DRM 阶段」状态页。 */
static void p3_s1_clock(char *out) {
  u64 e = hw_epoch() + 8 * 3600;
  int s = (int)(e % 86400);
  int h = s / 3600, m = (s / 60) % 60, sec = s % 60;
  int n = 0;
  out[n++] = (char)('0' + h / 10); out[n++] = (char)('0' + h % 10); out[n++] = ':';
  out[n++] = (char)('0' + m / 10); out[n++] = (char)('0' + m % 10); out[n++] = ':';
  out[n++] = (char)('0' + sec / 10); out[n++] = (char)('0' + sec % 10);
  out[n] = 0;
}
static void p3_s1_draw(int frame) {
  cv_clear(0xFF0B0C10);
  cv_rect(0, 0, 1080, 8, 0xFFE1552A);
  cv_text(96, 120, "wemAOS", 6, 16, 0xFF8F8A80);
  cv_text_big(96, 300, "P3.14", 4, 5, 0xFFF3EFE4);
  cv_text(96, 640, "DRM 阶段镜像", 18, 32, 0xFFE1552A);
  cv_text(96, 760, "显示、双缓冲翻页、背光已就绪。", 21, 16, 0xFFD8D2C6);
  cv_text(96, 816, "本镜像不打开数据区、不启动应用外壳。", 17, 16, 0xFF8F8A80);
  cv_text(96, 890, "看到本页说明：P3 init 本体 + DRM 正常，", 17, 16, 0xFF8F8A80);
  cv_text(96, 940, "问题在后面的外壳 / 数据区阶段。", 15, 16, 0xFF8F8A80);

  char tb[16];
  p3_s1_clock(tb);
  cv_text(96, 1090, "当前时间", 4, 16, 0xFF8F8A80);
  cv_text(280, 1070, tb, 8, 32, 0xFFF3EFE4);
  char nb[24];
  int nn = p3_itoa(nb, frame);
  cv_text(96, 1180, "已翻帧数", 4, 16, 0xFF8F8A80);
  cv_text(280, 1160, nb, (u32)nn, 32, 0xFF3FB6A8);

  int pct = -1, chg = 0;
  hw_battery(&pct, &chg);
  cv_text(96, 1270, "电量读数", 4, 16, 0xFF8F8A80);
  char pb[24];
  p3_itoa(pb, pct);
  int pn = 0;
  while (pb[pn]) pn++;
  if (pct >= 0) { pb[pn++] = '%'; pb[pn] = 0; }
  cv_text(280, 1250, pb, (u32)pn, 32, chg ? 0xFF3FB6A8 : 0xFFF3EFE4);

  cv_text(96, 1410, "wemAOS P3.14 · stage 2 (DRM only) · 1080x2160", 42, 16, 0xFF4A4E57);
}
static void p3_stage1_run(const char *led) {
  backlight_on();
  hw_set_brightness(80);
  led_steady(led, "255");
  dstr("stage1(drm) running\n");
  flush_debug_to_logdump();
  int buf = 0;
  u32 seq = 0;
  int flips = 0;
  u64 fsum = 0;
  for (;;) {
    u64 t0 = time_ms();
    cv_set_target(g_fb_mem[buf], (int)g_w, (int)g_h, (int)g_pitch_px);
    p3_s1_draw(flips);
    __asm__ __volatile__("dsb sy" ::: "memory");
    seq++;
    long fr = drm_page_flip(buf, seq);
    int ok = 0;
    if (fr == 0) { if (drm_wait_flip(seq, 180) == 0) ok = 1; }
    if (!ok) { drm_setcrtc(buf); sleep_ms(8); }
    if (flips == 0) { dstr("stage1 first flip "); dstr(ok ? "ok\n" : "fallback\n"); }
    buf ^= 1;
    flips++;
    fsum += time_ms() - t0;
    if (flips == 60 || (flips > 60 && flips % 600 == 0)) {
      dstr("stage1 flips="); dnum(flips);
      dstr(" frame_avg_x100="); dnum((long)(fsum * 100ULL / (u64)flips)); dstr("\n");
      flush_debug_to_logdump();
    }
    sleep_ms(8);
  }
}
#endif

static void p3_main(void) {
  /* PID 1 防误杀：忽略 SIGPIPE（默认动作是终止进程；init 一死内核就 panic → 5 秒后重启）。 */
  {
    u64 sa[4];
    sa[0] = 1; /* SIG_IGN */
    sa[1] = 0; sa[2] = 0; sa[3] = 0;
    long rp = sc6(P3_SYS_rt_sigaction, 13 /* SIGPIPE */, (long)sa, 0, 8, 0, 0);
    long rh = sc6(P3_SYS_rt_sigaction, 1 /* SIGHUP */, (long)sa, 0, 8, 0, 0);
    (void)rp; (void)rh;
  }
  long rm1 = x_mount("devtmpfs", "/dev", "devtmpfs", 0, 0);
  long rm2 = x_mount("proc", "/proc", "proc", 0, 0);
  long rm3 = x_mount("sysfs", "/sys", "sysfs", 0, 0);
  dstr("wem-init P3.14\nmount devtmpfs="); dnum(rm1);
  dstr(" proc="); dnum(rm2); dstr(" sysfs="); dnum(rm3); dstr("\n");
  log_str("wem-init: start (P3.14 wemAOS runtime)\n");
  P3_CKPT("mounts_done");

  /* 先把上一次启动留下的内核 panic/oops（pstore/ramoops）抓进日志并落盘 */
  p3_pstore_dump();
  P3_CKPT("pstore_dumped");

  const char *led = find_led();
  led_blink(led, 1);

  const char *why = "";
  int r = drm_setup(&why);
  dstr("try_drm result="); dnum(r); dstr(" why="); dstr(why); dstr("\n");
  if (r != 0) {
    flush_debug_to_logdump();
    led_blink(led, 3);
    for (;;) sleep_ms(2000);
  }
  P3_CKPT("drm_ok");

  scan_input();
  P3_CKPT("input_scanned");

#ifdef P3_STAGE_DRM
  p3_stage1_run(led);
#endif

#ifndef P3_NO_ANIM
  /* 开机动画：从 DRM 就绪到外壳首帧之间自绘（不依赖安卓 bootanimation.zip / 任何分区） */
  p3_bootanim_play(led);
  P3_CKPT("bootanim_done");
#else
  P3_CKPT("bootanim_skipped");
#endif

  cv_set_target(g_fb_mem[0], (int)g_w, (int)g_h, (int)g_pitch_px);
  u64 t0 = time_ms();
  shell_init(t0);
  dstr("shell init ms="); dnum((long)(time_ms() - t0)); dstr("\n");
  P3_CKPT("shell_init_done");

  cv_set_target(g_fb_mem[0], (int)g_w, (int)g_h, (int)g_pitch_px);
  u64 tf = time_ms();
  shell_frame(tf);
  dstr("frame0 ms="); dnum((long)(time_ms() - tf)); dstr("\n");
  P3_CKPT("frame0_drawn");
  __asm__ __volatile__("dsb sy" ::: "memory");
  long sr = drm_setcrtc(0);
  dstr("SETCRTC(first) r="); dnum(sr); dstr("\n");
  if (sr < 0) {
    flush_debug_to_logdump();
    led_blink(led, 3);
    for (;;) sleep_ms(2000);
  }
  P3_CKPT("setcrtc_ok");

  start_input_child();
  backlight_on();
  hw_set_brightness(g_set_brightness);
  led_steady(led, "255");
  dstr("P3 loop start\n");
  flush_debug_to_logdump();

  u64 t_start = time_ms();
  u64 t_first = 0;
  u64 frame_ms_sum = 0;
  u32 flips = 0;
  u32 seq = 0;
  u32 slow_logged = 0;
  u32 flush_flips = 0;
  int buf_draw = 1;
  int flip_err_logged = 0;

  for (;;) {
    u64 now = time_ms();
    p3_trim_log();
    p3_drain_input(now);

    cv_set_target(g_fb_mem[buf_draw], (int)g_w, (int)g_h, (int)g_pitch_px);
    u64 t_cb = time_ms();
    shell_frame(now);
    u64 dt = time_ms() - t_cb;
    if (flips < 600) {
      frame_ms_sum += dt;
      if (dt > 100 && slow_logged < 6) {
        slow_logged++;
        dstr("slow frame ms="); dnum((long)dt); dstr(" at="); dnum((long)flips); dstr("\n");
      }
    }
    __asm__ __volatile__("dsb sy" ::: "memory");
    seq++;
    long fr = drm_page_flip(buf_draw, seq);
    int flip_ok = 0;
    if (fr == 0) {
      long wr = drm_wait_flip(seq, 180);
      if (wr == 0) flip_ok = 1;
      else if (!flip_err_logged) { flip_err_logged = 1; dstr("flip wait r="); dnum(wr); dstr("\n"); }
    } else if (!flip_err_logged) {
      flip_err_logged = 1;
      dstr("PAGE_FLIP r="); dnum(fr); dstr(" -> fallback SETCRTC\n");
    }
    if (!flip_ok) { drm_setcrtc(buf_draw); sleep_ms(8); }
    if (flips == 0) { dstr("first flip "); dstr(flip_ok ? "ok\n" : "fallback\n"); }
    buf_draw ^= 1;
    flips++;

    now = time_ms();
    if (flips == 1) t_first = now;
    if (flips == 60 && t_first > 0) {
      u64 fdt = now - t_first;
      dstr("flips=60 dt_ms="); dnum((long)fdt);
      dstr(" fps_x100="); dnum(fdt > 0 ? (long)(59ULL * 100000ULL / fdt) : 0);
      dstr(" frame_avg_x100="); dnum(flips > 0 ? (long)(frame_ms_sum * 100ULL / flips) : 0);
      dstr("\n");
    }
    if (flips - flush_flips >= 600) {
      flush_flips = flips;
      dstr("flips="); dnum((long)flips);
      dstr(" elapsed_ms="); dnum((long)(now - t_start));
      dstr(" frames="); dnum((long)g_app.frames);
      dstr(" live="); dnum((long)g_app.vm.total_live);
      dstr(" gc="); dnum((long)g_app.vm.gc_runs);
      dstr(" arena="); dnum((long)g_app.vm.arena_used);
      dstr(" frame_avg_x100="); dnum(flips > 0 ? (long)(frame_ms_sum * 100ULL / flips) : 0);
      dstr(" slow="); dnum((long)slow_logged);
      dstr("\n");
      flush_debug_to_logdump();
    }
    if ((flips & 63) == 0) {
      for (;;) {
        int st = 0;
        long wr = sc6(SYS_wait4, -1, (long)&st, 1 /*WNOHANG*/, 0, 0, 0);
        if (wr <= 0) break;
        if (wr == g_child_pid) {
          dstr("input_child exited status="); dnum(st); dstr("\n");
          g_child_pid = -1;
        } else {
          dstr("worker exited pid="); dnum(wr); dstr(" status="); dnum(st); dstr("\n");
        }
      }
    }
  }
}

void _start(void) {
  p3_main();
  for (;;) {}
}
