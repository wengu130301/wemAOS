/* wemAOS P3.1 探针 init（只读，不写任何分区）：由 p3/make_probe.py 拼进 p3/build/probe_init.c
 * （前缀 p1/head.c + splash logdump 写入块）。把 /proc、/dev、GPT、userdata 读取测试、
 * pstore 上一次启动的崩溃日志、当前 dmesg 全部写进 logdump 分区。
 * LED：起始 2 闪 → 进入块设备探测时常亮 → 成功 2 闪后常亮 / 失败 3 闪后熄灭。
 */
static char g_ud_dev[40];
static char g_ld_dev[40];
static char g_dmesg_buf[48 * 1024];

static int p_low_eq(const char *a, const char *b) {
  while (*a && *b) {
    char ca = *a++, cb = *b++;
    if (ca >= 'A' && ca <= 'Z') ca += 32;
    if (cb >= 'A' && cb <= 'Z') cb += 32;
    if (ca != cb) return 0;
  }
  return *a == *b;
}
static int p_read_file(const char *path, char *buf, int cap) {
  long fd = x_open(path, O_RDONLY);
  if (fd < 0) return (int)fd;
  long n = x_read(fd, buf, (long)(cap - 1));
  x_close(fd);
  if (n < 0) return (int)n;
  buf[n] = 0;
  return (int)n;
}
static void p_hexbyte(u8 v) {
  const char *hx = "0123456789abcdef";
  if (dbg_len < sizeof(dbg) - 4) { dbg[dbg_len++] = hx[(v >> 4) & 15]; dbg[dbg_len++] = hx[v & 15]; }
}
static void p_sanitize(const char *b, int n, int maxn) {
  if (n > maxn) n = maxn;
  for (int i = 0; i < n && dbg_len < sizeof(dbg) - 32; i++) {
    char c = b[i];
    if (c == '\n' || c == '\t') dbg[dbg_len++] = c;
    else if ((u8)c >= 32 && (u8)c < 127) dbg[dbg_len++] = c;
    else dbg[dbg_len++] = '.';
  }
  if (dbg_len > 0 && dbg[dbg_len - 1] != '\n') dbg[dbg_len++] = '\n';
}
static void p_dump_text(const char *label, const char *path, int cap) {
  static char b[8192];
  if (cap > (int)sizeof(b)) cap = (int)sizeof(b);
  if (dbg_len > sizeof(dbg) - 1024) return;
  int n = p_read_file(path, b, cap);
  dstr("-- "); dstr(label); dstr(" "); dstr(path); dstr(": ");
  if (n < 0) { dstr("ERR r="); dnum(n); dstr("\n"); return; }
  dstr("len="); dnum(n); dstr("\n");
  p_sanitize(b, n, 3000);
}
struct pde64 {
  u64 ino;
  i64 off;
  u16 reclen;
  u8 type;
  char name[];
} __attribute__((packed));

static void p_list_dir_buf(const char *path, const char *label, int maxn, char *out, int outcap) {
  /* 若 out 非空则把原始名字列表写入 out；同时写日志 */
  long fd = x_open(path, O_RDONLY);
  int nout = 0;
  if (out && outcap > 0) out[0] = 0;
  dstr("-- dir "); dstr(label); dstr(" "); dstr(path); dstr(": ");
  if (fd < 0) { dstr("ERR r="); dnum(fd); dstr("\n"); return; }
  int total = 0, shown = 0;
  char buf[1024];
  for (;;) {
    long n = sc3(SYS_getdents64, fd, (long)buf, (long)sizeof(buf));
    if (n <= 0) break;
    long off = 0;
    while (off < n) {
      struct pde64 *de = (struct pde64 *)(buf + off);
      if (de->reclen == 0) break;
      const char *nm = de->name;
      if (!(nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0)))) {
        total++;
        if (shown < maxn && dbg_len < sizeof(dbg) - 128) {
          dstr(nm); dstr(" "); shown++;
        }
        if (out && nout < outcap - 2) {
          for (int k = 0; nm[k] && nout < outcap - 2; k++) out[nout++] = nm[k];
          out[nout++] = '\n';
          out[nout] = 0;
        }
      }
      off += de->reclen;
    }
  }
  x_close(fd);
  dstr("[total "); dnum(total); dstr("]\n");
}
static void p_dump_dir_files(const char *dir, int max_files, int per_file) {
  char names[1024];
  p_list_dir_buf(dir, "files-in", 16, names, sizeof(names));
  int pos = 0, done = 0;
  while (names[pos] && done < max_files && dbg_len < sizeof(dbg) - 512) {
    int e = pos;
    while (names[e] && names[e] != '\n') e++;
    if (e > pos) {
      char path[128];
      int k = 0;
      const char *d = dir;
      while (*d && k < 100) path[k++] = *d++;
      path[k++] = '/';
      for (int i = pos; i < e && k < 124; i++) path[k++] = names[i];
      path[k] = 0;
      static char fb[8192];
      int n = p_read_file(path, fb, per_file < (int)sizeof(fb) ? per_file : (int)sizeof(fb));
      dstr("-- pstore "); dstr(path); dstr(": ");
      if (n < 0) { dstr("ERR r="); dnum(n); dstr("\n"); }
      else { dstr("len="); dnum(n); dstr("\n"); p_sanitize(fb, n, per_file); }
      done++;
    }
    pos = (names[e] ? e + 1 : e);
  }
}
static void p_disk_probe(const char *disk) {
  if (dbg_len > sizeof(dbg) - 4096) return;
  long fd = x_open(disk, O_RDONLY);
  if (fd < 0) { dstr("disk "); dstr(disk); dstr(" open r="); dnum(fd); dstr("\n"); return; }
  u8 hdr[512];
  long sec = 4096;
  long n = x_pread(fd, hdr, 512, 4096);
  if (!(n == 512 && hdr[0] == 'E' && hdr[1] == 'F' && hdr[2] == 'I')) {
    sec = 512;
    n = x_pread(fd, hdr, 512, 512);
  }
  if (!(n == 512 && hdr[0] == 'E' && hdr[1] == 'F' && hdr[2] == 'I')) {
    dstr("disk "); dstr(disk); dstr(" no GPT (pread r="); dnum(n); dstr(")\n");
    x_close(fd);
    return;
  }
  u64 pe = *(u64 *)(hdr + 72);
  u32 num = *(u32 *)(hdr + 80);
  u32 esz = *(u32 *)(hdr + 84);
  dstr("disk "); dstr(disk); dstr(" GPT sec="); dnum(sec);
  dstr(" entries="); dnum(num); dstr(" esz="); dnum(esz); dstr("\n");
  if (num > 128 || esz < 128 || esz > 512) { x_close(fd); return; }
  for (u32 i = 0; i < num; i++) {
    u8 e[512];
    long r = x_pread(fd, e, 128, (long)(pe * (u64)sec + (u64)i * esz));
    if (r != 128) { dstr("  entry read r="); dnum(r); dstr("\n"); break; }
    int nz = 0;
    for (int k = 0; k < 16; k++) if (e[k]) { nz = 1; break; }
    if (!nz) continue;
    char nm[40];
    int j = 0;
    for (int k = 0; k < 36; k++) {
      u16 c = *(u16 *)(e + 56 + k * 2);
      if (c == 0) break;
      nm[j++] = (char)(c < 128 ? c : '?');
    }
    nm[j] = 0;
    if (dbg_len < sizeof(dbg) - 256) {
      dstr("  part "); dnum((long)(i + 1)); dstr(" "); dstr(nm);
      dstr(" first="); dnum((long)*(u64 *)(e + 32));
      dstr(" last="); dnum((long)*(u64 *)(e + 40)); dstr("\n");
    }
    if (p_low_eq(nm, "userdata") && !g_ud_dev[0]) {
      int k = 0;
      while (disk[k]) { g_ud_dev[k] = disk[k]; k++; }
      char nb[12]; int nn = 0; int v = (int)i + 1;
      do { nb[nn++] = (char)('0' + v % 10); v /= 10; } while (v);
      while (nn) g_ud_dev[k++] = nb[--nn];
      g_ud_dev[k] = 0;
    }
    if (p_low_eq(nm, "logdump") && !g_ld_dev[0]) {
      int k = 0;
      while (disk[k]) { g_ld_dev[k] = disk[k]; k++; }
      char nb[12]; int nn = 0; int v = (int)i + 1;
      do { nb[nn++] = (char)('0' + v % 10); v /= 10; } while (v);
      while (nn) g_ld_dev[k++] = nb[--nn];
      g_ld_dev[k] = 0;
    }
  }
  x_close(fd);
}
static void p_userdata_test(const char *dev) {
  dstr("== userdata test "); dstr(dev); dstr(" (read-only, no writes)\n");
  long fd = x_open(dev, O_RDWR);
  dstr("open_rw r="); dnum(fd); dstr("\n");
  if (fd < 0) return;
  long sz = sc3(62 /* lseek */, fd, 0, 2 /* SEEK_END */);
  dstr("lseek_end r="); dnum(sz); dstr("\n");
  u8 b[2048];
  long r = x_pread(fd, b, 2048, 0);
  dstr("pread2048 r="); dnum(r); dstr("\n");
  if (r >= 16) {
    dstr("first8=");
    for (int i = 0; i < 8; i++) p_hexbyte(b[i]);
    dstr("\n");
    dstr("content: ");
    if (b[0] == 'W' && b[1] == 'E' && b[2] == 'F' && b[3] == 'S') dstr("wemfs-super\n");
    else if ((u8)b[1024] == 0x10 && (u8)b[1025] == 0x20 && (u8)b[1026] == 0xf5 && (u8)b[1027] == 0xf2) dstr("f2fs\n");
    else if ((u8)b[1080] == 0x53 && (u8)b[1081] == 0xef) dstr("ext4\n");
    else dstr("unknown/blank\n");
  }
  x_close(fd);
}
static void p_dump_dmesg(void) {
  long n = sc3(116 /* syslog */, 3 /* READ_ALL */, (long)g_dmesg_buf, (long)sizeof(g_dmesg_buf));
  dstr("== dmesg (syslog r="); dnum(n); dstr(")\n");
  if (n <= 0) return;
  int used = (int)dbg_len;
  int avail = (int)sizeof(dbg) - used - 64;
  if (avail < 2048) return;
  int take = (int)n;
  if (take > avail) take = avail;
  if (take > n) take = (int)n;
  p_sanitize(g_dmesg_buf + ((int)n - take), take, take);
}
static void p_probe_main(void) {
  long rm1 = x_mount("devtmpfs", "/dev", "devtmpfs", 0, 0);
  long rm2 = x_mount("proc", "/proc", "proc", 0, 0);
  long rm3 = x_mount("sysfs", "/sys", "sysfs", 0, 0);
  const char *led = find_led();
  led_blink(led, 2);
  dstr("== wem-probe P3.1 (read-only probe; never writes userdata) ==\n");
  dstr("mount devtmpfs="); dnum(rm1); dstr(" proc="); dnum(rm2); dstr(" sysfs="); dnum(rm3); dstr("\n");
  dstr("led="); dstr(led ? led : "(none)"); dstr("\n");
  p_dump_text("cmdline", "/proc/cmdline", 1024);
  p_dump_text("version", "/proc/version", 512);
  p_list_dir_buf("/dev", "dev", 48, 0, 0);
  p_list_dir_buf("/dev/block", "dev/block", 48, 0, 0);
  p_dump_text("partitions", "/proc/partitions", 3000);
  p_list_dir_buf("/sys/class/leds", "leds", 16, 0, 0);
  p_list_dir_buf("/sys/class/backlight", "backlight", 16, 0, 0);
  p_list_dir_buf("/sys/class/power_supply", "power_supply", 16, 0, 0);
  p_dump_text("bat_capacity", "/sys/class/power_supply/battery/capacity", 64);
  p_dump_text("bat_status", "/sys/class/power_supply/battery/status", 64);

  /* 进入块设备探测：LED 常亮；若此后 LED 一直常亮无变化 = 卡在块设备 I/O */
  led_steady(led, "255");
  p_dump_text("uptime", "/proc/uptime", 64);
  const char *disks[8] = {"/dev/sda", "/dev/sdb", "/dev/sdc", "/dev/sdd",
                          "/dev/sde", "/dev/sdf", "/dev/vda", "/dev/vdb"};
  for (int i = 0; i < 8; i++) p_disk_probe(disks[i]);
  if (g_ud_dev[0]) p_userdata_test(g_ud_dev);
  else dstr("== userdata: GPT 中未找到名为 userdata 的分区 ==\n");

  /* 上一次启动留下的 pstore / ramoops（内核 panic 回溯最可能在这里）。
   * 先挂载 pstore 文件系统再读，否则 /sys/fs/pstore 是空目录什么也拿不到 */
  x_mount("pstore", "/sys/fs/pstore", "pstore", 0, 0);
  p_dump_dir_files("/sys/fs/pstore", 6, 6000);
  p_dump_dmesg();

  flush_debug_to_logdump();
  int ok = 0;
  if (g_ld_dev[0]) {
    long fd = x_open(g_ld_dev, O_RDONLY);
    if (fd >= 0) {
      char chk[16];
      long r = x_pread(fd, chk, 16, 0);
      x_close(fd);
      ok = (r == 16 && chk[0] == 'W' && chk[1] == 'E' && chk[2] == 'M' && chk[3] == 'L');
    }
  }
  if (ok) { led_blink(led, 2); led_steady(led, "255"); }
  else { led_blink(led, 3); led_steady(led, "0"); }
}
void _start(void) {
  p_probe_main();
  for (;;) sleep_ms(1000);
}
