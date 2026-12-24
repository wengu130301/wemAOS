/* 主机端单测：p3/battery.h 的路径扫描/解析逻辑（用临时目录模拟 sysfs）
 * 编译运行：clang -O2 -I p3 p3/host/battery_test.c -o /tmp/batt_test && /tmp/batt_test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32;
typedef unsigned long long u64; typedef long long i64;
#ifndef O_RDONLY
#define O_RDONLY 0
#endif
static char g_dbg[4096]; static int g_dbg_n;
static void dstr(const char *s) { while (*s && g_dbg_n < 4000) g_dbg[g_dbg_n++] = *s++; g_dbg[g_dbg_n] = 0; }
static void dnum(long v) { char b[32]; snprintf(b, sizeof(b), "%ld", v); dstr(b); }
static long x_open(const char *p, int flags) { (void)flags; return open(p, O_RDONLY); }
static long x_read(long fd, void *buf, long n) { return read((int)fd, buf, (size_t)n); }
static long x_close(long fd) { return close((int)fd); }
/* 用 opendir/readdir 模拟 getdents64：每个 fd 一次把所有目录项打包成 linux_dirent64 */
struct slot { int fd; int used; };
static struct slot g_slots[8];
static long host_getdents(long fd, void *buf, long n) {
  int si = -1;
  for (int i = 0; i < 8; i++) if (g_slots[i].used && g_slots[i].fd == (int)fd) { si = i; break; }
  if (si < 0) {
    int dupfd = dup((int)fd);
    DIR *d = fdopendir(dupfd);
    if (!d) return -1;
    long off = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
      int nl = (int)strlen(e->d_name) + 1;
      int rl = (19 + nl + 7) & ~7;
      if (off + rl > n) break;
      u8 *r = (u8 *)buf + off;
      memset(r, 0, (size_t)rl);
      *(u16 *)(r + 16) = (u16)rl;
      r[18] = 4;
      memcpy(r + 19, e->d_name, (size_t)nl);
      off += rl;
    }
    closedir(d);
    return off;
  }
  return 0;
}
#define BATT_GETDENTS(fd, buf, n) host_getdents((long)(fd), (void *)(buf), (long)(n))
static char g_root[256];
#define BATT_SYSFS g_root
#include "battery.h"

static int fails = 0;
static void mkfile(const char *rel, const char *content) {
  char p[512]; snprintf(p, sizeof(p), "%s/%s", g_root, rel);
  char dir[512]; snprintf(dir, sizeof(dir), "%s", p);
  char *sl = strrchr(dir, '/'); if (sl) { *sl = 0; mkdir(dir, 0755); }
  /* 可能有多层 */
  for (char *q = dir + strlen(g_root) + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(dir, 0755); *q = '/'; }
  FILE *f = fopen(p, "wb"); if (!f) { perror(p); exit(1); }
  fputs(content, f); fclose(f);
}
static void mkdirs(const char *rel) {
  char p[512]; snprintf(p, sizeof(p), "%s", rel);
  char cmd[600]; snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", p, p);
  if (system(cmd) != 0) exit(1);
  snprintf(g_root, sizeof(g_root), "%s", rel);
}
static void expect(const char *name, int ep, int ec) {
  int p = 0, c = 0;
  g_dbg_n = 0; g_dbg[0] = 0;
  hw_battery(&p, &c);
  int ok = (p == ep && c == ec);
  printf("[%s] %-34s pct=%d chg=%d (expect %d,%d) %s\n", ok ? " OK " : "FAIL", name, p, c, ep, ec, g_dbg);
  if (!ok) fails++;
}
int main(void) {
  mkdirs("/tmp/wem_batt_t1");
  mkfile("battery/capacity", "76\n"); mkfile("battery/status", "Charging\n");
  mkfile("usb/online", "1\n");
  expect("battery 76 Charging", 76, 1);

  mkdirs("/tmp/wem_batt_t2");
  mkfile("battery/capacity", "41\n"); mkfile("battery/status", "Discharging\n");
  mkfile("usb/online", "1\n");
  expect("Discharging + usb online", 41, 1);

  mkdirs("/tmp/wem_batt_t3");
  mkfile("battery/capacity", "41\n"); mkfile("battery/status", "Discharging\n");
  mkfile("usb/online", "0\n");
  expect("Discharging not charging", 41, 0);

  mkdirs("/tmp/wem_batt_t4");
  mkfile("usb/online", "1\n");
  mkfile("bms/capacity", "42\n"); mkfile("bms/status", "Full\n");
  expect("no battery node, bms 42 Full", 42, 1);

  mkdirs("/tmp/wem_batt_t5");
  mkfile("usb/online", "1\n");
  mkfile("battery/uevent", "POWER_SUPPLY_NAME=battery\nPOWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_CAPACITY=55\n");
  expect("capacity missing -> uevent 55", 55, 1);

  mkdirs("/tmp/wem_batt_t6");
  mkfile("usb/online", "1\n");
  mkfile("battery/capacity", "-1\n"); mkfile("battery/status", "Unknown\n");
  expect("capacity -1 -> not found", -1, 0);

  mkdirs("/tmp/wem_batt_t7");
  mkfile("usb/online", "1\n");
  mkfile("battery/capacity", "88\n"); mkfile("battery/status", "Not charging\n");
  mkfile("wireless/online", "1\n");
  expect("Not charging + wireless online", 88, 1);

  mkdirs("/tmp/wem_batt_t8");
  mkfile("usb/online", "1\n");
  mkfile("battery/capacity", "64\n"); mkfile("battery/charge_type", "Fast\n");
  expect("charge_type Fast", 64, 1);

  mkdirs("/tmp/wem_batt_t9");
  mkdir("/tmp/wem_batt_t9/usb", 0755);
  mkfile("usb/online", "0\n");
  expect("empty power_supply", -1, 0);

  printf("RESULT %s fails=%d\n", fails == 0 ? "PASS" : "FAIL", fails);
  return fails != 0;
}
