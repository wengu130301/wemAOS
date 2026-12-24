/* p3/battery.h — wemAOS P3.2 电量 / 充电状态读取（只读 sysfs，不依赖 libc）
 *
 * 真机上电量读不到的原因通常是：节点名不是 battery、capacity 暂未就绪（返回负值或空）、
 * 或充电状态不等于 Charing/Full。这里按「直读常见节点 → 扫 /sys/class/power_supply 目录」
 * 两条路找，每个节点先读 capacity，再读 uevent 兜底；充电判定再看 status 与 usb/ac/wireless online。
 * 第一次成功 / 失败会写一行日志（battery: ...），方便从 logdump 直接看到真机 sysfs 里有什么。
 *
 * 依赖（来自 p1/head.c 与 tail.c，已在其后包含）：
 *   x_open / x_read / x_close、sc3、SYS_getdents64、O_RDONLY、dstr、dnum
 */
#ifndef P3_BATTERY_H
#define P3_BATTERY_H

#ifndef BATT_GETDENTS
#define BATT_GETDENTS(fd, buf, n) sc3(SYS_getdents64, (long)(fd), (long)(buf), (long)(n))
#endif

#ifndef BATT_SYSFS
#define BATT_SYSFS "/sys/class/power_supply"
#endif
#define BATT_O_DIRECTORY 0x10000

struct batt_dirent64 {
  u64 d_ino;
  i64 d_off;
  u16 d_reclen;
  u8 d_type;
  char d_name[];
};

static int batt_cat(const char *path, char *buf, int cap) {
  long fd = x_open(path, O_RDONLY);
  if (fd < 0) return -1;
  long r = x_read(fd, buf, (long)(cap - 1));
  x_close(fd);
  if (r < 0) return -1;
  int n = (int)r;
  while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ' || buf[n - 1] == '\t')) n--;
  buf[n] = 0;
  return n;
}

static char batt_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

/* 不区分大小写：s 是否以 pre 开头 / 是否等于 word */
static int batt_starts(const char *s, const char *pre) {
  for (int i = 0; pre[i]; i++) {
    if (!s[i] || batt_lower(s[i]) != batt_lower(pre[i])) return 0;
  }
  return 1;
}
static int batt_is(const char *s, const char *word) {
  int n = 0;
  while (word[n]) n++;
  if (!batt_starts(s, word)) return 0;
  return s[n] == 0;
}

/* 拼接 <dir>/<suf> 到 out（cap>=160 足够） */
static void batt_path(char *out, int cap, const char *dir, const char *suf) {
  int k = 0;
  for (int i = 0; dir[i] && k < cap - 2; i++) out[k++] = dir[i];
  for (int i = 0; suf[i] && k < cap - 1; i++) out[k++] = suf[i];
  out[k] = 0;
}

/* 从文本里取第一个整数（允许前导空白/符号）；成功返回 1 */
static int batt_int(const char *s, int n, int *out) {
  int i = 0;
  while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n')) i++;
  int neg = 0;
  if (i < n && (s[i] == '-' || s[i] == '+')) { neg = (s[i] == '-'); i++; }
  int v = 0, any = 0;
  while (i < n && s[i] >= '0' && s[i] <= '9') {
    if (v < 100000) v = v * 10 + (s[i] - '0');
    any = 1;
    i++;
  }
  if (!any) return 0;
  *out = neg ? -v : v;
  return 1;
}

/* 在 uevent 文本里找 key=value 行（key 不区分大小写，value 写回 val） */
static int batt_uevent_find(const char *txt, int n, const char *key, char *val, int vcap) {
  int klen = 0;
  while (key[klen]) klen++;
  int pos = 0;
  while (pos < n) {
    int e = pos;
    while (e < n && txt[e] != '\n') e++;
    int len = e - pos;
    if (len > klen + 1 && txt[pos + klen] == '=') {
      int same = 1;
      for (int i = 0; i < klen; i++) {
        if (batt_lower(txt[pos + i]) != batt_lower(key[i])) { same = 0; break; }
      }
      if (same) {
        int m = len - klen - 1;
        if (m > vcap - 1) m = vcap - 1;
        for (int i = 0; i < m; i++) val[i] = txt[pos + klen + 1 + i];
        val[m] = 0;
        while (m > 0 && (val[m - 1] == '\r' || val[m - 1] == ' ')) val[--m] = 0;
        return 1;
      }
    }
    pos = e + 1;
  }
  return 0;
}

/* 根据 status / charge_type 文本判断是否在充电（"Discharging" 不算） */
static int batt_status_charging(const char *st) {
  if (batt_starts(st, "charg")) return 1;          /* Charging / Charging@… */
  if (batt_is(st, "full")) return 1;               /* Full */
  if (batt_starts(st, "fast") || batt_starts(st, "trickle") || batt_starts(st, "standard")) return 1;
  return 0;
}

/* 读节点目录：<dir>/capacity 优先，其次 <dir>/uevent；返回 1 表示拿到电量。
 * st_known 出参：status / charge_type / uevent STATUS 三者任一可读即为 1。
 * 用来区分「明确读到 Discharging」（应尊重）与「状态读不到」（才允许 online 兜底）。 */
static int batt_try_node(const char *dir, int *pct, int *chg, int *is_bat, int *st_known) {
  char path[160];
  char buf[512];
  int v = -1;
  int pct_ok = 0;
  int chg_ok = 0;
  int known = 0;

  batt_path(path, sizeof(path), dir, "/capacity");
  int n = batt_cat(path, buf, sizeof(buf));
  if (n > 0 && batt_int(buf, n, &v) && v >= 0 && v <= 100) pct_ok = 1;

  int un = -1;
  if (!pct_ok) {
    batt_path(path, sizeof(path), dir, "/uevent");
    un = batt_cat(path, buf, sizeof(buf));
    if (un > 0) {
      char val[48];
      if (batt_uevent_find(buf, un, "POWER_SUPPLY_CAPACITY", val, sizeof(val))) {
        int vl = 0;
        while (val[vl]) vl++;
        if (batt_int(val, vl, &v) && v >= 0 && v <= 100) pct_ok = 1;
      }
    }
  }
  if (!pct_ok) return 0;

  /* 充电状态：status → charge_type → uevent 的 STATUS */
  batt_path(path, sizeof(path), dir, "/status");
  n = batt_cat(path, buf, sizeof(buf));
  if (n > 0) {
    known = 1;
    if (batt_status_charging(buf)) chg_ok = 1;
  }
  if (!chg_ok) {
    batt_path(path, sizeof(path), dir, "/charge_type");
    n = batt_cat(path, buf, sizeof(buf));
    if (n > 0) {
      known = 1;
      if (batt_status_charging(buf)) chg_ok = 1;
    }
  }
  if (!chg_ok) {
    if (un < 0) {
      batt_path(path, sizeof(path), dir, "/uevent");
      un = batt_cat(path, buf, sizeof(buf));
    }
    if (un > 0) {
      char val[48];
      if (batt_uevent_find(buf, un, "POWER_SUPPLY_STATUS", val, sizeof(val))) {
        known = 1;
        if (batt_status_charging(val)) chg_ok = 1;
      }
    }
  }
  *pct = v;
  *chg = chg_ok;
  if (st_known) *st_known = known;
  if (is_bat) {
    const char *nm = dir;
    for (int i = 0; dir[i]; i++) if (dir[i] == '/') nm = dir + i + 1;
    *is_bat = batt_starts(nm, "batt") || batt_starts(nm, "bms") || batt_starts(nm, "battery");
  }
  return 1;
}

/* 任一充电输入在线（usb / ac / wireless / dc … 的 online=1）。
 * 不含 /pc_port/online 与 /usb_main/online：
 * 依据 qpnp-smb2.c:830-840，pc_port/online 只在
 *   typec_mode == POWER_SUPPLY_TYPEC_SOURCE_DEFAULT && real_charger_type == USB
 * 时为 1 —— SOURCE_DEFAULT 表示手机在对外供电（插 U盘/OTG），不是手机在充电。
 * 把它算作充电输入会让「插 U盘」必然误报「正在充电」。 */
static int batt_online_any(void) {
  static const char *inp[] = {
    "/usb/online", "/ac/online", "/wireless/online", "/main/online",
    "/parallel/online", "/dc/online",
  };
  char b[24], path[160];
  for (unsigned i = 0; i < sizeof(inp) / sizeof(inp[0]); i++) {
    batt_path(path, sizeof(path), BATT_SYSFS, inp[i]);
    int n = batt_cat(path, b, sizeof(b));
    int v = 0;
    if (n > 0 && batt_int(b, n, &v) && v > 0) return 1;
  }
  return 0;
}

static void hw_battery(int *pct, int *chg) {
  *pct = -1;
  *chg = 0;
  static int log_state = 0;   /* 0 未记 / 1 已记成功 / 2 已记失败 */
  char node[40];
  node[0] = 0;
  int found = 0;
  int v = -1, c = 0, isb = 0, sk = 0;

  /* 1) 常见节点名直读（battery 最优先） */
  static const char *names[] = {"battery", "bms", "battery_1", "main_battery", "fuelgauge"};
  for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]) && !found; i++) {
    char dir[120];
    batt_path(dir, sizeof(dir), BATT_SYSFS, "/");
    batt_path(dir, sizeof(dir), dir, names[i]);
    if (batt_try_node(dir, &v, &c, &isb, &sk)) {
      found = 1;
      int k = 0;
      while (names[i][k] && k < 39) { node[k] = names[i][k]; k++; }
      node[k] = 0;
    }
  }

  /* 2) 扫目录：拿到电量即记下；若先扫到非 battery/bms 节点先留着，继续找 battery 节点 */
  if (!found) {
    long fd = x_open(BATT_SYSFS, O_RDONLY | BATT_O_DIRECTORY);
    if (fd >= 0) {
      char dbuf[2048];
      int have_any = 0, any_v = -1, any_c = 0, any_sk = 0;
      char any_name[40];
      any_name[0] = 0;
      for (;;) {
        long n = BATT_GETDENTS(fd, dbuf, (long)sizeof(dbuf));
        if (n <= 0) break;
        long off = 0;
        while (off + 19 <= n) {
          struct batt_dirent64 *de = (struct batt_dirent64 *)(dbuf + off);
          if (de->d_reclen < 19) break;
          const char *nm = de->d_name;
          if (!(nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0)))) {
            char dir[120];
            batt_path(dir, sizeof(dir), BATT_SYSFS, "/");
            batt_path(dir, sizeof(dir), dir, nm);
            int tv = -1, tc = 0, tb = 0, tsk = 0;
            if (batt_try_node(dir, &tv, &tc, &tb, &tsk)) {
              if (tb) {
                found = 1;
                v = tv; c = tc; sk = tsk;
                int k = 0;
                while (nm[k] && k < 39) { node[k] = nm[k]; k++; }
                node[k] = 0;
                break;
              }
              if (!have_any) {
                have_any = 1; any_v = tv; any_c = tc; any_sk = tsk;
                int k = 0;
                while (nm[k] && k < 39) { any_name[k] = nm[k]; k++; }
                any_name[k] = 0;
              }
            }
          }
          off += de->d_reclen;
        }
        if (found) break;
      }
      x_close(fd);
      if (!found && have_any) {
        found = 1;
        v = any_v; c = any_c; sk = any_sk;
        int k = 0;
        while (any_name[k] && k < 39) { node[k] = any_name[k]; k++; }
        node[k] = 0;
      }
    }
  }

  if (found) {
    /* 只有在 status/charge_type/uevent STATUS 都读不到时，才用 online 兜底：
     * 无条件兜底会把明确读到的 "Discharging" 也改成充电中 ——
     * 配合 pc_port/online 在 SOURCE_DEFAULT 下为 1，
     * 插 U盘（手机对外供电）时必然误报「正在充电」。 */
    if (!c && !sk && batt_online_any()) {
      c = 1;
      dstr("battery: online fallback (status unreadable)\n");
    }
    *pct = v;
    *chg = c;
    if (log_state != 1) {
      log_state = 1;
      dstr("battery: pct="); dnum((long)v); dstr(" chg="); dnum((long)c);
      dstr(" st_known="); dnum((long)sk);
      dstr(" node="); dstr(node[0] ? node : "?"); dstr("\n");
    }
    return;
  }

  if (log_state == 0) {
    log_state = 2;
    dstr("battery: none (list "); dstr(BATT_SYSFS); dstr(":");
    long fd = x_open(BATT_SYSFS, O_RDONLY | BATT_O_DIRECTORY);
    if (fd < 0) {
      dstr(" open="); dnum(fd);
    } else {
      char dbuf[1024];
      for (;;) {
        long n = BATT_GETDENTS(fd, dbuf, (long)sizeof(dbuf));
        if (n <= 0) break;
        long off = 0;
        while (off + 19 <= n) {
          struct batt_dirent64 *de = (struct batt_dirent64 *)(dbuf + off);
          if (de->d_reclen < 19) break;
          const char *nm = de->d_name;
          if (!(nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0)))) {
            dstr(" "); dstr(nm);
          }
          off += de->d_reclen;
        }
      }
      x_close(fd);
    }
    dstr(")\n");
  }
}

#endif /* P3_BATTERY_H */
