/* wemAOS P3.3 设备端网络引导（纯 Linux syscall，无 libc）：
 *   - 通过 configfs 创建 USB NCM 网卡（内核 CONFIG_USB_CONFIGFS_NCM=y），或使用已有 eth/wlan 网卡
 *   - 内置极简 DHCP 客户端（discover/offer/request/ack）
 *   - ioctl 配置 IP/掩码/MTU，netlink 添加子网与默认路由
 * 主机端（WEM_HOST_BUILD）只提供空桩，联网由主机本机栈负责。
 * 所有函数失败都优雅返回，不阻塞启动（设备端在子进程里运行）。
 */
#ifndef P3_NET_NETDEV_H
#define P3_NET_NETDEV_H

#include "net_os.h"

typedef struct {
  char iface[16];
  u32 ip;      /* host order */
  u32 mask;
  u32 gw;
  u32 dns1;
  u32 dns2;
} nc_NetLink;

#ifndef WEM_HOST_BUILD

#define ND_SYS_openat 56
#define ND_SYS_socket 198
#define ND_SYS_bind 200
#define ND_SYS_setsockopt 208
#define ND_SYS_mkdirat 34
#define ND_SYS_symlinkat 36
#define ND_SYS_getdents64 61
#define ND_SYS_ioctl 29
#define ND_SYS_mount 40
#define ND_SYS_sendto 206
#define ND_SYS_recvfrom 207
#define ND_SYS_socket_n 198

struct nd_ifreq { char name[16]; u8 data[24]; };
struct nd_nladdr { u16 family; u16 port; u32 addr; u8 zero[8]; };
struct nd_dhcp {
  u8 op, htype, hlen, hops;
  u32 xid;
  u16 secs, flags;
  u32 ciaddr, yiaddr, siaddr, giaddr;
  u8 chaddr[16];
  u8 sname[64];
  u8 file[128];
  u32 magic;
  u8 opt[128];
};
struct nd_rtattr { u16 len; u16 type; };
struct nd_nlmsghdr { u32 len; u16 type; u16 flags; u32 seq; u32 pid; };
struct nd_rtmsg {
  u8 family, dst_len, src_len, tos, table, protocol, scope, type;
  u32 flags;
};
struct nd_sockaddr_nl { u16 family; u16 pad; u32 pid; u32 groups; };

static int nd_slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }
static void nd_scopy(char *d, const char *s, int cap) {
  int i = 0;
  if (!d || cap <= 0) return;
  while (s && s[i] && i < cap - 1) { d[i] = s[i]; i++; }
  d[i] = 0;
}
/* 打开目录：本机 arm64 的 O_DIRECTORY=040000，而 0200000 是 O_DIRECT，
 * sysfs/configfs 目录带它打开会 EINVAL。统一用普通 O_RDONLY 打开再 getdents64，
 * 失败时回退一次，并把成功组合缓存下来。 */
static int g_nd_dir_flags = -1;
static long nd_open_dir(const char *path) {
  static const long fl[] = {
    (long)(O_RDONLY | O_CLOEXEC),
    (long)(O_RDONLY)
  };
  if (g_nd_dir_flags >= 0) {
    long fd = sc6(SYS_openat, AT_FDCWD, (long)path, fl[g_nd_dir_flags], 0, 0, 0);
    if (fd >= 0) return fd;
  }
  for (int i = 0; i < 2; i++) {
    long fd = sc6(SYS_openat, AT_FDCWD, (long)path, fl[i], 0, 0, 0);
    if (fd >= 0) { g_nd_dir_flags = i; return fd; }
  }
  return -1;
}
static int nd_path_exists(const char *path) {
  long fd = sc6(SYS_openat, AT_FDCWD, (long)path, O_RDONLY | O_CLOEXEC, 0, 0, 0);
  if (fd >= 0) { sc6(SYS_close, fd, 0, 0, 0, 0, 0); return 1; }
  return 0;
}
/* 写 sysfs：成功返回 0，失败返回负 errno。
 * 统一返回 -1 会让「权限拒绝 / 节点不存在 / 值非法」在日志里长得一样，
 * 角色切换问题排查不出。 */
static int nd_write_file(const char *path, const char *val) {
  long fd = sc6(ND_SYS_openat, AT_FDCWD, (long)path, O_WRONLY | O_CLOEXEC, 0, 0, 0);
  if (fd < 0) return (int)fd;
  long r = sc6(SYS_write, fd, (long)val, (long)nd_slen(val), 0, 0, 0);
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  return r < 0 ? (int)r : 0;
}
static int nd_mkdir(const char *path) {
  long r = sc6(ND_SYS_mkdirat, AT_FDCWD, (long)path, 0755, 0, 0, 0);
  return r == 0 || r == -17 ? 0 : -1;
}
static int nd_read_file(const char *path, char *out, int cap) {
  long fd = sc6(SYS_openat, AT_FDCWD, (long)path, O_RDONLY | O_CLOEXEC, 0, 0, 0);
  if (fd < 0) return -1;
  long r = sc6(SYS_read, fd, (long)out, cap - 1, 0, 0, 0);
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  if (r < 0) return -1;
  out[r] = 0;
  return (int)r;
}
/* 目录首项名字（跳过 . 和 ..），成功返回 1 */
static int nd_dir_first(const char *dir, char *out, int cap) {
  long fd = sc6(SYS_openat, AT_FDCWD, (long)dir, O_RDONLY | O_CLOEXEC, 0, 0, 0);
  if (fd < 0) return 0;
  u8 buf[1024];
  int found = 0;
  for (;;) {
    long n = sc6(ND_SYS_getdents64, fd, (long)buf, (long)sizeof(buf), 0, 0, 0);
    if (n <= 0) break;
    long off = 0;
    while (off < n) {
      u8 *d = buf + off;
      u16 rl = (u16)(d[16] | (d[17] << 8));
      if (rl < 20) break;
      const char *nm = (const char *)(d + 19);
      if (!(nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0)))) {
        int k = 0;
        while (nm[k] && k < cap - 1) { out[k] = nm[k]; k++; }
        out[k] = 0;
        found = 1;
        break;
      }
      off += rl;
    }
    if (found) break;
  }
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  return found;
}
static int nd_if_exists(const char *name) {
  char p[96];
  int n = 0;
  const char *pre = "/sys/class/net/";
  while (*pre) p[n++] = *pre++;
  while (*name) p[n++] = *name++;
  p[n] = 0;
  return nd_path_exists(p);
}
static int nd_iface_has_ip(const char *name) {
  char p[128];
  int n = 0;
  const char *a = "/sys/class/net/";
  while (*a) p[n++] = *a++;
  while (*name) p[n++] = *name++;
  const char *b = "/address";
  while (*b) p[n++] = *b++;
  p[n] = 0;
  char tmp[32];
  if (nd_read_file(p, tmp, sizeof(tmp)) < 0) return 0;
  for (int i = 0; tmp[i]; i++) if (tmp[i] != '0' && tmp[i] != ':' && tmp[i] != '\n' && tmp[i] != '\r') return 1;
  return 0;
}
static int nd_read_mac(const char *iface, u8 mac[6]) {
  char p[128];
  int n = 0;
  const char *a = "/sys/class/net/";
  while (*a) p[n++] = *a++;
  while (*iface) p[n++] = *iface++;
  const char *b = "/address";
  while (*b) p[n++] = *b++;
  p[n] = 0;
  char tmp[40];
  if (nd_read_file(p, tmp, sizeof(tmp)) < 0) return -1;
  int v = 0, hi = 1, k = 0;
  for (int i = 0; tmp[i] && tmp[i] != '\n' && k < 6; i++) {
    char c = tmp[i];
    int d = -1;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    if (d < 0) { if (c == ':' && !hi) { mac[k++] = (u8)v; v = 0; hi = 1; } continue; }
    if (hi) { v = d << 4; hi = 0; } else { v |= d; mac[k++] = (u8)v; v = 0; hi = 1; }
  }
  return k == 6 ? 0 : -1;
}

/* P3.5 加固：
 *  - 没有 /sys/class/udc 控制器（或 configfs 不可用）时直接失败，不建目录；
 *  - 已有 wem0 且已绑定 UDC 时直接复用，不重写运行中的 gadget 属性；
 *  - 已有 wem0 未绑定只补写 UDC（每进程最多尝试一次）；
 *  - 写 UDC 失败返回错误，不反复重试避免和内核 USB 驱动抢状态；
 *  - UDC 优先选与 cmdline androidboot.usbcontroller 一致的 a600000.dwc3（外设口），
 *    避免误绑到另一个 dwc3 控制器（a800000 host 口）触发内核异常；
 *  - 未检测到 USB 供电（没插线/只是充电器）时不创建 gadget，直接失败并给出提示。 */

/* 有任一充电输入在线（与 battery.h 同一套节点）；节点都不存在时返回 1（无法判断，放行）。
 * 插 Mac 做数据共享时 usb/online 可能为 0（PC 口电流协商/慢充），
 * 直接跳过 gadget 会让「USB 共享也不行」。故 UDC 存在即放行，VBUS 仅作日志。 */
static int nd_usb_host_present(void) {
  static const char *cands[] = {
    "/sys/class/power_supply/usb/online",
    "/sys/class/power_supply/pc_port/online",
    "/sys/class/power_supply/usb_main/online",
    "/sys/class/power_supply/main/online",
    "/sys/class/power_supply/ac/online",
    "/sys/class/power_supply/wireless/online",
    0
  };
  int saw_node = 0, on = 0;
  for (int i = 0; cands[i]; i++) {
    char v[8];
    if (nd_read_file(cands[i], v, sizeof(v)) < 0) continue;
    saw_node = 1;
    if (v[0] == '1') on = 1;
  }
  if (!saw_node) return 1;
  if (on) return 1;
  /* 全部节点为 0：只要 UDC 在就放行（Mac 数据线不一定是「充电」语义） */
  dstr("nd: vbus offline but try gadget anyway\n");
  return 1;
}
/* 把 dwc3 切到外设（device/UFP）模式：插 Mac 做网络共享时手机必须是 gadget 端。
 * 本内核 dual_role_usb 只有 mode 恒可写（ABI 文档：mode 写 dfp/ufp；
 * power_role / data_role 在对端无 PD 时只读；usb_role 类不存在），
 * 写其它路径全部被拒 —— UDC r==-2 有一部分来自这里。
 * 只写 mode=ufp，且先读后写：已是 ufp 就不写，避免无谓的 CC 重连。 */
static void nd_force_device_role(void) {
  static const char *mode = "/sys/class/dual_role_usb/otg_default/mode";
  char cur[32];
  if (nd_read_file(mode, cur, (int)sizeof(cur)) >= 0 &&
      cur[0] == 'u' && cur[1] == 'f' && cur[2] == 'p') {
    dstr("nd: mode already ufp\n");
    return;
  }
  int r = nd_write_file(mode, "ufp");
  dstr("nd: write mode=ufp r=");
  dnum(r);
  dstr("\n");
}

/* 选 UDC：优先名字含 a600000（设备树 usb@a600000 外设口），否则取第一个 */
static int nd_udc_pick(char *out, int cap) {
  long fd = nd_open_dir("/sys/class/udc");
  if (fd < 0) return 0;
  u8 buf[1024];
  int got = 0, got_pref = 0;
  for (;;) {
    long n = sc6(ND_SYS_getdents64, fd, (long)buf, (long)sizeof(buf), 0, 0, 0);
    if (n <= 0) break;
    long off = 0;
    while (off < n) {
      u8 *d = buf + off;
      u16 rl = (u16)(d[16] | (d[17] << 8));
      if (rl < 20) break;
      const char *nm = (const char *)(d + 19);
      if (nm[0] != '.' && nm[0]) {
        int pref = 0;
        for (int i = 0; nm[i]; i++) {
          if (nm[i] == 'a' && nm[i + 1] == '6' && nm[i + 2] == '0' && nm[i + 3] == '0' &&
              nm[i + 4] == '0' && nm[i + 5] == '0') { pref = 1; break; }
        }
        if (pref || !got) {
          int k = 0;
          while (nm[k] && k < cap - 1) { out[k] = nm[k]; k++; }
          out[k] = 0;
          got = 1;
          if (pref) { got_pref = 1; break; }
        }
      }
      off += rl;
    }
    if (got_pref) break;
  }
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  return got;
}
static int nd_udc_ready(void) {
  if (!nd_path_exists("/sys/class/udc")) return 0;
  char u[64];
  return nd_udc_pick(u, sizeof(u));
}
static int nd_gadget_udc_bound(void) {
  char tmp[64];
  if (nd_read_file("/sys/kernel/config/usb_gadget/wem0/UDC", tmp, sizeof(tmp)) < 0) return 0;
  for (int i = 0; tmp[i]; i++) if (tmp[i] != '\n' && tmp[i] != ' ' && tmp[i] != '\r' && tmp[i] != 0) return 1;
  return 0;
}
/* ---- UDC 互斥 -------------------------------------------------------
 * wsc（FunctionFS 原始 USB）和 USB 联网（NCM）共用同一个 dwc3 UDC，二者互斥。
 * 真机事故：USB 联网没关就点「启动 wsc」，wsc 会照常建 configfs gadget、挂
 * functionfs、写描述符，最后写 UDC 才被内核拒（-EBUSY），随后在半成品状态下
 * 拆 ep0 —— 直接内核 panic 重启。所以两条路径都必须在**动手之前**先确认
 * UDC 没被别的 gadget 占着，占着就什么都不做、只报错。 */
static int nd_gadget_dir_bound(const char *gdir) {
  char p[192];
  int n = 0;
  const char *a = "/sys/kernel/config/usb_gadget/";
  while (*a && n < 150) p[n++] = *a++;
  for (int i = 0; gdir[i] && n < 172; i++) p[n++] = gdir[i];
  const char *b = "/UDC";
  while (*b && n < 188) p[n++] = *b++;
  p[n] = 0;
  char tmp[64];
  if (nd_read_file(p, tmp, sizeof(tmp)) < 0) return 0;
  for (int i = 0; tmp[i]; i++)
    if (tmp[i] != '\n' && tmp[i] != ' ' && tmp[i] != '\r' && tmp[i] != 0) return 1;
  return 0;
}
/* 除 self 外，是否有任一 configfs gadget 已经绑着 UDC。configfs 没挂载时返回 0。 */
static int nd_udc_taken_by_other(const char *self) {
  long fd = nd_open_dir("/sys/kernel/config/usb_gadget");
  if (fd < 0) return 0;
  u8 buf[1024];
  int busy = 0;
  for (;;) {
    long n = sc6(ND_SYS_getdents64, fd, (long)buf, (long)sizeof(buf), 0, 0, 0);
    if (n <= 0) break;
    long off = 0;
    while (off < n) {
      u8 *d = buf + off;
      u16 rl = (u16)(d[16] | (d[17] << 8));
      if (rl < 20) break;
      const char *nm = (const char *)(d + 19);
      off += rl;
      if (nm[0] == '.') continue;
      int same = 1;
      for (int i = 0; ; i++) {
        if (self[i] != nm[i]) { same = 0; break; }
        if (!self[i]) break;
      }
      if (same) continue;
      if (nd_gadget_dir_bound(nm)) {
        dstr("nd: UDC busy, held by gadget "); dstr(nm); dstr("\n");
        busy = 1;
        break;
      }
    }
    if (busy) break;
  }
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  return busy;
}
static void nd_dump_udc_diag(void); /* P3.10 诊断（定义在后） */
static int nd_udc_bind_once(void) {
  char udc[64];
  if (!nd_udc_pick(udc, sizeof(udc))) return -1;
  /* 绑定前确认 UDC 的 state 文件可读（说明网关/UDC 驱动已注册完成） */
  char sp[128];
  int n = 0;
  const char *a = "/sys/class/udc/";
  while (*a) sp[n++] = *a++;
  for (int i = 0; udc[i] && n < 110; i++) sp[n++] = udc[i];
  const char *b = "/state";
  while (*b) sp[n++] = *b++;
  sp[n] = 0;
  char st[32];
  if (nd_read_file(sp, st, sizeof(st)) < 0) {
    dstr("nd: udc state missing\n");
    nd_dump_udc_diag();
    return -1;
  }
  dstr("nd: bind UDC "); dstr(udc); dstr(" (wem0)\n");
  if (nd_write_file("/sys/kernel/config/usb_gadget/wem0/UDC", udc) != 0) {
    dstr("nd: write UDC failed udc="); dstr(udc); dstr("\n");
    nd_dump_udc_diag();
    return -1;
  }
  return 0;
}
/* 诊断——把 /sys/class/udc 与 dual_role 现状写进 dbg（随 logdump 落盘），
 * 含 mode（本内核唯一恒可写的角色入口）。usb_role / typec 两条路径本内核不存在，
 * 保留是为了让日志里出现 (missing)，作为「该类不存在」的现场证据。 */
static void nd_dump_udc_diag(void) {
  static const char *ps[] = {
    "/sys/class/udc", "/sys/class/dual_role_usb/otg_default/mode",
    "/sys/class/dual_role_usb/otg_default/supported_modes",
    "/sys/class/dual_role_usb/otg_default/data_role",
    "/sys/class/dual_role_usb/otg_default/power_role",
    "/sys/class/usb_role/a600000.dwc3/role",
    "/sys/devices/platform/soc/a600000.dwc3/usb_role/role",
    "/sys/class/typec/port0/data_role", "/sys/class/typec/port0/power_role",
    0
  };
  for (int i = 0; ps[i]; i++) {
    char v[64];
    dstr("nd: diag "); dstr(ps[i]); dstr(" = ");
    if (nd_read_file(ps[i], v, sizeof(v)) >= 0) dstr(v[0] ? v : "(empty)");
    else dstr("(missing)");
    dstr("\n");
  }
  /* 列出 /sys/class/udc 下的条目名 */
  long fd = nd_open_dir("/sys/class/udc");
  if (fd >= 0) {
    u8 buf[512];
    dstr("nd: udc entries:");
    for (;;) {
      long n = sc6(ND_SYS_getdents64, fd, (long)buf, (long)sizeof(buf), 0, 0, 0);
      if (n <= 0) break;
      long off = 0;
      while (off < n) {
        u8 *d = buf + off;
        u16 rl = (u16)(d[16] | (d[17] << 8));
        if (rl < 20) break;
        const char *nm = (const char *)(d + 19);
        if (nm[0] && nm[0] != '.') { dstr(" "); dstr(nm); }
        off += rl;
      }
    }
    dstr("\n");
    sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  } else {
    dstr("nd: udc entries: (no /sys/class/udc)\n");
  }
}
/* 关键步骤失败一律中止并返回 -1：半成品 gadget（缺 functions/ncm.usb0 或 symlink）
 * 绝不能去写 UDC，否则内核在 bind 复合 gadget 时行为不可预期。 */
static int nd_ncm_fail(const char *what, int r) {
  dstr("nd: ncm "); dstr(what); dstr(" failed r="); dnum(r); dstr("\n");
  return -1;
}
static int nd_create_ncm_gadget(void) {
  static int s_tried = 0;
  nd_mkdir("/sys/kernel/config");
  int cfm = (int)sc6(ND_SYS_mount, (long)"configfs", (long)"/sys/kernel/config", (long)"configfs", 0, 0, 0);
  if (cfm != 0 && cfm != -16) return nd_ncm_fail("mount configfs", cfm);
  /* wsc 还占着 UDC 时一律不碰 gadget：见 nd_udc_taken_by_other 的事故说明。 */
  if (nd_udc_taken_by_other("wem0")) {
    dstr("nd: UDC 已被其他 gadget（wsc）占用，拒绝创建 NCM\n");
    return -7;
  }
  if (!nd_udc_ready()) {
    /* 角色切换是异步的（extcon/PD 协商），UDC 注册可能滞后——先等 2s 再判死 */
    for (int t = 0; t < 20 && !nd_udc_ready(); t++) {
      if (t % 5 == 4) nd_force_device_role();
      sleep_ms(100);
    }
  }
  if (!nd_udc_ready()) {
    dstr("nd: no /sys/class/udc controller\n");
    nd_dump_udc_diag();
    return -1;
  }
  const char *base = "/sys/kernel/config/usb_gadget/wem0";
  const char *fn = "/sys/kernel/config/usb_gadget/wem0/functions/ncm.usb0";
  const char *link = "/sys/kernel/config/usb_gadget/wem0/configs/c.1/ncm.usb0";
  if (nd_path_exists(base)) {
    /* 已存在：先检查 NCM 功能链是否完整（上次半途失败可能缺 symlink），缺了补建 */
    if (!nd_path_exists(fn) && nd_mkdir(fn) != 0)
      return nd_ncm_fail("mkdir functions/ncm.usb0", -1);
    if (!nd_path_exists(link)) {
      int sr = (int)sc6(ND_SYS_symlinkat, (long)fn, AT_FDCWD, (long)link, 0, 0, 0);
      if (sr != 0) return nd_ncm_fail("symlink ncm.usb0", sr);
    }
    /* 已绑定 → 复用；未绑定 → 只补一次 UDC */
    if (nd_gadget_udc_bound()) return 0;
    if (s_tried) return -1;
    s_tried = 1;
    nd_force_device_role();
    return nd_udc_bind_once();
  }
  if (nd_mkdir(base) != 0) return nd_ncm_fail("mkdir wem0", -1);
  if (nd_write_file("/sys/kernel/config/usb_gadget/wem0/idVendor", "0x1d6b") != 0)
    return nd_ncm_fail("write idVendor", -1);
  if (nd_write_file("/sys/kernel/config/usb_gadget/wem0/idProduct", "0x0104") != 0)
    return nd_ncm_fail("write idProduct", -1);
  if (nd_write_file("/sys/kernel/config/usb_gadget/wem0/bcdDevice", "0x0100") != 0)
    return nd_ncm_fail("write bcdDevice", -1);
  if (nd_write_file("/sys/kernel/config/usb_gadget/wem0/bcdUSB", "0x0200") != 0)
    return nd_ncm_fail("write bcdUSB", -1);
  if (nd_mkdir("/sys/kernel/config/usb_gadget/wem0/strings") != 0) return nd_ncm_fail("mkdir strings", -1);
  if (nd_mkdir("/sys/kernel/config/usb_gadget/wem0/strings/0x409") != 0) return nd_ncm_fail("mkdir strings/0x409", -1);
  if (nd_write_file("/sys/kernel/config/usb_gadget/wem0/strings/0x409/serialnumber", "wemAOS0001") != 0)
    return nd_ncm_fail("write serialnumber", -1);
  if (nd_write_file("/sys/kernel/config/usb_gadget/wem0/strings/0x409/manufacturer", "wemAOS") != 0)
    return nd_ncm_fail("write manufacturer", -1);
  if (nd_write_file("/sys/kernel/config/usb_gadget/wem0/strings/0x409/product", "wemAOS USB Network") != 0)
    return nd_ncm_fail("write product", -1);
  if (nd_mkdir("/sys/kernel/config/usb_gadget/wem0/configs") != 0) return nd_ncm_fail("mkdir configs", -1);
  if (nd_mkdir("/sys/kernel/config/usb_gadget/wem0/configs/c.1") != 0) return nd_ncm_fail("mkdir configs/c.1", -1);
  if (nd_mkdir("/sys/kernel/config/usb_gadget/wem0/configs/c.1/strings") != 0)
    return nd_ncm_fail("mkdir config strings", -1);
  if (nd_mkdir("/sys/kernel/config/usb_gadget/wem0/configs/c.1/strings/0x409") != 0)
    return nd_ncm_fail("mkdir config strings/0x409", -1);
  if (nd_write_file("/sys/kernel/config/usb_gadget/wem0/configs/c.1/strings/0x409/configuration", "wemAOS Network") != 0)
    return nd_ncm_fail("write configuration", -1);
  if (nd_mkdir("/sys/kernel/config/usb_gadget/wem0/functions") != 0)
    return nd_ncm_fail("mkdir functions", -1);
  if (nd_mkdir(fn) != 0) return nd_ncm_fail("mkdir functions/ncm.usb0", -1);
  int sr = (int)sc6(ND_SYS_symlinkat, (long)fn, AT_FDCWD, (long)link, 0, 0, 0);
  if (sr != 0) return nd_ncm_fail("symlink ncm.usb0", sr);
  nd_force_device_role();
  s_tried = 1;
  return nd_udc_bind_once();
}

/* ------------------------------------------------------------ ioctl / netlink 工具 */
static int nd_cfg_socket(void) { return (int)sc6(ND_SYS_socket, 2 /*AF_INET*/, 2 /*SOCK_DGRAM*/, 0, 0, 0, 0); }
static u32 nd_bswap32(u32 v) { return ((v & 0xffu) << 24) | ((v & 0xff00u) << 8) | ((v >> 8) & 0xff00u) | ((v >> 24) & 0xffu); }
static int nd_set_ip(int fd, const char *iface, unsigned long req, u32 ip_host) {
  struct nd_ifreq ifr;
  for (int i = 0; i < (int)sizeof(ifr); i++) ((u8 *)&ifr)[i] = 0;
  int n = 0;
  while (iface[n] && n < 15) { ifr.name[n] = iface[n]; n++; }
  ifr.data[0] = 2; ifr.data[1] = 0; /* AF_INET */
  u32 be = nd_bswap32(ip_host);
  for (int i = 0; i < 4; i++) ifr.data[4 + i] = (u8)(be >> (i * 8));
  long r = sc6(ND_SYS_ioctl, fd, (long)req, (long)&ifr, 0, 0, 0);
  return r < 0 ? -1 : 0;
}
static int nd_set_mtu(int fd, const char *iface, int mtu) {
  struct nd_ifreq ifr;
  for (int i = 0; i < (int)sizeof(ifr); i++) ((u8 *)&ifr)[i] = 0;
  int n = 0;
  while (iface[n] && n < 15) { ifr.name[n] = iface[n]; n++; }
  ifr.data[0] = (u8)(mtu & 0xff); ifr.data[1] = (u8)((mtu >> 8) & 0xff);
  ifr.data[2] = (u8)((mtu >> 16) & 0xff); ifr.data[3] = (u8)((mtu >> 24) & 0xff);
  return sc6(ND_SYS_ioctl, fd, 0x8922, (long)&ifr, 0, 0, 0) < 0 ? -1 : 0;
}
static int nd_set_up(int fd, const char *iface) {
  struct nd_ifreq ifr;
  for (int i = 0; i < (int)sizeof(ifr); i++) ((u8 *)&ifr)[i] = 0;
  int n = 0;
  while (iface[n] && n < 15) { ifr.name[n] = iface[n]; n++; }
  if (sc6(ND_SYS_ioctl, fd, 0x8913 /*SIOCGIFFLAGS*/, (long)&ifr, 0, 0, 0) < 0) return -1;
  u16 fl = (u16)(ifr.data[0] | (ifr.data[1] << 8));
  fl |= 0x0001 | 0x0040; /* IFF_UP | IFF_RUNNING */
  ifr.data[0] = (u8)(fl & 0xff); ifr.data[1] = (u8)(fl >> 8);
  return sc6(ND_SYS_ioctl, fd, 0x8914 /*SIOCSIFFLAGS*/, (long)&ifr, 0, 0, 0) < 0 ? -1 : 0;
}
static int nd_ifindex(const char *iface) {
  struct nd_ifreq ifr;
  for (int i = 0; i < (int)sizeof(ifr); i++) ((u8 *)&ifr)[i] = 0;
  int n = 0;
  while (iface[n] && n < 15) { ifr.name[n] = iface[n]; n++; }
  int fd = nd_cfg_socket();
  if (fd < 0) return 0;
  long r = sc6(ND_SYS_ioctl, fd, 0x8933 /*SIOCGIFINDEX*/, (long)&ifr, 0, 0, 0);
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  if (r < 0) return 0;
  return (int)(ifr.data[0] | (ifr.data[1] << 8) | (ifr.data[2] << 16) | (ifr.data[3] << 24));
}
static int nd_mask_bits(u32 mask) {
  int b = 0;
  for (int i = 31; i >= 0; i--) { if (mask & (1u << i)) b++; else break; }
  return b;
}
/* netlink 添加路由（dst_len=0 表示默认路由） */
static int nd_add_route(u32 dst, int dst_len, u32 gw, int ifindex, int scope) {
  int fd = (int)sc6(ND_SYS_socket, 16 /*AF_NETLINK*/, 3 /*SOCK_RAW*/, 0 /*NETLINK_ROUTE*/, 0, 0, 0);
  if (fd < 0) return -1;
  u8 buf[160];
  for (int i = 0; i < (int)sizeof(buf); i++) buf[i] = 0;
  struct nd_nlmsghdr *nh = (struct nd_nlmsghdr *)buf;
  struct nd_rtmsg *rm = (struct nd_rtmsg *)(buf + 16);
  rm->family = 2; rm->dst_len = (u8)dst_len; rm->src_len = 0; rm->tos = 0;
  rm->table = 254; rm->protocol = 3; rm->scope = (u8)scope; rm->type = 1; rm->flags = 0;
  u32 off = 16 + 12;
  if (dst_len > 0) {
    struct nd_rtattr *ra = (struct nd_rtattr *)(buf + off);
    ra->len = 8; ra->type = 1; /* RTA_DST */
    u32 be = nd_bswap32(dst);
    for (int i = 0; i < 4; i++) buf[off + 4 + i] = (u8)(be >> (i * 8));
    off += 8;
  }
  if (gw) {
    struct nd_rtattr *ra = (struct nd_rtattr *)(buf + off);
    ra->len = 8; ra->type = 5; /* RTA_GATEWAY */
    u32 be = nd_bswap32(gw);
    for (int i = 0; i < 4; i++) buf[off + 4 + i] = (u8)(be >> (i * 8));
    off += 8;
  }
  if (ifindex > 0) {
    struct nd_rtattr *ra = (struct nd_rtattr *)(buf + off);
    ra->len = 8; ra->type = 4; /* RTA_OIF */
    buf[off + 4] = (u8)ifindex; buf[off + 5] = (u8)(ifindex >> 8);
    buf[off + 6] = (u8)(ifindex >> 16); buf[off + 7] = (u8)(ifindex >> 24);
    off += 8;
  }
  nh->len = off; nh->type = 24; /* RTM_NEWROUTE */
  nh->flags = 1 | 4; /* REQUEST | ACK */
  nh->seq = 1; nh->pid = 0;
  struct nd_sockaddr_nl sa;
  for (int i = 0; i < (int)sizeof(sa); i++) ((u8 *)&sa)[i] = 0;
  sa.family = 16;
  long r = sc6(ND_SYS_sendto, fd, (long)buf, (long)off, 0, (long)&sa, (long)sizeof(sa));
  sc6(SYS_close, fd, 0, 0, 0, 0, 0);
  return r < 0 ? -1 : 0;
}

/* ------------------------------------------------------------ DHCP */
static int nd_opt_put(u8 *o, u32 *on, u8 type, u8 len, const u8 *data) {
  if (*on + 2 + len > 96) return 0;
  o[(*on)++] = type; o[(*on)++] = len;
  for (int i = 0; i < len; i++) o[(*on)++] = data[i];
  return 1;
}
/* ---- DHCP 改走 AF_PACKET 原始套接字 ----
 * 之前用 AF_INET UDP 绑定 usb0 发 255.255.255.255:67：网卡还没 IP/路由时
 * sendto 往往直接 ENETUNREACH（即使 SO_BINDTODEVICE），日志只有一句 dhcp fail。
 * DHCP 规范本就要求链路层广播、源 IP 0.0.0.0，这里直接自己组
 * Ethernet + IPv4 + UDP + DHCP 帧收发，不依赖网络层路由/地址。 */
static int nd_dhcp_parse(const u8 *b, int n, u32 xid, const u8 mac[6], u8 want,
                         u32 *ip, u32 *mask, u32 *gw, u32 *dns1, u32 *dns2);
struct nd_sll {
  u16 family, protocol;
  int ifindex;
  u16 hatype;
  u8 pkttype, halen;
  u8 addr[8];
};
static u32 nd_csum_add(const u8 *p, int n, u32 sum) {
  for (int i = 0; i + 1 < n; i += 2) sum += (u32)((p[i] << 8) | p[i + 1]);
  if (n & 1) sum += (u32)(p[n - 1] << 8);
  return sum;
}
static u16 nd_csum_fold(u32 sum) {
  while (sum >> 16) sum = (sum & 0xffffu) + (sum >> 16);
  return (u16)(~sum & 0xffffu);
}
/* 组一帧 Ethernet+IPv4+UDP+DHCP，返回帧长（0 失败） */
static int nd_dhcp_frame(const u8 mac[6], const u8 *dhcp, int dhcp_len, u8 *f) {
  int udp_len = 8 + dhcp_len;
  int ip_len = 20 + udp_len;
  int flen = 14 + ip_len;
  if (flen > 700) return 0;
  for (int i = 0; i < 6; i++) { f[i] = 0xff; f[6 + i] = mac[i]; }
  f[12] = 0x08; f[13] = 0x00; /* IPv4 */
  u8 *ip = f + 14;
  for (int i = 0; i < 20; i++) ip[i] = 0;
  ip[0] = 0x45; ip[1] = 0;
  ip[2] = (u8)(ip_len >> 8); ip[3] = (u8)ip_len;
  u32 rid = n_rand32();
  ip[4] = (u8)(rid >> 16); ip[5] = (u8)rid;
  ip[8] = 64; ip[9] = 17; /* UDP */
  /* 源 IP 必须是 0.0.0.0（RFC 2131）。上一版写成 255.255.255.255，跟伪首部
   * 校验和（按 0.0.0.0 算）以及 DHCP 语义都对不上，host 侧 bootpd 直接丢包，
   * 表现就是 rx 有包（Mac 的 mDNS）但永远等不到 OFFER。 */
  u16 ipc = nd_csum_fold(nd_csum_add(ip, 20, 0));
  ip[10] = (u8)(ipc >> 8); ip[11] = (u8)ipc;
  u8 *udp = ip + 20;
  udp[0] = 0; udp[1] = 68; udp[2] = 0; udp[3] = 67;
  udp[4] = (u8)(udp_len >> 8); udp[5] = (u8)udp_len;
  udp[6] = 0; udp[7] = 0;
  for (int i = 0; i < dhcp_len; i++) udp[8 + i] = dhcp[i];
  /* UDP 校验和（含 IPv4 伪首部：源 0.0.0.0 贡献 0，目的 255.255.255.255 = 0xffff+0xffff） */
  u32 sum = 0;
  sum += (u32)(0xffff + 0xffff);
  sum += 17 + (u32)udp_len;
  sum = nd_csum_add(udp, udp_len, sum);
  u16 uc = nd_csum_fold(sum);
  if (uc == 0) uc = 0xffff;
  udp[6] = (u8)(uc >> 8); udp[7] = (u8)uc;
  return flen;
}
static int nd_dhcp_send(int fd, int ifindex, const u8 mac[6], u8 msgtype, u32 xid, u32 req_ip) {
  struct nd_dhcp d;
  for (u32 i = 0; i < sizeof(d); i++) ((u8 *)&d)[i] = 0;
  d.op = 1; d.htype = 1; d.hlen = 6; d.hops = 0;
  d.xid = nd_bswap32(xid);
  d.secs = 0; d.flags = 0x8000; /* broadcast */
  for (int i = 0; i < 6; i++) d.chaddr[i] = mac[i];
  d.magic = nd_bswap32(0x63825363u);
  u32 o = 0;
  nd_opt_put(d.opt, &o, 53, 1, &msgtype);
  u8 cid[7]; cid[0] = 1;
  for (int i = 0; i < 6; i++) cid[1 + i] = mac[i];
  nd_opt_put(d.opt, &o, 61, 7, cid);
  u8 pr[3] = {1, 3, 6}; /* subnet, router, dns */
  nd_opt_put(d.opt, &o, 55, 3, pr);
  if (req_ip) { u32 be = nd_bswap32(req_ip); u8 rb[4]; for (int i = 0; i < 4; i++) rb[i] = (u8)(be >> (i * 8)); nd_opt_put(d.opt, &o, 50, 4, rb); }
  if (o < 96) d.opt[o++] = 255;
  u8 frame[640];
  int fl = nd_dhcp_frame(mac, (const u8 *)&d, (int)(240 + o), frame);
  if (!fl) return -1;
  struct nd_sll sa;
  for (int i = 0; i < (int)sizeof(sa); i++) ((u8 *)&sa)[i] = 0;
  sa.family = 17; sa.protocol = 0x0008 /* htons(ETH_P_IP) */; sa.ifindex = ifindex;
  sa.halen = 6;
  for (int i = 0; i < 6; i++) sa.addr[i] = 0xff;
  long r = sc6(ND_SYS_sendto, fd, (long)frame, (long)fl, 0, (long)&sa, (long)sizeof(sa));
  if (r == fl) return 0;
  return r < 0 ? (int)r : -1;
}
/* 从以太网帧里取出 DHCP 并解析 */
static int nd_dhcp_rx(const u8 *f, int n, u32 xid, const u8 mac[6], u8 want,
                      u32 *ip, u32 *mask, u32 *gw, u32 *d1, u32 *d2) {
  if (n < 14 + 20 + 8 + 240) return 0;
  if (f[12] != 0x08 || f[13] != 0x00) return 0;
  int ihl = (f[14] & 0x0f) * 4;
  if ((f[14] >> 4) != 4 || ihl < 20) return 0;
  if (f[14 + 9] != 17) return 0; /* UDP */
  if (14 + ihl + 8 > n) return 0;
  const u8 *u = f + 14 + ihl;
  if (((u[0] << 8) | u[1]) != 67) return 0;
  if (((u[2] << 8) | u[3]) != 68) return 0;
  int ul = ((u[4] << 8) | u[5]);
  int dn = n - (14 + ihl + 8);
  if (ul >= 8 && ul - 8 < dn) dn = ul - 8;
  return nd_dhcp_parse(u + 8, dn, xid, mac, want, ip, mask, gw, d1, d2);
}
/* 失败诊断用：判断一帧是否 DHCP 回包（UDP 67->68），并取出 xid/消息类型/chaddr
 * 是否匹配；不要求解析成功，用来区分「Mac 根本没回包」和「回了但解析/匹配失败」。 */
static int nd_dhcp_peek(const u8 *f, int n, const u8 mac[6], u32 *rx_xid, u8 *rx_type,
                        int *mac_ok) {
  *rx_xid = 0; *rx_type = 0; *mac_ok = 0;
  if (n < 14 + 20 + 8 + 240) return 0;
  if (f[12] != 0x08 || f[13] != 0x00) return 0;
  int ihl = (f[14] & 0x0f) * 4;
  if ((f[14] >> 4) != 4 || ihl < 20) return 0;
  if (f[14 + 9] != 17) return 0;
  if (14 + ihl + 8 + 240 > n) return 0;
  const u8 *u = f + 14 + ihl;
  if (((u[0] << 8) | u[1]) != 67) return 0;
  if (((u[2] << 8) | u[3]) != 68) return 0;
  const u8 *b = u + 8;
  if (b[0] != 2 || b[1] != 1 || b[2] != 6) return 0;
  *rx_xid = ((u32)b[4] << 24) | ((u32)b[5] << 16) | ((u32)b[6] << 8) | b[7];
  *mac_ok = 1;
  for (int i = 0; i < 6; i++) if (b[28 + i] != mac[i]) *mac_ok = 0;
  int off = 240;
  while (off < n - (14 + ihl + 8)) {
    u8 c = b[off++];
    if (c == 255) break;
    if (c == 0) continue;
    if (off >= n - (14 + ihl + 8)) break;
    u8 l = b[off++];
    if (off + l > n - (14 + ihl + 8)) break;
    if (c == 53 && l >= 1) *rx_type = b[off];
    off += l;
  }
  return 1;
}
/* 返回 1 并填 ip/mask/gw/dns；type 期望的 DHCP 消息类型（2=offer 5=ack） */
static int nd_dhcp_parse(const u8 *b, int n, u32 xid, const u8 mac[6], u8 want,
                         u32 *ip, u32 *mask, u32 *gw, u32 *dns1, u32 *dns2) {
  if (n < 240) return 0;
  if (b[0] != 2 || b[1] != 1 || b[2] != 6) return 0;
  u32 rx = ((u32)b[4] << 24) | ((u32)b[5] << 16) | ((u32)b[6] << 8) | b[7];
  if (rx != xid) return 0;
  for (int i = 0; i < 6; i++) if (b[28 + i] != mac[i]) return 0;
  if (((u32)b[236] << 24 | (u32)b[237] << 16 | (u32)b[238] << 8 | b[239]) != 0x63825363u) return 0;
  u8 mt = 0;
  int off = 240;
  int got_mask = 0, got_gw = 0, got_dns = 0;
  while (off < n) {
    u8 c = b[off++];
    if (c == 255) break;
    if (c == 0) continue;
    if (off >= n) break;
    u8 l = b[off++];
    if (off + l > n) break;
    if (c == 53 && l >= 1) mt = b[off];
    else if (c == 1 && l >= 4) { *mask = ((u32)b[off] << 24) | ((u32)b[off + 1] << 16) | ((u32)b[off + 2] << 8) | b[off + 3]; got_mask = 1; }
    else if (c == 3 && l >= 4) { *gw = ((u32)b[off] << 24) | ((u32)b[off + 1] << 16) | ((u32)b[off + 2] << 8) | b[off + 3]; got_gw = 1; }
    else if (c == 6 && l >= 4) {
      *dns1 = ((u32)b[off] << 24) | ((u32)b[off + 1] << 16) | ((u32)b[off + 2] << 8) | b[off + 3];
      if (l >= 8) *dns2 = ((u32)b[off + 4] << 24) | ((u32)b[off + 5] << 16) | ((u32)b[off + 6] << 8) | b[off + 7];
      got_dns = 1;
    }
    off += l;
  }
  if (mt != want) return 0;
  (void)got_mask; (void)got_gw; (void)got_dns;
  *ip = ((u32)b[16] << 24) | ((u32)b[17] << 16) | ((u32)b[18] << 8) | b[19];
  return *ip != 0;
}

/* 在指定网卡上跑一次 DHCP（AF_PACKET 原始套接字，约 9s 上限 4 轮） */
static int nd_dhcp_run(const char *iface, nc_NetLink *ln) {
  u8 mac[6];
  if (nd_read_mac(iface, mac) != 0) {
    dstr("nd: dhcp "); dstr(iface); dstr(" no mac\n");
    return -1;
  }
  int ifidx = nd_ifindex(iface);
  if (ifidx <= 0) {
    dstr("nd: dhcp "); dstr(iface); dstr(" no ifindex r="); dnum(ifidx); dstr("\n");
    return -1;
  }
  /* AF_PACKET=17, SOCK_RAW=3, protocol=htons(ETH_P_IP)=0x0008 */
  long fd = sc6(ND_SYS_socket, 17, 3 | 0x800 /*NONBLOCK*/ | 0x80000 /*CLOEXEC*/, 0x0008, 0, 0, 0);
  if (fd < 0) {
    dstr("nd: dhcp raw socket fail r="); dnum((int)fd); dstr("\n");
    return -1;
  }
  struct nd_sll sa;
  for (int i = 0; i < (int)sizeof(sa); i++) ((u8 *)&sa)[i] = 0;
  sa.family = 17; sa.protocol = 0x0008; sa.ifindex = ifidx;
  long br = sc6(ND_SYS_bind, fd, (long)&sa, (long)sizeof(sa), 0, 0, 0);
  if (br != 0) {
    dstr("nd: dhcp raw bind fail r="); dnum((int)br); dstr("\n");
    n_close((int)fd);
    return -1;
  }
  u32 ip = 0, mask = 0, gw = 0, d1 = 0, d2 = 0;
  int ok = 0, txerr = 0, rxpkts = 0;
  int rxdhcp = 0, rxdhcpxid = 0, last_type = 0, last_macok = 0;
  for (int round = 0; round < 4 && !ok; round++) {
    u32 xid = n_rand32() ^ (u32)(round * 2654435761u + 0x51ed270b);
    if (xid == 0) xid = 0x12345678;
    int sr = nd_dhcp_send((int)fd, ifidx, mac, 1, xid, 0);
    if (sr != 0) { txerr = sr; break; }
    u32 offip = 0;
    u64 t0 = n_now_ms();
    while (n_now_ms() - t0 < 900) {
      int remain = 900 - (int)(n_now_ms() - t0);
      if (remain <= 0) break;
      if (n_poll1((int)fd, 0, remain) <= 0) continue;
      u8 buf[700];
      long r = sc6(ND_SYS_recvfrom, fd, (long)buf, 700, 0, 0, 0);
      if (r <= 0) continue;
      rxpkts++;
      { u32 dx=0; u8 dt=0; int dmo=0;
        if (nd_dhcp_peek(buf, (int)r, mac, &dx, &dt, &dmo)) {
          rxdhcp++; last_type = dt; last_macok = dmo;
          if (dx == xid) rxdhcpxid++;
        }
      }
      if (nd_dhcp_rx(buf, (int)r, xid, mac, 2, &offip, &mask, &gw, &d1, &d2)) break;
    }
    if (!offip) continue;
    int sr2 = nd_dhcp_send((int)fd, ifidx, mac, 3, xid, offip);
    if (sr2 != 0) { txerr = sr2; continue; }
    t0 = n_now_ms();
    int got = 0;
    while (!got && n_now_ms() - t0 < 1400) {
      int remain = 1400 - (int)(n_now_ms() - t0);
      if (remain <= 0) break;
      if (n_poll1((int)fd, 0, remain) <= 0) continue;
      u8 buf[700];
      long r = sc6(ND_SYS_recvfrom, fd, (long)buf, 700, 0, 0, 0);
      if (r <= 0) continue;
      rxpkts++;
      { u32 dx=0; u8 dt=0; int dmo=0;
        if (nd_dhcp_peek(buf, (int)r, mac, &dx, &dt, &dmo)) {
          rxdhcp++; last_type = dt; last_macok = dmo;
          if (dx == xid) rxdhcpxid++;
        }
      }
      if (nd_dhcp_rx(buf, (int)r, xid, mac, 5, &ip, &mask, &gw, &d1, &d2)) got = 1;
    }
    if (got) ok = 1;
  }
  n_close((int)fd);
  if (!ok) {
    dstr("nd: dhcp txerr="); dnum(txerr); dstr(" rx="); dnum(rxpkts);
    dstr(" rxdhcp="); dnum(rxdhcp); dstr(" rxdhcpxid="); dnum(rxdhcpxid);
    dstr(" lasttype="); dnum(last_type); dstr(" macok="); dnum(last_macok); dstr("\n");
    return -1;
  }
  if (!mask || (mask & 0xff000000u) != 0xff000000u) mask = 0xffffff00u;
  ln->ip = ip; ln->mask = mask; ln->gw = gw; ln->dns1 = d1; ln->dns2 = d2;
  return 0;
}

/* 网卡是否有载波（对端接好）。节点不存在时返回 1（无法判断，放行） */
static int nd_carrier_on(const char *iface) {
  char p[128];
  int n = 0;
  const char *a = "/sys/class/net/";
  while (*a) p[n++] = *a++;
  while (*iface) p[n++] = *iface++;
  const char *b = "/carrier";
  while (*b) p[n++] = *b++;
  p[n] = 0;
  char v[8];
  if (nd_read_file(p, v, sizeof(v)) < 0) return 1;
  return v[0] == '1';
}

/* 诊断：把网卡计数与 UDC 状态写进日志，区分
 * 「主机根本没枚举/没驱动」（UDC state != configured、rx=0）
 * 与「已枚举但没开互联网共享/DHCP 被丢」（state=configured、tx>0 rx=0）。 */
static void nd_diag_val(const char *label, const char *path) {
  char v[64];
  dstr("nd: diag "); dstr(label); dstr(" = ");
  if (nd_read_file(path, v, sizeof(v)) >= 0) {
    for (int i = 0; v[i]; i++) { if (v[i] == '\n' || v[i] == '\r') { v[i] = 0; break; } }
    dstr(v[0] ? v : "(empty)");
  } else dstr("(missing)");
  dstr("\n");
}
static void nd_diag_iface(const char *iface) {
  char p[160];
  static const char *names[] = {
    "carrier", "operstate", "statistics/tx_packets", "statistics/tx_dropped",
    "statistics/rx_packets", "statistics/rx_errors", 0
  };
  for (int i = 0; names[i]; i++) {
    int n = 0;
    const char *a = "/sys/class/net/"; while (*a && n < 100) p[n++] = *a++;
    for (int j = 0; iface[j] && n < 120; j++) p[n++] = iface[j];
    if (n < 130) p[n++] = '/';
    const char *b = names[i];
    while (*b && n < 156) p[n++] = *b++;
    p[n] = 0;
    nd_diag_val(names[i], p);
  }
}
static void nd_diag_udc(void) {
  nd_diag_val("udc.state", "/sys/class/udc/a600000.dwc3/state");
  nd_diag_val("udc.speed", "/sys/class/udc/a600000.dwc3/current_speed");
  nd_diag_val("udc.function", "/sys/class/udc/a600000.dwc3/function");
  nd_diag_val("gadget.UDC", "/sys/kernel/config/usb_gadget/wem0/UDC");
}

/* 尝试所有可用路径拿到一个带 IP 的网络接口 + 路由/DNS；成功返回 0。
 * 「第一个存在的网卡」直接选用时，wlan0/rmnet 存在但没联网会把 USB 网络挤掉
 * （DHCP 失败就整体失败）——表现是 Mac 共享 USB 网络也上不了网。
 * 按优先级逐个试：有载波/能 DHCP 成功才采用。 */
static int netdev_bringup(nc_NetLink *ln) {
  for (int i = 0; i < (int)sizeof(*ln); i++) ((u8 *)ln)[i] = 0;
  const char *known[] = {
    "usb0", "usb1", "rndis0", "wlan0", "rmnet_data0", "rmnet0", "eth0", "usb2"
  };
  int cfd = nd_cfg_socket();
  if (cfd < 0) return -4;
  char chosen[16];
  chosen[0] = 0;
  for (int i = 0; i < 8 && !chosen[0]; i++) {
    if (!nd_if_exists(known[i])) continue;
    /* 没载波的跳过（wlan 未连、usb 未插好），避免在死接口上空等 DHCP */
    if (!nd_carrier_on(known[i])) {
      dstr("nd: skip (no carrier) "); dstr(known[i]); dstr("\n");
      continue;
    }
    nd_set_up(cfd, known[i]);
    nc_NetLink tmp;
    for (int j = 0; j < (int)sizeof(tmp); j++) ((u8 *)&tmp)[j] = 0;
    if (nd_dhcp_run(known[i], &tmp) == 0) {
      nd_scopy(chosen, known[i], 16);
      for (int j = 0; j < (int)sizeof(tmp); j++) ((u8 *)ln)[j] = ((u8 *)&tmp)[j];
      dstr("nd: dhcp ok on "); dstr(chosen); dstr("\n");
    } else {
      dstr("nd: dhcp fail on "); dstr(known[i]); dstr("\n");
    }
  }
  if (!chosen[0]) {
    /* 全部现有网卡拿不到地址 → 尝试建 USB NCM gadget（电脑网络共享路径） */
    dstr("nd: try ncm gadget\n");
    /* 动手前先判互斥：UDC 被 wsc 占着就什么都不做（连角色都不切）。 */
    if (nd_udc_taken_by_other("wem0")) {
      sc6(SYS_close, cfd, 0, 0, 0, 0, 0);
      dstr("nd: skip ncm, UDC busy\n");
      return -7;
    }
    nd_force_device_role();
    int gr = nd_create_ncm_gadget();
    if (gr != 0) {
      sc6(SYS_close, cfd, 0, 0, 0, 0, 0);
      dstr("nd: gadget create fail\n");
      return gr == -7 ? -7 : -2;
    }
    /* 等网卡出现（Mac 侧 NCM 枚举 + 内核建 usb0），最多 5s */
    for (int t = 0; t < 50 && !chosen[0]; t++) {
      static const char *cand[] = {"usb0", "usb1", "usb2"};
      for (int i = 0; i < 3; i++) if (nd_if_exists(cand[i])) { nd_scopy(chosen, cand[i], 16); break; }
      if (!chosen[0]) sleep_ms(100);
    }
    if (!chosen[0]) {
      sc6(SYS_close, cfd, 0, 0, 0, 0, 0);
      dstr("nd: gadget but no usbN iface\n");
      return -3;
    }
    dstr("nd: gadget iface "); dstr(chosen); dstr("\n");
    int upr = nd_set_up(cfd, chosen);
    dstr("nd: gadget set_up r="); dnum(upr); dstr("\n");
    /* 等载波（Mac 识别 NCM 并链路起来），最多 3s */
    for (int t = 0; t < 30; t++) {
      if (nd_carrier_on(chosen)) break;
      sleep_ms(100);
    }
    if (nd_dhcp_run(chosen, ln) != 0) {
      dstr("nd: dhcp fail on gadget "); dstr(chosen); dstr("\n");
      nd_diag_iface(chosen);
      nd_diag_udc();
      sc6(SYS_close, cfd, 0, 0, 0, 0, 0);
      return -5;
    }
    dstr("nd: dhcp ok on gadget "); dstr(chosen); dstr("\n");
  }
  nd_scopy(ln->iface, chosen, sizeof(ln->iface));
  nd_set_up(cfd, chosen);
  nd_set_ip(cfd, chosen, 0x8916 /*SIOCSIFADDR*/, ln->ip);
  nd_set_ip(cfd, chosen, 0x891c /*SIOCSIFNETMASK*/, ln->mask);
  nd_set_mtu(cfd, chosen, 1400);
  sc6(SYS_close, cfd, 0, 0, 0, 0, 0);
  /* 路由：子网 + 默认网关（netlink 失败不影响 TCP 直连同网段） */
  int idx = nd_ifindex(chosen);
  if (idx > 0) {
    u32 net = ln->ip & ln->mask;
    nd_add_route(net, nd_mask_bits(ln->mask), 0, idx, 253 /*RT_SCOPE_LINK*/);
    if (ln->gw) nd_add_route(0, 0, ln->gw, idx, 0);
  }
  return 0;
}

/* 关闭 USB 联网：解绑自己建的 wem0 NCM gadget（写空行到 UDC），
 * 把 UDC 让出来（wsc 等才能占用）。只碰 wem0，不动其他 gadget。 */
static int netdev_shutdown(void) {
  const char *p = "/sys/kernel/config/usb_gadget/wem0/UDC";
  if (!nd_path_exists(p)) return 0;
  if (!nd_gadget_udc_bound()) return 0;
  int r = nd_write_file(p, "\n");
  dstr("nd: unbind wem0 UDC r="); dnum(r); dstr("\n");
  return r == 0 ? 0 : -1;
}

#else /* 主机端空桩 */

static int netdev_bringup(nc_NetLink *ln) {
  for (int i = 0; i < (int)sizeof(*ln); i++) ((u8 *)ln)[i] = 0;
  return -1;
}
static int netdev_shutdown(void) { return 0; }

#endif
#endif
