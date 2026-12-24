/* wemAOS P3.11 U盘侧载：把 U盘上的 .wpy 应用校验后装入数据区（u.<id>.wpy）
 * 流程：找到 U盘并只读挂载 → 扫描 *.wpy → 文件名/大小校验 →
 *       fork 子进程跑 wm_vm_compile 破损校验（编译会重置 VM，绝不能碰在跑的应用 VM）→
 *       通过者原子写入 wemfs → apps_scan() 刷新启动器。
 * 真机：切 USB host 角色 → 发现 sd[b-f]（sda 是内置存储不碰）→ 挂 vfat/ext4 → 完事恢复外设角色。
 * 主机（WEM_HOST_BUILD）：P3_UDISK_DIR 目录当 U盘，全流程可自测。
 */
#ifndef P3_UDISK_H
#define P3_UDISK_H

#ifdef WEM_HOST_BUILD
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>

static DIR *g_ud_dir;
static int udisk_open_mnt(char *mnt, int cap) {
  const char *p = getenv("P3_UDISK_DIR");
  if (!p || !p[0]) return 0;
  struct stat st;
  if (stat(p, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;
  int i = 0;
  while (p[i] && i < cap - 1) { mnt[i] = p[i]; i++; }
  mnt[i] = 0;
  return 1;
}
static void udisk_close_mnt(const char *mnt) { (void)mnt; }
static int ud_dir_open(const char *mnt) {
  g_ud_dir = opendir(mnt);
  return g_ud_dir != 0;
}
static int ud_dir_next(char *name, int cap) {
  if (!g_ud_dir) return 0;
  struct dirent *e;
  while ((e = readdir(g_ud_dir))) {
    if (e->d_name[0] == '.') continue;
    int i = 0;
    while (e->d_name[i] && i < cap - 1) { name[i] = e->d_name[i]; i++; }
    name[i] = 0;
    return 1;
  }
  return 0;
}
static void ud_dir_close(void) {
  if (g_ud_dir) { closedir(g_ud_dir); g_ud_dir = 0; }
}
static int ud_file_read(const char *mnt, const char *name, char *buf, int cap, int *out) {
  char p[360];
  snprintf(p, sizeof(p), "%s/%s", mnt, name);
  FILE *f = fopen(p, "rb");
  if (!f) return 0;
  int n = (int)fread(buf, 1, (size_t)(cap - 1), f);
  fclose(f);
  buf[n] = 0;
  *out = n;
  return 1;
}

#else /* ---------------------- 设备端 ---------------------- */
#ifndef SYS_umount2
#define SYS_umount2 39
#endif
#ifndef SYS_readlinkat
#define SYS_readlinkat 78
#endif
#ifndef O_RDONLY
#define O_RDONLY 0
#endif
#ifndef O_WRONLY
#define O_WRONLY 1
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 00200000
#endif
#define UD_O_CREAT 0100
#define UD_O_APPEND 02000

#define UD_MNT "/mntudisk"
#define UD_DR_MODE "/sys/class/dual_role_usb/otg_default/mode"
#define UD_TYPEC_MODE "/sys/class/power_supply/usb/typec_mode"
#define UD_USB_PSY "/sys/class/power_supply/usb"

/* ---------------- 小工具 ---------------- */
static void ud_trim(char *s) {
  int n = 0;
  while (s[n]) n++;
  while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ')) s[--n] = 0;
}
static int ud_streq(const char *a, const char *b) {
  int i = 0;
  while (a[i] && b[i]) { if (a[i] != b[i]) return 0; i++; }
  return a[i] == b[i];
}
static void ud_copy(char *d, const char *s, int cap) {
  int i = 0;
  while (s[i] && i < cap - 1) { d[i] = s[i]; i++; }
  d[i] = 0;
}
static int ud_has(const char *hay, const char *needle) {
  if (!needle || !needle[0]) return 1;
  for (int i = 0; hay[i]; i++) {
    int j = 0;
    while (needle[j] && hay[i + j] == needle[j]) j++;
    if (!needle[j]) return 1;
  }
  return 0;
}
static int ud_itoa(char *d, long v) {
  char t[24];
  int n = 0;
  do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 20);
  int k = 0;
  while (n) d[k++] = t[--n];
  d[k] = 0;
  return k;
}

/* ---------------- 基础读写（带 errno） ---------------- */
static long ud_read_file(const char *path, char *out, int cap) {
  long fd = sc6(SYS_openat, AT_FDCWD, (long)path, O_RDONLY | O_CLOEXEC, 0, 0, 0);
  if (fd < 0) return fd;
  long r = sc6(SYS_read, fd, (long)out, cap - 1, 0, 0, 0);
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  if (r < 0) return r;
  out[r] = 0;
  return r;
}
static long ud_write_file(const char *path, const char *val) {
  long fd = sc6(SYS_openat, AT_FDCWD, (long)path, O_WRONLY | O_CLOEXEC, 0, 0, 0);
  if (fd < 0) return fd;
  long n = 0;
  while (val[n]) n++;
  long r = sc6(SYS_write, fd, (long)val, n, 0, 0, 0);
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  return r < 0 ? r : 0;
}
static long ud_readlink(const char *path, char *out, int cap) {
  long r = sc6(SYS_readlinkat, AT_FDCWD, (long)path, (long)out, (long)(cap - 1), 0, 0);
  if (r < 0) return r;
  out[r] = 0;
  return r;
}
static int ud_is_mode(const char *want3) {
  char b[32];
  if (ud_read_file(UD_DR_MODE, b, (int)sizeof(b)) < 0) return 0;
  return b[0] == want3[0] && b[1] == want3[1] && b[2] == want3[2];
}
/* typec_mode 是否已经是 Source*（手机在对外供电 = 已经是 host） */
static int ud_typec_is_source(void) {
  char b[32];
  if (ud_read_file(UD_TYPEC_MODE, b, (int)sizeof(b)) <= 0) return 0;
  ud_trim(b);
  return b[0] == 'S' && b[1] == 'o' && b[2] == 'u' && b[3] == 'r' && b[4] == 'c' && b[5] == 'e';
}

/* ---------------- 目录打开：自适应 flag ----------------
 * 本机带 O_DIRECTORY(00200000) 打开 sysfs 目录一律 EINVAL(-22)，
 * /sys/block 与 /sys/fs/pstore 都是 -22；目录遍历一旦失败，
 * 挂载成功后扫目录也会同样失败。
 * 这里运行时自适应挑一个能用的组合，并把每个组合的 errno 记一次。 */
static int g_ud_dirflag = -1;
static long ud_open_dir(const char *path) {
  static const long fl[4] = {
    (long)(O_RDONLY | O_CLOEXEC | 00200000),
    (long)(O_RDONLY | 00200000),
    (long)(O_RDONLY | O_CLOEXEC),
    (long)(O_RDONLY)
  };
  if (g_ud_dirflag >= 0) {
    long fd = sc6(SYS_openat, AT_FDCWD, (long)path, fl[g_ud_dirflag], 0, 0, 0);
    if (fd >= 0) return fd;
  }
  for (int i = 0; i < 4; i++) {
    long fd = sc6(SYS_openat, AT_FDCWD, (long)path, fl[i], 0, 0, 0);
    if (fd >= 0) {
      if (g_ud_dirflag != i) {
        g_ud_dirflag = i;
        dstr("ud: dir open OK with flags#"); dnum(i);
        dstr(" (0=ro|cloexec|dir 1=ro|dir 2=ro|cloexec 3=ro)\n");
      }
      return fd;
    }
    if (g_ud_dirflag < 0) {
      dstr("ud:   diropen flags#"); dnum(i); dstr(" errno="); dnum(-fd); dstr("\n");
    }
  }
  return -2;
}

/* 列目录全部条目名（空格分隔写进 out），返回条目数；打不开返回负值 */
static int ud_list_dir(const char *dir, char *out, int cap) {
  long fd = ud_open_dir(dir);
  if (fd < 0) return -1;
  static char db[4096];
  int n = 0, used = 0;
  out[0] = 0;
  for (;;) {
    long r = sc6(SYS_getdents64, fd, (long)db, (long)sizeof(db), 0, 0, 0);
    if (r < 0) {
      dstr("ud:   getdents64 "); dstr(dir); dstr(" errno="); dnum(-r); dstr("\n");
      break;
    }
    if (r == 0) break;
    long p = 0;
    while (p + 19 <= r) {
      u16 reclen = (u16)((u8)db[p + 16] | ((u8)db[p + 17] << 8));
      if (reclen < 19 || p + reclen > r) break;
      const char *nm = db + p + 19;
      p += reclen;
      if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) continue;
      int len = 0;
      while (nm[len] && len < 60) len++;
      if (used + len + 2 >= cap) break;
      out[used++] = ' ';
      for (int i = 0; i < len; i++) out[used++] = nm[i];
      out[used] = 0;
      n++;
    }
  }
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  return n;
}

/* ---------------- 块设备识别：只认 USB，绝不碰内置 ----------------
 * 真机内置存储占 sda(UFS: userdata=sda19 / system=sda18) 与 sde(modem/vendor/dsp)。
 * 只按 sd[b-f] 匹配既可能漏掉 sdf 以后的 U盘，也可能误挂内置 LUN。
 * 判据：/sys/block/sdX 是符号链接，目标路径含 "usb" 才是 U盘；
 * readlink 不可用时退回 /sys/block/sdX/removable==1。 */
static void ud_blk_path(char *out, char letter, const char *leaf) {
  int k = 0;
  const char *pre = "/sys/block/sd";
  while (*pre) out[k++] = *pre++;
  out[k++] = letter;
  if (leaf && leaf[0]) {
    out[k++] = '/';
    while (*leaf) out[k++] = *leaf++;
  }
  out[k] = 0;
}
static int ud_block_is_usb(char letter) {
  char path[48], lnk[220], b[32];
  ud_blk_path(path, letter, 0);
  long r = ud_readlink(path, lnk, (int)sizeof(lnk));
  if (r > 0) return ud_has(lnk, "usb");
  ud_blk_path(path, letter, "removable");
  if (ud_read_file(path, b, (int)sizeof(b)) > 0 && b[0] == '1') return 1;
  return 0;
}
/* 直接探测 /sys/block/sd[a-z]（不列目录），返回第一个 USB 盘的 /dev 路径 */
static int ud_find_usb_disk(char *dev, int cap, int verbose) {
  char path[48], b[32], nm[8];
  int found = 0;
  for (int c = 'a'; c <= 'z'; c++) {
    ud_blk_path(path, (char)c, "size");
    long r = ud_read_file(path, b, (int)sizeof(b));
    if (r < 0) continue;
    ud_trim(b);
    nm[0] = 's'; nm[1] = 'd'; nm[2] = (char)c; nm[3] = 0;
    int usb = ud_block_is_usb((char)c);
    if (verbose) {
      dstr("ud:   blk "); dstr(nm); dstr(usb ? " = USB" : " = internal");
      dstr(" sectors="); dstr(b); dstr("\n");
    }
    if (usb && !found) {
      int q = 0;
      const char *dp = "/dev/";
      while (*dp && q < cap - 1) dev[q++] = *dp++;
      for (int i = 0; nm[i] && q < cap - 1; i++) dev[q++] = nm[i];
      dev[q] = 0;
      found = 1;
    }
  }
  return found;
}

/* ---------------- 现场落盘 ---------------- */
static void ud_dump_val(const char *path) {
  char b[64];
  long r = ud_read_file(path, b, (int)sizeof(b));
  dstr("ud:   ");
  dstr(path);
  dstr(" = ");
  if (r < 0) { dstr("ERR "); dnum(-r); dstr("\n"); return; }
  ud_trim(b);
  dstr(b[0] ? b : "(empty)");
  dstr("\n");
}
static void ud_dump_usb_state(const char *when) {
  dstr("ud: ---- usb state ");
  dstr(when);
  dstr(" ----\n");
  ud_dump_val("/sys/class/dual_role_usb/otg_default/supported_modes");
  ud_dump_val(UD_DR_MODE);
  ud_dump_val("/sys/class/dual_role_usb/otg_default/power_role");
  ud_dump_val("/sys/class/dual_role_usb/otg_default/data_role");
  ud_dump_val(UD_TYPEC_MODE);
  ud_dump_val(UD_USB_PSY "/online");
  ud_dump_val(UD_USB_PSY "/voltage_now");
  ud_dump_val("/sys/class/power_supply/pc_port/online");
}
/* 首次扫描才做的全量目录快照：把关键 sysfs 目录的条目名整列出来，
 * 一次就能看清有哪些属性/设备可用（usb_otg、otg_control、regulator 名字……） */
static void ud_dump_sysfs_dirs(void) {
  static char names[1400];
  int n = ud_list_dir(UD_USB_PSY, names, (int)sizeof(names));
  dstr("ud: power_supply/usb attrs =");
  if (n < 0) dstr(" (dir open failed)"); else { dstr(names); dstr(" [n="); dnum(n); dstr("]"); }
  dstr("\n");
  n = ud_list_dir("/sys/block", names, (int)sizeof(names));
  dstr("ud: /sys/block =");
  if (n < 0) dstr(" (dir open failed)"); else { dstr(names); dstr(" [n="); dnum(n); dstr("]"); }
  dstr("\n");
  n = ud_list_dir("/sys/class/udc", names, (int)sizeof(names));
  dstr("ud: /sys/class/udc =");
  if (n < 0) dstr(" (dir open failed)"); else { dstr(names); dstr(" [n="); dnum(n); dstr("]"); }
  dstr("\n");
  /* regulator 里名字含 vbus/otg 的：只读 name + state，绝不写。
   * 裸写 state=enable 会绕过 smblib 的保护，端口在 Sink 时强行开 VBUS 有回灌风险。
   * state=enabled 就是「VBUS 正在输出」的直接证据。 */
  char path[80], sp[80], b[48], st[32];
  int hits = 0;
  dstr("ud: regulators(vbus/otg) =");
  for (int i = 0; i < 64; i++) {
    int k = 0;
    const char *pre = "/sys/class/regulator/regulator.";
    while (*pre) path[k++] = *pre++;
    k += ud_itoa(path + k, (long)i);
    const char *suf = "/name";
    int j = 0;
    while (suf[j]) path[k++] = suf[j++];
    path[k] = 0;
    if (ud_read_file(path, b, (int)sizeof(b)) <= 0) continue;
    ud_trim(b);
    if (!(ud_has(b, "vbus") || ud_has(b, "otg"))) continue;
    int m = 0;
    while (*pre) sp[m++] = *pre++;
    m += ud_itoa(sp + m, (long)i);
    const char *suf2 = "/state";
    int j2 = 0;
    while (suf2[j2]) sp[m++] = suf2[j2++];
    sp[m] = 0;
    if (ud_read_file(sp, st, (int)sizeof(st)) <= 0) ud_copy(st, "?", (int)sizeof(st));
    ud_trim(st);
    dstr(" ["); dstr(b); dstr("=#"); dnum((long)i); dstr(" state="); dstr(st); dstr("]");
    hits++;
  }
  dstr(" hits="); dnum(hits); dstr("\n");
}

/* ---------------- 插没插 / 枚举没枚举 的直接证据 ----------------
 * 全部用「直接读已知路径」，不列目录 —— 避开本机 dir open 的 -22。
 * 这三条比 /sys/block 更有说服力：
 *   usb/type + present      口上到底有没有线
 *   udc/<name>/state        DWC3 控制器现在是 peripheral 还是没接
 *   bus/usb/devices/N-M     主机侧有没有枚举出设备（哪怕还没有块设备） */
static void ud_probe_udc(void) {
  static const char *names[] = { "a600000.dwc3", "a600000.dwc3.0", "dwc3", "usb", 0 };
  static const char *attrs[] = { "state", "current_speed", "maximum_speed", 0 };
  dstr("ud: udc =");
  int hits = 0;
  for (int i = 0; names[i]; i++) {
    char p[96];
    int k = 0;
    const char *pre = "/sys/class/udc/";
    while (*pre) p[k++] = *pre++;
    for (int j = 0; names[i][j]; j++) p[k++] = names[i][j];
    int base = k;
    char v[64];
    int any = 0;
    for (int a = 0; attrs[a]; a++) {
      k = base;
      p[k++] = '/';
      for (int j = 0; attrs[a][j]; j++) p[k++] = attrs[a][j];
      p[k] = 0;
      if (ud_read_file(p, v, (int)sizeof(v)) <= 0) continue;
      ud_trim(v);
      if (!any) { dstr(" ["); dstr(names[i]); any = 1; }
      dstr(" "); dstr(attrs[a]); dstr("="); dstr(v);
    }
    if (any) { dstr("]"); hits++; }
  }
  dstr(" hits="); dnum(hits); dstr("\n");
}
static void ud_probe_usb_bus(void) {
  static const char *attrs[] = { "idProduct", "product", "manufacturer", "speed", 0 };
  int hits = 0;
  dstr("ud: usb bus =");
  for (int bus = 1; bus <= 4; bus++) {
    for (int port = 0; port <= 4; port++) {
      char nm[16];
      int n = 0;
      if (port == 0) { nm[n++] = 'u'; nm[n++] = 's'; nm[n++] = 'b'; }
      n += ud_itoa(nm + n, (long)bus);
      if (port) { nm[n++] = '-'; n += ud_itoa(nm + n, (long)port); }
      nm[n] = 0;
      char p[96];
      int k = 0;
      const char *pre = "/sys/bus/usb/devices/";
      while (*pre) p[k++] = *pre++;
      for (int i = 0; nm[i]; i++) p[k++] = nm[i];
      p[k++] = '/';
      const char *iv = "idVendor";
      for (int i = 0; iv[i]; i++) p[k++] = iv[i];
      p[k] = 0;
      int base = k - 8; /* 指向 "idVendor" 起点 */
      char v[64];
      if (ud_read_file(p, v, (int)sizeof(v)) <= 0) continue;
      ud_trim(v);
      dstr(" ["); dstr(nm); dstr(" vid="); dstr(v);
      for (int a = 0; attrs[a]; a++) {
        k = base;
        for (int i = 0; attrs[a][i]; i++) p[k++] = attrs[a][i];
        p[k] = 0;
        if (ud_read_file(p, v, (int)sizeof(v)) <= 0) continue;
        ud_trim(v);
        dstr(" "); dstr(attrs[a]); dstr("="); dstr(v);
      }
      dstr("]");
      hits++;
    }
  }
  dstr(" hits="); dnum(hits); dstr("\n");
}
static void ud_dump_attach(void) {
  dstr("ud: ---- attach evidence ----\n");
  ud_dump_val(UD_USB_PSY "/type");
  ud_dump_val(UD_USB_PSY "/present");
  ud_dump_val(UD_USB_PSY "/current_now");
  ud_dump_val("/sys/class/power_supply/battery/status");
  {
    char b[32];
    if (ud_read_file("/sys/class/power_supply/battery/capacity", b, (int)sizeof(b)) > 0) {
      ud_trim(b);
      int pct = 0, i = 0;
      while (b[i] >= '0' && b[i] <= '9') { pct = pct * 10 + (b[i] - '0'); i++; }
      dstr("ud:   battery capacity = "); dnum((long)pct); dstr("%\n");
      if (pct > 0 && pct < 20)
        dstr("ud: WARN battery<20% — PMIC 通常在低电量下禁止 OTG 对外供电，先充电再测\n");
    } else {
      dstr("ud:   battery capacity = (unreadable)\n");
    }
  }
  ud_probe_udc();
  ud_probe_usb_bus();
}

/* ---------------- 强制切 host：5 个杠杆逐个试，全部记 errno ----------------
 * 顺序：先试不会阻塞的，最后才写 mode（usbpd 的 mode store 里有 msleep 循环，
 * 可能长时间阻塞）。写 mode 之前先把日志刷到 logdump —— 即使卡死，证据也已落盘。 */
static void ud_try_lever(const char *tag, const char *path, const char *val) {
  long r = ud_write_file(path, val);
  dstr("ud: lever "); dstr(tag); dstr(" "); dstr(path); dstr("="); dstr(val);
  dstr(" errno="); dnum(r < 0 ? -r : 0); dstr("\n");
}
static void ud_force_host(void) {
  if (ud_typec_is_source()) {
    dstr("ud: typec_mode already Source* -> skip forcing (keep hw session)\n");
    return;
  }
  dstr("ud: forcing host (typec_mode not Source*)\n");
  ud_try_lever("usb_otg", UD_USB_PSY "/usb_otg", "1");
  ud_try_lever("typec_pr", UD_USB_PSY "/typec_power_role", "source");
  ud_try_lever("dr_pr", "/sys/class/dual_role_usb/otg_default/power_role", "source");
  ud_try_lever("dr_dr", "/sys/class/dual_role_usb/otg_default/data_role", "host");
  /* 下面这一步可能阻塞：先把已有证据刷盘 */
  flush_debug_to_logdump();
  ud_try_lever("mode", UD_DR_MODE, "dfp");
}

/* ---------------- 挂载 ---------------- */
static int ud_try_mount(const char *dev) {
  char p[40];
  static const char *sufs[] = { "1", "2", "3", "", 0 };
  static const char *fss[] = { "vfat", "exfat", "sdfat", "ext4", 0 };
  sc6(SYS_mkdirat, AT_FDCWD, (long)UD_MNT, 0755, 0, 0, 0);
  for (int s = 0; sufs[s]; s++) {
    int k = 0;
    while (dev[k] && k < 32) { p[k] = dev[k]; k++; }
    int j = 0;
    while (sufs[s][j] && k < 38) { p[k++] = sufs[s][j++]; }
    p[k] = 0;
    for (int f = 0; fss[f]; f++) {
      long r = x_mount(p, UD_MNT, fss[f], 1 /*MS_RDONLY*/, 0);
      if (r == 0) {
        dstr("ud: mounted "); dstr(fss[f]); dstr(" "); dstr(p); dstr("\n");
        return 1;
      }
      dstr("ud: mount "); dstr(p); dstr(" as "); dstr(fss[f]);
      dstr(" errno="); dnum(-r); dstr("\n");
      if (r == -16 /*EBUSY*/) { dstr("ud: already mounted, reuse\n"); return 1; }
    }
    long r2 = x_mount(p, UD_MNT, "ext4", 1, "noload");
    if (r2 == 0) { dstr("ud: mounted ext4 noload "); dstr(p); dstr("\n"); return 1; }
  }
  return 0;
}

static int udisk_open_mnt(char *mnt, int cap) {
  static int g_ud_first = 1;
  char dev[40], tm[32], last[32];
  last[0] = 0;
  ud_dump_usb_state("before");
  if (g_ud_first) {
    g_ud_first = 0;
    ud_dump_sysfs_dirs();
    ud_dump_attach();                       /* 插没插 / 枚举没枚举 */
    ud_find_usb_disk(dev, (int)sizeof(dev), 1); /* 只为把每个 sdX 的身份打出来 */
  }
  /* 阶段一：只看不动，探 2 秒。DRP 口插 U盘时硬件可能已经自己切到 source 并枚举完，
   * 这时强行写 mode=dfp 会走 forced_pr=SOURCE → set_power_role(PR_NONE) → 强制断 CC，
   * 把已经工作的 host 会话拆掉。所以命中就直接挂载，绝不碰角色。 */
  int found = 0;
  for (int att = 0; att < 10 && !found; att++) {
    if (ud_find_usb_disk(dev, (int)sizeof(dev), 0)) found = 1;
    else hw_sleep_ms(200);
  }
  if (found) {
    dstr("ud: USB disk already enumerated, no forcing needed\n");
  } else {
    ud_force_host();
    /* 阶段二：强制后再探 12 秒；typec_mode 变化时记一行 */
    for (int att = 0; att < 60 && !found; att++) {
      if (ud_find_usb_disk(dev, (int)sizeof(dev), 0)) { found = 1; break; }
      if (ud_read_file(UD_TYPEC_MODE, tm, (int)sizeof(tm)) > 0) {
        ud_trim(tm);
        if (!ud_streq(tm, last)) {
          dstr("ud: typec_mode -> "); dstr(tm); dstr(" @"); dnum((long)att * 200); dstr("ms\n");
          ud_copy(last, tm, (int)sizeof(last));
        }
      }
      hw_sleep_ms(200);
    }
  }
  ud_dump_usb_state("after");
  if (!found) {
    dstr("ud: no USB disk in /sys/block after 14s\n");
    return 0;
  }
  dstr("ud: found USB disk "); dstr(dev); dstr("\n");
  if (!ud_try_mount(dev)) {
    dstr("ud: all mount attempts failed\n");
    return 0;
  }
  int i = 0;
  const char *m = UD_MNT;
  while (m[i] && i < cap - 1) { mnt[i] = m[i]; i++; }
  mnt[i] = 0;
  return 1;
}
static void udisk_close_mnt(const char *mnt) {
  (void)mnt;
  sc6(SYS_umount2, (long)UD_MNT, 0, 0, 0, 0, 0);
  /* 恢复外设角色：只在真的在对外供电时写 mode=ufp；这一步也可能阻塞，
   * 所以先刷盘再写。已是 ufp 或没在供电就不写，避免无谓的 CC 重连。 */
  if (!ud_typec_is_source()) {
    dstr("ud: not sourcing, skip role restore\n");
  } else if (ud_is_mode("ufp")) {
    dstr("ud: mode already ufp\n");
  } else {
    flush_debug_to_logdump();
    ud_try_lever("restore", UD_DR_MODE, "ufp");
  }
  dstr("ud: unmounted\n");
}

static long g_ud_dfd = -1;
static int g_ud_dn = 0, g_ud_dpos = 0;
static char g_ud_dbuf[4096];
static int ud_dir_open(const char *mnt) {
  g_ud_dfd = ud_open_dir(mnt);
  g_ud_dn = g_ud_dpos = 0;
  return g_ud_dfd >= 0;
}
static int ud_dir_next(char *name, int cap) {
  if (g_ud_dfd < 0) return 0;
  for (;;) {
    if (g_ud_dpos >= g_ud_dn) {
      long n = sc6(SYS_getdents64, g_ud_dfd, (long)g_ud_dbuf, (long)sizeof(g_ud_dbuf), 0, 0, 0);
      if (n <= 0) return 0;
      g_ud_dn = (int)n;
      g_ud_dpos = 0;
    }
    int reclen = (int)((u8)g_ud_dbuf[g_ud_dpos + 16] | ((u8)g_ud_dbuf[g_ud_dpos + 17] << 8));
    if (reclen <= 0) return 0;
    const char *nm = g_ud_dbuf + g_ud_dpos + 19;
    g_ud_dpos += reclen;
    if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) continue;
    int i = 0;
    while (nm[i] && i < cap - 1) { name[i] = nm[i]; i++; }
    name[i] = 0;
    return 1;
  }
}
static void ud_dir_close(void) {
  if (g_ud_dfd >= 0) x_close(g_ud_dfd);
  g_ud_dfd = -1;
}
static int ud_file_read(const char *mnt, const char *name, char *buf, int cap, int *out) {
  char p[360];
  int k = 0;
  while (mnt[k] && k < 300) { p[k] = mnt[k]; k++; }
  if (k > 0 && p[k - 1] != '/' && k < 301) p[k++] = '/';
  int j = 0;
  while (name[j] && k < 358) { p[k++] = name[j++]; }
  p[k] = 0;
  long fd = x_open(p, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;
  long n = x_read(fd, buf, cap - 1);
  x_close(fd);
  if (n < 0) return 0;
  buf[n] = 0;
  *out = (int)n;
  return 1;
}
#endif /* WEM_HOST_BUILD */

/* ---------------- 共享：破损校验 + 安装 ---------------- */
static char g_ud_src[WEMFS_MAX_FILE];
static u32 g_ud_len;
static char g_ud_verr[200];

static void ud_val_out(const char *s) { (void)s; }
static u64 ud_val_now(void) { return 0; }

/* fork 子进程里跑编译校验：子进程有独立内存副本，可安全重置 VM。
 * 与 app_load 的编译步骤完全一致（app_setup 注册 wem/sys 模块后 wm_vm_compile）。 */
static void ud_val_worker(void) {
  sh_sim_worker_crash("udval");
  app_setup(ud_val_out, ud_val_now);
  /* 注意：wm_vm_compile 返回 1=成功 0=失败（wemthon.h 旧注释有误，以 app_load 用法为准） */
  int ok = wm_vm_compile(&g_app.vm, g_ud_src, g_ud_len);
  char b[220];
  int n = 0;
  if (ok) {
    b[n++] = 'U'; b[n++] = 'O'; b[n++] = 'K';
  } else {
    b[n++] = 'U'; b[n++] = 'E'; b[n++] = 'R';
    const char *e = g_app.vm.errbuf;
    while (*e && n < 200) b[n++] = *e++;
  }
  hw_tmp_write_atomic("wem_udval.bin", b, n);
}

static int ud_validate(void) {
  g_ud_verr[0] = 0;
  hw_tmp_remove("wem_udval.bin");
  long pid = proc_spawn(ud_val_worker);
  if (pid < 0) {
    sh_copy(g_ud_verr, "无法启动校验进程", sizeof(g_ud_verr));
    return 0;
  }
  char b[220];
  int ok = -1;
  for (int k = 0; k < 300; k++) {
    int rn = hw_tmp_read("wem_udval.bin", b, (int)sizeof(b) - 1);
    if (rn >= 3 && b[0] == 'U' && b[1] == 'O' && b[2] == 'K') { ok = 1; break; }
    if (rn >= 3 && b[0] == 'U' && b[1] == 'E' && b[2] == 'R') {
      ok = 0;
      int i = 0;
      while (3 + i < rn && i < (int)sizeof(g_ud_verr) - 1) { g_ud_verr[i] = b[3 + i]; i++; }
      g_ud_verr[i] = 0;
      break;
    }
    int st;
    if (proc_reap(pid, &st)) {
      rn = hw_tmp_read("wem_udval.bin", b, (int)sizeof(b) - 1);
      if (rn >= 3 && b[0] == 'U' && b[1] == 'O' && b[2] == 'K') ok = 1;
      else if (rn >= 3 && b[0] == 'U' && b[1] == 'E' && b[2] == 'R') {
        ok = 0;
        int i = 0;
        while (3 + i < rn && i < (int)sizeof(g_ud_verr) - 1) { g_ud_verr[i] = b[3 + i]; i++; }
        g_ud_verr[i] = 0;
      } else {
        ok = 0;
        sh_copy(g_ud_verr, "校验进程异常退出", sizeof(g_ud_verr));
      }
      break;
    }
    hw_sleep_ms(10);
  }
  if (ok < 0) {
    proc_kill(pid);
    for (int k = 0; k < 40; k++) { int st; if (proc_reap(pid, &st)) break; hw_sleep_ms(5); }
    sh_copy(g_ud_verr, "校验超时", sizeof(g_ud_verr));
    ok = 0;
  } else {
    for (int k = 0; k < 40; k++) { int st; if (proc_reap(pid, &st)) break; hw_sleep_ms(5); }
  }
  return ok;
}

/* 扫描 mnt 下 *.wpy，逐个校验安装。返回装入个数；err 返回总失败原因。 */
static int udisk_scan_install(const char *mnt, char *names, int ncap, char *err, int ecap) {
  int count = 0, skipped = 0, seen = 0;
  names[0] = 0;
  err[0] = 0;
  if (!ud_dir_open(mnt)) {
    sh_copy(err, "无法读取 U盘目录", (u32)ecap);
    return 0;
  }
  char nm[128];
  while (ud_dir_next(nm, (int)sizeof(nm))) {
    int nl = sh_len(nm);
    if (nl < 6 || nl > 120) continue;
    if (!(nm[nl - 4] == '.' && nm[nl - 3] == 'w' && nm[nl - 2] == 'p' && nm[nl - 1] == 'y')) continue;
    seen++;
    int idlen = nl - 4;
    char id[16];
    if (!sh_valid_id(nm, idlen)) {
      dstr("ud: skip bad name "); dstr(nm); dstr("\n");
      skipped++;
      continue;
    }
    for (int k = 0; k < idlen && k < 15; k++) id[k] = nm[k];
    id[idlen < 15 ? idlen : 15] = 0;
    int conflict = 0;
    for (int i = 0; i < SH_NSYS; i++)
      if (sh_streq(g_systab[i].id, id)) conflict = 1;
    if (conflict) {
      dstr("ud: skip sys conflict "); dstr(id); dstr("\n");
      skipped++;
      continue;
    }
    int n = 0;
    if (!ud_file_read(mnt, nm, g_ud_src, (int)sizeof(g_ud_src), &n)) {
      skipped++;
      continue;
    }
    if (n < 8) {
      dstr("ud: skip too small "); dstr(nm); dstr("\n");
      skipped++;
      continue;
    }
    g_ud_len = (u32)n;
    if (!ud_validate()) {
      dstr("ud: skip broken "); dstr(nm); dstr(" err="); dstr(g_ud_verr); dstr("\n");
      skipped++;
      continue;
    }
    char fname[24];
    int k = 0;
    fname[k++] = 'u'; fname[k++] = '.';
    for (int j = 0; id[j]; j++) fname[k++] = id[j];
    fname[k++] = '.'; fname[k++] = 'w'; fname[k++] = 'p'; fname[k++] = 'y';
    fname[k] = 0;
    if (!wemfs_write(&g_wfs, fname, g_ud_src, g_ud_len)) {
      dstr("ud: write fail "); dstr(fname); dstr("\n");
      skipped++;
      continue;
    }
    dstr("ud: installed "); dstr(fname); dstr(" bytes="); dnum((long)g_ud_len); dstr("\n");
    count++;
    /* names 逗号拼接 */
    int used = sh_len(names);
    if (used > 0 && used < ncap - 2) names[used++] = ',';
    int j = 0;
    while (id[j] && used < ncap - 1) names[used++] = id[j++];
    names[used] = 0;
  }
  ud_dir_close();
  dstr("ud: scan done seen="); dnum(seen); dstr(" ok="); dnum(count);
  dstr(" skip="); dnum(skipped); dstr("\n");
  if (count == 0) {
    if (seen == 0) sh_copy(err, "U盘上没有 .wpy 文件", (u32)ecap);
    else if (skipped > 0) sh_copy(err, "文件未通过校验，未安装", (u32)ecap);
  }
  return count;
}
#endif /* P3_UDISK_H */
