/* wemAOS P3.6 Wi-Fi：nl80211 扫描/连接 + WPA2-PSK 四次握手（精简自研 supplicant）
 * 只支持 STA 模式：开放网络 / WPA2-PSK（CCMP/TKIP）。不支持 WPA3-SAE / 企业级。
 * 设备端：AF_NETLINK(NETLINK_GENERIC) + AF_PACKET(ETH_P_PAE) 抓 EAPOL。
 * 主机端：P3_WIFI_FAKE=1 提供假扫描/连接，供 UI 与场景测试；加密原语真跑。
 */
#ifndef P3_WIFI_H
#define P3_WIFI_H

#include "crypto.h"

/* 无 libc 环境下的最小字符串工具（主机与设备共用） */
static int wf_slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }
static void wf_scpy(char *d, const char *s, int cap) {
  int n = 0;
  if (!d || cap <= 0) return;
  if (s) { while (s[n] && n < cap - 1) { d[n] = s[n]; n++; } }
  d[n] = 0;
}
static int wf_scmp(const char *a, const char *b) {
  if (!a || !b) return a == b ? 0 : (a ? 1 : -1);
  while (*a && *b && *a == *b) { a++; b++; }
  return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

/* ------------------------------------------------ 通用 netlink 报文构造 */
#define WF_NLMSG_HDR 16
#define WF_NLA_HDR 4
#define WF_GENL_HDR 4

#ifdef WEM_HOST_BUILD
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
/* 主机端不依赖 Linux netlink 头：真实抓包留空，P3_WIFI_FAKE 走假数据；
 * 若 P3_WIFI_REAL=1，用最小 AF_NETLINK/AF_PACKET 常量（macOS 无内核 nl80211 时返回失败）。 */
#define WF_AF_NETLINK 16
#define WF_NETLINK_GENERIC 16
static int wf_nl_sock(void) {
  if (!getenv("P3_WIFI_REAL")) return -1;
  return -1; /* macOS 主机没有 nl80211；真机路径在设备分支 */
}
static int wf_nl_send(int fd, const void *buf, int len) { (void)fd; (void)buf; (void)len; return -1; }
static int wf_nl_recv(int fd, void *buf, int cap, int timeout_ms) {
  (void)fd; (void)buf; (void)cap; (void)timeout_ms; return 0;
}
static int wf_ifindex(const char *name) {
  (void)name;
  if (getenv("P3_WIFI_FAKE")) return 4;
  return 0;
}
static int wf_raw_sock(int ifindex) { (void)ifindex; return -1; }
static int wf_raw_send(int fd, const void *p, int n) { (void)fd; (void)p; (void)n; return -1; }
static int wf_raw_recv(int fd, void *p, int cap) { (void)fd; (void)p; (void)cap; return -1; }
static void wf_raw_close(int fd) { (void)fd; }
static void wf_nl_close(int fd) { (void)fd; }
static void wf_msleep(int ms) { usleep((useconds_t)ms * 1000); }
static void wf_iface_up(const char *name) { (void)name; }
static void wf_rfkill_unblock(void) { }

#else /* 设备端 syscall */

#define WF_SYS_socket 198
#define WF_SYS_sendto 206
#define WF_SYS_recvfrom 207
#define WF_SYS_setsockopt 208
#define WF_SYS_bind 200
#define WF_SYS_close 57
#define WF_AF_NETLINK 16
#define WF_AF_PACKET 17
#define WF_SOCK_RAW 3
#define WF_SOCK_DGRAM 2
#define WF_NETLINK_GENERIC 16
#define WF_SOCK_NONBLOCK 04000
#define WF_SOCK_CLOEXEC 02000000

struct wf_nladdr { u16 family; u16 pad; u32 pid; u32 groups; };

static int wf_nl_sock(void) {
  long fd = sc6(WF_SYS_socket, WF_AF_NETLINK,
                WF_SOCK_RAW | WF_SOCK_NONBLOCK | WF_SOCK_CLOEXEC, WF_NETLINK_GENERIC, 0, 0, 0);
  if (fd < 0) return -1;
  struct wf_nladdr a;
  a.family = (u16)WF_AF_NETLINK; a.pad = 0; a.pid = 0; a.groups = 0;
  sc6(WF_SYS_bind, fd, (long)&a, (long)sizeof(a), 0, 0, 0);
  return (int)fd;
}
static int wf_nl_send(int fd, const void *buf, int len) {
  struct wf_nladdr a;
  a.family = (u16)WF_AF_NETLINK; a.pad = 0; a.pid = 0; a.groups = 0;
  long r = sc6(WF_SYS_sendto, fd, (long)buf, (long)len, 0, (long)&a, (long)sizeof(a));
  return (int)r;
}
static int wf_nl_recv(int fd, void *buf, int cap, int timeout_ms) {
  /* 用 ppoll 等可读；timeout_ms 后返回 0 */
  struct { int fd; short events; short revents; } p;
  struct { i64 sec; i64 nsec; } ts;
  p.fd = fd; p.events = 0x001; p.revents = 0;
  ts.sec = timeout_ms / 1000;
  ts.nsec = (i64)(timeout_ms % 1000) * 1000000LL;
  long pr = sc6(73 /*ppoll*/, (long)&p, 1, (long)&ts, 0, 0, 0);
  if (pr <= 0) return 0;
  long r = sc6(WF_SYS_recvfrom, fd, (long)buf, (long)cap, 0, 0, 0);
  return (int)r;
}
static int wf_ifindex(const char *name) {
  /* ioctl SIOCGIFINDEX */
  struct { char name[16]; u8 data[24]; } ifr;
  for (int i = 0; i < 40; i++) ((u8 *)&ifr)[i] = 0;
  int n = 0;
  while (name[n] && n < 15) { ifr.name[n] = name[n]; n++; }
  long s = sc6(WF_SYS_socket, 2, 2, 0, 0, 0, 0); /* AF_INET DGRAM */
  if (s < 0) return 0;
  long r = sc6(29 /*ioctl*/, s, 0x8933 /*SIOCGIFINDEX*/, (long)&ifr, 0, 0, 0);
  sc6(WF_SYS_close, s, 0, 0, 0, 0, 0);
  if (r < 0) return 0;
  return (int)(ifr.data[0] | (ifr.data[1] << 8) | (ifr.data[2] << 16) | (ifr.data[3] << 24));
}
/* 把 wlan0 拉起（扫描/连接要求接口 UP，否则 ENETDOWN 扫不到任何热点） */
static void wf_iface_up(const char *name) {
  struct { char name[16]; u8 data[24]; } ifr;
  for (int i = 0; i < 40; i++) ((u8 *)&ifr)[i] = 0;
  int n = 0;
  while (name[n] && n < 15) { ifr.name[n] = name[n]; n++; }
  long s = sc6(WF_SYS_socket, 2, 2, 0, 0, 0, 0); /* AF_INET DGRAM */
  if (s < 0) return;
  sc6(29 /*ioctl*/, s, 0x8913 /*SIOCGIFFLAGS*/, (long)&ifr, 0, 0, 0);
  u32 fl = (u32)(ifr.data[0] | (ifr.data[1] << 8) | (ifr.data[2] << 16) | (ifr.data[3] << 24));
  if (!(fl & 1)) {
    fl |= 1u | 0x40u; /* IFF_UP | IFF_RUNNING */
    ifr.data[0] = (u8)fl; ifr.data[1] = (u8)(fl >> 8);
    ifr.data[2] = (u8)(fl >> 16); ifr.data[3] = (u8)(fl >> 24);
    sc6(29 /*ioctl*/, s, 0x8914 /*SIOCSIFFLAGS*/, (long)&ifr, 0, 0, 0);
  }
  sc6(WF_SYS_close, s, 0, 0, 0, 0, 0);
}
/* rfkill 软阻塞会让扫描恒空：把 type=wlan 的 rfkill 置 state=1 */
static void wf_rfkill_unblock(void) {
  for (int i = 0; i < 8; i++) {
    char tp[64], sp[64];
    const char *base = "/sys/class/rfkill/rfkill";
    int n = 0;
    while (base[n]) { tp[n] = base[n]; sp[n] = base[n]; n++; }
    tp[n] = (char)('0' + i); sp[n] = (char)('0' + i); n++;
    const char *ts = "/type", *ss = "/state";
    int j = 0;
    while (ts[j]) { tp[n + j] = ts[j]; j++; }
    tp[n + j] = 0;
    j = 0;
    while (ss[j]) { sp[n + j] = ss[j]; j++; }
    sp[n + j] = 0;
    long fd = sc6(56 /*openat*/, -100, (long)tp, 0, 0, 0, 0);
    if (fd < 0) continue;
    char b[12];
    long r = sc6(63 /*read*/, fd, (long)b, 11, 0, 0, 0);
    sc6(WF_SYS_close, fd, 0, 0, 0, 0, 0);
    if (r < 4) continue;
    if (!(b[0] == 'w' && b[1] == 'l' && b[2] == 'a' && b[3] == 'n')) continue;
    long ofd = sc6(56 /*openat*/, -100, (long)sp, 01 /*O_WRONLY*/, 0, 0, 0);
    if (ofd >= 0) {
      sc6(64 /*write*/, ofd, (long)"1", 1, 0, 0, 0);
      sc6(WF_SYS_close, ofd, 0, 0, 0, 0, 0);
    }
  }
}
struct wf_sockaddr_ll {
  u16 family; u16 protocol; int ifindex; u16 hatype; u8 pkttype; u8 halen; u8 addr[8];
};
static int wf_raw_sock(int ifindex) {
  long fd = sc6(WF_SYS_socket, WF_AF_PACKET,
                WF_SOCK_RAW | WF_SOCK_NONBLOCK | WF_SOCK_CLOEXEC,
                0x008e /* htons(0x888e) on LE is 0x8e00... use swap */, 0, 0, 0);
  /* 协议号按网络字节序：0x888e -> 0x8e00 | 0x88 = 0x8e00? 手工 htons */
  if (fd < 0) {
    fd = sc6(WF_SYS_socket, WF_AF_PACKET, WF_SOCK_RAW | WF_SOCK_NONBLOCK | WF_SOCK_CLOEXEC,
             (long)0x8e88, 0, 0, 0);
  }
  if (fd < 0) return -1;
  struct wf_sockaddr_ll ll;
  for (int i = 0; i < (int)sizeof(ll); i++) ((u8 *)&ll)[i] = 0;
  ll.family = (u16)WF_AF_PACKET;
  ll.protocol = 0x8e88; /* ETH_P_PAE 0x888e as LE u16 network order = 0x8e88? */
  /* 内核按 host 协议号比较 htons(ETH_P_PAE)；aarch64 LE 下 htons(0x888e)=0x8e88 */
  ll.ifindex = ifindex;
  long r = sc6(WF_SYS_bind, fd, (long)&ll, (long)sizeof(ll), 0, 0, 0);
  if (r < 0) { sc6(WF_SYS_close, fd, 0, 0, 0, 0, 0); return -1; }
  return (int)fd;
}
static int wf_raw_send(int fd, const void *p, int n) {
  return (int)sc6(WF_SYS_sendto, fd, (long)p, (long)n, 0x4000, 0, 0);
}
static int wf_raw_recv(int fd, void *p, int cap) {
  long r = sc6(WF_SYS_recvfrom, fd, (long)p, (long)cap, 0, 0, 0);
  return (int)r;
}
static void wf_raw_close(int fd) { if (fd >= 0) sc6(WF_SYS_close, fd, 0, 0, 0, 0, 0); }
static void wf_nl_close(int fd) { if (fd >= 0) sc6(WF_SYS_close, fd, 0, 0, 0, 0, 0); }
static void wf_msleep(int ms) {
  struct { i64 s, n; } ts;
  ts.s = ms / 1000;
  ts.n = (i64)(ms % 1000) * 1000000LL;
  sc6(101 /*SYS_nanosleep*/, (long)&ts, 0, 0, 0, 0, 0);
}
#endif

/* ------------------------------------------------ nl80211 常量 */
#define WF_CMD_GET_SCAN 32
#define WF_CMD_TRIGGER_SCAN 33
#define WF_CMD_NEW_SCAN_RESULTS 34
#define WF_CMD_CONNECT 46
#define WF_CMD_DISCONNECT 48
#define WF_CMD_SET_KEY 10
#define WF_CMD_NEW_KEY 11
#define WF_CMD_DEL_KEY 12
#define WF_CMD_GET_INTERFACE 5

#define WF_ATTR_IFINDEX 3
#define WF_ATTR_IFNAME 4
#define WF_ATTR_MAC 6
#define WF_ATTR_KEY_DATA 7
#define WF_ATTR_KEY_IDX 8
#define WF_ATTR_KEY_CIPHER 9
#define WF_ATTR_SCAN_SSIDS 45
#define WF_ATTR_SCAN_FREQUENCIES 44
#define WF_ATTR_BSS 47
#define WF_ATTR_SSID 52
#define WF_ATTR_AUTH_TYPE 53
#define WF_ATTR_REASON_CODE 54
#define WF_ATTR_KEY_TYPE 55
#define WF_ATTR_USE_MFP 66
#define WF_ATTR_PRIVACY 70
#define WF_ATTR_STATUS_CODE 72
#define WF_ATTR_CIPHER_SUITES_PAIRWISE 73
#define WF_ATTR_CIPHER_SUITE_GROUP 74
#define WF_ATTR_WPA_VERSIONS 75
#define WF_ATTR_AKM_SUITES 76
#define WF_ATTR_IE 42
#define WF_ATTR_WIPHY_FREQ 38

#define WF_BSS_BSSID 1
#define WF_BSS_FREQ 2
#define WF_BSS_CAPABILITY 5
#define WF_BSS_INFORMATION_ELEMENTS 6
#define WF_BSS_SIGNAL_MBM 7
#define WF_BSS_SIGNAL_UNSPEC 8

#define WF_AUTHTYPE_OPEN 0
#define WF_WPA_VERSION_2 2
#define WF_AKM_PSK 0x000FAC02
#define WF_CIPHER_CCMP 0x000FAC04
#define WF_CIPHER_TKIP 0x000FAC02
#define WF_CIPHER_WEP40 0x000FAC01
#define WF_KEYTYPE_PAIRWISE 1
#define WF_KEYTYPE_GROUP 0

#define WF_CTRL_CMD_GETFAMILY 3
#define WF_CTRL_ATTR_FAMILY_ID 1
#define WF_CTRL_ATTR_FAMILY_NAME 2

/* ------------------------------------------------ 报文缓冲 */
#define WF_PKT_MAX 8192

typedef struct {
  u8 b[WF_PKT_MAX];
  int n;
} wf_Buf;

static void wf_put_u8(wf_Buf *b, u8 v) { if (b->n < WF_PKT_MAX) b->b[b->n++] = v; }
static void wf_put_u16(wf_Buf *b, u16 v) {
  if (b->n + 2 <= WF_PKT_MAX) { b->b[b->n++] = (u8)v; b->b[b->n++] = (u8)(v >> 8); }
}
static void wf_put_u32(wf_Buf *b, u32 v) {
  if (b->n + 4 <= WF_PKT_MAX) {
    b->b[b->n++] = (u8)v; b->b[b->n++] = (u8)(v >> 8);
    b->b[b->n++] = (u8)(v >> 16); b->b[b->n++] = (u8)(v >> 24);
  }
}
static void wf_put_bytes(wf_Buf *b, const void *p, int n) {
  const u8 *s = (const u8 *)p;
  for (int i = 0; i < n && b->n < WF_PKT_MAX; i++) b->b[b->n++] = s[i];
}
/* nla: 返回 payload 偏移前的头位置，len 回填 */
static int wf_nla_begin(wf_Buf *b, u16 type) {
  int off = b->n;
  wf_put_u16(b, 0);
  wf_put_u16(b, type);
  return off;
}
static void wf_nla_end(wf_Buf *b, int off) {
  u16 len = (u16)(b->n - off);
  b->b[off] = (u8)len;
  b->b[off + 1] = (u8)(len >> 8);
}
static void wf_nla_put(wf_Buf *b, u16 type, const void *p, int n) {
  int off = wf_nla_begin(b, type);
  wf_put_bytes(b, p, n);
  wf_nla_end(b, off);
}
static void wf_nla_put_u32(wf_Buf *b, u16 type, u32 v) {
  int off = wf_nla_begin(b, type);
  wf_put_u32(b, v);
  wf_nla_end(b, off);
}

typedef struct {
  const u8 *p;
  int n;
} wf_R;

static u8 wf_r_u8(wf_R *r) {
  if (r->n < 1) return 0;
  u8 v = r->p[0]; r->p++; r->n--; return v;
}
static u16 wf_r_u16(wf_R *r) {
  if (r->n < 2) return 0;
  u16 v = (u16)(r->p[0] | (r->p[1] << 8));
  r->p += 2; r->n -= 2; return v;
}
static u32 wf_r_u32(wf_R *r) {
  if (r->n < 4) return 0;
  u32 v = (u32)r->p[0] | ((u32)r->p[1] << 8) | ((u32)r->p[2] << 16) | ((u32)r->p[3] << 24);
  r->p += 4; r->n -= 4; return v;
}

/* ------------------------------------------------ 状态 */
typedef struct {
  char ssid[64];
  u8 bssid[6];
  int signal;      /* dBm */
  int freq;
  int privacy;     /* 0 开放 / 1 加密 */
  int wpa2;        /* 1 = 看到 RSN IE */
} wf_Ap;

typedef struct {
  int nl_family;          /* nl80211 family id */
  int ifindex;
  char ifname[16];
  int connected;
  char ssid[64];
  u8 bssid[6];
  u8 pmk[32];
  u8 ptk[64];
  u8 gtk[32];
  int gtk_len;
  u8 anonce[32], snonce[32];
  u8 ap_mac[6], sta_mac[6];
  u32 replay;
  int handshake_done;
  char err[160];
  int fake;              /* 主机假模式 */
  wf_Ap aps[24];
  int naps;
} wf_State;

static wf_State g_wf;

/* ------------------------------------------------ generic netlink */
static int wf_nl_seq = 1;

static void wf_nl_hdr(wf_Buf *b, u16 type, u16 flags, u32 seq, u8 cmd) {
  int off = b->n;
  wf_put_u32(b, 0);       /* len 回填 */
  wf_put_u16(b, type);
  wf_put_u16(b, flags);
  wf_put_u32(b, seq);
  wf_put_u32(b, 0);       /* pid */
  wf_put_u8(b, cmd);
  wf_put_u8(b, 1);        /* version */
  wf_put_u16(b, 0);
  (void)off;
}
static void wf_nl_finish(wf_Buf *b, int hdr_off) {
  u32 len = (u32)(b->n - hdr_off);
  b->b[hdr_off] = (u8)len;
  b->b[hdr_off + 1] = (u8)(len >> 8);
  b->b[hdr_off + 2] = (u8)(len >> 16);
  b->b[hdr_off + 3] = (u8)(len >> 24);
}

/* 解析 netlink 属性流，找到 type 返回 payload 指针与长度 */
static int wf_nla_find(const u8 *p, int n, u16 type, const u8 **out, int *olen) {
  int off = 0;
  while (off + 4 <= n) {
    u16 alen = (u16)(p[off] | (p[off + 1] << 8));
    u16 atype = (u16)(p[off + 2] | (p[off + 3] << 8));
    if (alen < 4 || off + alen > n) break;
    if ((atype & 0x3fff) == type) {
      *out = p + off + 4;
      *olen = alen - 4;
      return 1;
    }
    off += (alen + 3) & ~3;
  }
  return 0;
}

static int wf_resolve_family(int nl, const char *name) {
  wf_Buf b;
  b.n = 0;
  int hdr = b.n;
  wf_nl_hdr(&b, 0x10 /*GENL_ID_CTRL*/, 1 /*NLM_F_REQUEST*/, (u32)wf_nl_seq++, WF_CTRL_CMD_GETFAMILY);
  wf_nla_put(&b, WF_CTRL_ATTR_FAMILY_NAME, name, (int)wf_slen(name) + 1);
  wf_nl_finish(&b, hdr);
  if (wf_nl_send(nl, b.b, b.n) < 0) return -1;
  u8 rbuf[4096];
  for (int tries = 0; tries < 6; tries++) {
    int rn = wf_nl_recv(nl, rbuf, sizeof(rbuf), 250);
    if (rn < 16) continue;
    /* 逐条 nlmsg */
    int off = 0;
    while (off + 16 <= rn) {
      u32 mlen = (u32)(rbuf[off] | (rbuf[off + 1] << 8) | (rbuf[off + 2] << 16) | (rbuf[off + 3] << 24));
      u16 mtype = (u16)(rbuf[off + 4] | (rbuf[off + 5] << 8));
      if (mlen < 16 || off + (int)mlen > rn) break;
      if (mtype == 0x10) { /* CTRL */
        const u8 *pay = rbuf + off + 20; /* hdr 16 + genl 4 */
        int plen = (int)mlen - 20;
        const u8 *v; int vn;
        if (wf_nla_find(pay, plen, WF_CTRL_ATTR_FAMILY_ID, &v, &vn) && vn >= 2) {
          return v[0] | (v[1] << 8);
        }
      }
      off += (mlen + 3) & ~3;
    }
  }
  return -1;
}

/* ------------------------------------------------ 扫描 */
static int wf_trigger_scan(int nl, int ifindex) {
  wf_Buf b;
  b.n = 0;
  int hdr = b.n;
  wf_nl_hdr(&b, (u16)g_wf.nl_family, 1, (u32)wf_nl_seq++, WF_CMD_TRIGGER_SCAN);
  wf_nla_put_u32(&b, WF_ATTR_IFINDEX, (u32)ifindex);
  wf_nl_finish(&b, hdr);
  return wf_nl_send(nl, b.b, b.n);
}

/* 从 IE 流里找 SSID（tag 0）与 RSN（tag 48） */
static void wf_parse_ies(const u8 *ie, int n, wf_Ap *ap, char *ssid, int scap) {
  int off = 0;
  ssid[0] = 0;
  while (off + 2 <= n) {
    u8 tag = ie[off], tlen = ie[off + 1];
    if (off + 2 + tlen > n) break;
    if (tag == 0 && tlen > 0 && tlen < 32) {
      int i = 0;
      for (; i < tlen && i < scap - 1; i++) ssid[i] = (char)ie[off + 2 + i];
      ssid[i] = 0;
    } else if (tag == 48) {
      ap->wpa2 = 1;
      ap->privacy = 1;
    } else if (tag == 221 && tlen >= 4) {
      /* WPA IE OUI 00:50:f2:01 */
      const u8 *v = ie + off + 2;
      if (v[0] == 0x00 && v[1] == 0x50 && v[2] == 0xf2 && v[3] == 0x01) {
        ap->privacy = 1;
      }
    }
    off += 2 + tlen;
  }
}

static int wf_get_scan(int nl, int ifindex) {
  wf_Buf b;
  b.n = 0;
  int hdr = b.n;
  wf_nl_hdr(&b, (u16)g_wf.nl_family, 1 /*REQUEST*/ | 0x300 /*DUMP*/, (u32)wf_nl_seq++, WF_CMD_GET_SCAN);
  wf_nla_put_u32(&b, WF_ATTR_IFINDEX, (u32)ifindex);
  wf_nl_finish(&b, hdr);
  if (wf_nl_send(nl, b.b, b.n) < 0) return -1;
  g_wf.naps = 0;
  static u8 rbuf[16384];
  int rounds = 0;
  while (rounds++ < 24) {
    int rn = wf_nl_recv(nl, rbuf, sizeof(rbuf), 300);
    if (rn <= 0) break;
    int off = 0;
    int got_end = 0;
    while (off + 16 <= rn) {
      u32 mlen = (u32)(rbuf[off] | (rbuf[off + 1] << 8) | (rbuf[off + 2] << 16) | (rbuf[off + 3] << 24));
      u16 mtype = (u16)(rbuf[off + 4] | (rbuf[off + 5] << 8));
      u16 mflags = (u16)(rbuf[off + 6] | (rbuf[off + 7] << 8));
      if (mlen < 16 || off + (int)mlen > rn) break;
      if (mtype == 3 /*NLMSG_DONE*/) got_end = 1;
      if (mtype == 2 /*NLMSG_ERROR*/) {
        /* error=0 是 ACK（如 trigger_scan 的回执），不能当 dump 结束 */
        int ecode = (int)(rbuf[off + 16] | (rbuf[off + 17] << 8) |
                          (rbuf[off + 18] << 16) | (rbuf[off + 19] << 24));
        if (ecode != 0) {
          got_end = 1;
          if (!g_wf.err[0]) wf_scpy(g_wf.err, "扫描请求被内核拒绝", (int)sizeof(g_wf.err));
        }
      }
      if ((int)mtype == g_wf.nl_family) {
        const u8 *pay = rbuf + off + 20;
        int plen = (int)mlen - 20;
        const u8 *bss; int bn;
        if (wf_nla_find(pay, plen, WF_ATTR_BSS, &bss, &bn) && g_wf.naps < 24) {
          wf_Ap *ap = &g_wf.aps[g_wf.naps];
          for (int i = 0; i < (int)sizeof(*ap); i++) ((u8 *)ap)[i] = 0;
          ap->signal = -100;
          const u8 *v; int vn;
          if (wf_nla_find(bss, bn, WF_BSS_BSSID, &v, &vn) && vn >= 6) {
            for (int i = 0; i < 6; i++) ap->bssid[i] = v[i];
          }
          if (wf_nla_find(bss, bn, WF_BSS_SIGNAL_UNSPEC, &v, &vn) && vn >= 1) {
            ap->signal = (int)v[0]; /* 0-100 */
            if (ap->signal > 0) ap->signal = -100 + ap->signal; /* 粗略映射 dBm */
          }
          if (wf_nla_find(bss, bn, WF_BSS_SIGNAL_MBM, &v, &vn) && vn >= 4) {
            u32 mbmu = (u32)v[0] | ((u32)v[1] << 8) | ((u32)v[2] << 16) | ((u32)v[3] << 24);
            ap->signal = (int)mbmu / 100; /* 毫 dBm → dBm，负值正确 */
          }
          if (wf_nla_find(bss, bn, WF_BSS_FREQ, &v, &vn) && vn >= 4) {
            ap->freq = (int)(v[0] | (v[1] << 8) | (v[2] << 16) | (v[3] << 24));
          }
          if (wf_nla_find(bss, bn, WF_BSS_CAPABILITY, &v, &vn) && vn >= 2) {
            u16 cap = (u16)(v[0] | (v[1] << 8));
            if (cap & 0x0010) ap->privacy = 1;
          }
          if (wf_nla_find(bss, bn, WF_BSS_INFORMATION_ELEMENTS, &v, &vn)) {
            char ssid[64];
            wf_parse_ies(v, vn, ap, ssid, 64);
            int i = 0;
            for (; ssid[i] && i < 63; i++) ap->ssid[i] = ssid[i];
            ap->ssid[i] = 0;
          }
          if (ap->ssid[0]) g_wf.naps++;
        }
      }
      off += (int)((mlen + 3) & ~3);
      (void)mflags;
    }
    if (got_end) break;
  }
  return g_wf.naps;
}

/* ------------------------------------------------ 连接（开放网络 / 触发 WPA） */
static int wf_cmd_connect(int nl, int ifindex, const char *ssid, int privacy) {
  wf_Buf b;
  b.n = 0;
  int hdr = b.n;
  wf_nl_hdr(&b, (u16)g_wf.nl_family, 1, (u32)wf_nl_seq++, WF_CMD_CONNECT);
  wf_nla_put_u32(&b, WF_ATTR_IFINDEX, (u32)ifindex);
  wf_nla_put(&b, WF_ATTR_SSID, ssid, (int)wf_slen(ssid));
  wf_nla_put_u32(&b, WF_ATTR_AUTH_TYPE, WF_AUTHTYPE_OPEN);
  if (privacy) {
    wf_nla_put_u32(&b, WF_ATTR_PRIVACY, 1);
    wf_nla_put_u32(&b, WF_ATTR_WPA_VERSIONS, WF_WPA_VERSION_2);
    u32 c = WF_CIPHER_CCMP;
    wf_nla_put(&b, WF_ATTR_CIPHER_SUITES_PAIRWISE, &c, 4);
    u32 g = WF_CIPHER_CCMP;
    wf_nla_put(&b, WF_ATTR_CIPHER_SUITE_GROUP, &g, 4);
    u32 akm = WF_AKM_PSK;
    wf_nla_put(&b, WF_ATTR_AKM_SUITES, &akm, 4);
  } else {
    wf_nla_put_u32(&b, WF_ATTR_PRIVACY, 0);
  }
  wf_nl_finish(&b, hdr);
  return wf_nl_send(nl, b.b, b.n);
}

static int wf_cmd_disconnect(int nl, int ifindex) {
  wf_Buf b;
  b.n = 0;
  int hdr = b.n;
  wf_nl_hdr(&b, (u16)g_wf.nl_family, 1, (u32)wf_nl_seq++, WF_CMD_DISCONNECT);
  wf_nla_put_u32(&b, WF_ATTR_IFINDEX, (u32)ifindex);
  wf_nla_put_u32(&b, WF_ATTR_REASON_CODE, 3);
  wf_nl_finish(&b, hdr);
  return wf_nl_send(nl, b.b, b.n);
}

/* 安装密钥：NL80211_CMD_NEW_KEY */
static int wf_install_key(int nl, int ifindex, int keytype, int keyidx,
                          u32 cipher, const u8 *key, int klen, const u8 *mac) {
  wf_Buf b;
  b.n = 0;
  int hdr = b.n;
  wf_nl_hdr(&b, (u16)g_wf.nl_family, 1, (u32)wf_nl_seq++, WF_CMD_NEW_KEY);
  wf_nla_put_u32(&b, WF_ATTR_IFINDEX, (u32)ifindex);
  wf_nla_put_u32(&b, WF_ATTR_KEY_TYPE, (u32)keytype);
  wf_nla_put_u32(&b, WF_ATTR_KEY_IDX, (u32)keyidx);
  wf_nla_put_u32(&b, WF_ATTR_KEY_CIPHER, cipher);
  wf_nla_put(&b, WF_ATTR_KEY_DATA, key, klen);
  if (mac) wf_nla_put(&b, WF_ATTR_MAC, mac, 6);
  wf_nl_finish(&b, hdr);
  return wf_nl_send(nl, b.b, b.n);
}

/* ------------------------------------------------ WPA2 四次握手 */
/* EAPOL-Key 帧（RFC 4764 / IEEE 802.11i） */
typedef struct {
  u8 ver, type;
  u16 len;
  u8 desc_type;
  u16 key_info;
  u16 key_len;
  u8 replay[8];
  u8 nonce[32];
  u8 iv[16];
  u8 rsc[8];
  u8 id[8];
  u8 mic[16];
  u16 data_len;
  u8 data[256];
} wf_Eapol;

static int wf_eapol_parse(const u8 *p, int n, wf_Eapol *e) {
  if (n < 99) return 0;
  /* eth(14)+eapol(4)+key */
  if (p[12] != 0x88 || p[13] != 0x8e) return 0;
  const u8 *q = p + 14;
  e->ver = q[0]; e->type = q[1];
  e->len = (u16)((q[2] << 8) | q[3]);
  if (e->type != 3) return 0; /* EAPOL-Key */
  const u8 *k = q + 4;
  e->desc_type = k[0];
  e->key_info = (u16)((k[1] << 8) | k[2]);
  e->key_len = (u16)((k[3] << 8) | k[4]);
  for (int i = 0; i < 8; i++) e->replay[i] = k[5 + i];
  for (int i = 0; i < 32; i++) e->nonce[i] = k[13 + i];
  for (int i = 0; i < 16; i++) e->iv[i] = k[45 + i];
  for (int i = 0; i < 8; i++) e->rsc[i] = k[61 + i];
  for (int i = 0; i < 8; i++) e->id[i] = k[69 + i];
  for (int i = 0; i < 16; i++) e->mic[i] = k[77 + i];
  e->data_len = (u16)((k[93] << 8) | k[94]);
  int di = e->data_len;
  if (di > 256) di = 256;
  for (int i = 0; i < di; i++) e->data[i] = k[95 + i];
  return 1;
}

static int wf_eapol_build(const wf_Eapol *e, u8 *out, int cap) {
  if (cap < 14 + 4 + 95 + e->data_len) return -1;
  for (int i = 0; i < 6; i++) { out[i] = g_wf.ap_mac[i]; out[6 + i] = g_wf.sta_mac[i]; }
  out[12] = 0x88; out[13] = 0x8e;
  out[14] = e->ver; out[15] = e->type;
  u16 plen = (u16)(4 + 95 + e->data_len);
  out[16] = (u8)(plen >> 8); out[17] = (u8)plen;
  u8 *k = out + 18;
  k[0] = e->desc_type;
  k[1] = (u8)(e->key_info >> 8); k[2] = (u8)e->key_info;
  k[3] = (u8)(e->key_len >> 8); k[4] = (u8)e->key_len;
  for (int i = 0; i < 8; i++) k[5 + i] = e->replay[i];
  for (int i = 0; i < 32; i++) k[13 + i] = e->nonce[i];
  for (int i = 0; i < 16; i++) k[45 + i] = e->iv[i];
  for (int i = 0; i < 8; i++) k[61 + i] = e->rsc[i];
  for (int i = 0; i < 8; i++) k[69 + i] = e->id[i];
  for (int i = 0; i < 16; i++) k[77 + i] = e->mic[i];
  k[93] = (u8)(e->data_len >> 8); k[94] = (u8)e->data_len;
  for (int i = 0; i < e->data_len; i++) k[95 + i] = e->data[i];
  return 14 + 4 + 95 + e->data_len;
}

/* 对 EAPOL-Key 载荷算 MIC（HMAC-SHA1-128，key descriptor version 2） */
static void wf_mic(const u8 *kck, const u8 *eapol, int n, u8 mic[16]) {
  /* eapol: 14 eth + eapol header+key，MIC 字段在 18+77..93 置零 */
  u8 tmp[512];
  if (n > 512) n = 512;
  for (int i = 0; i < n; i++) tmp[i] = eapol[i];
  for (int i = 0; i < 16; i++) tmp[18 + 77 + i] = 0;
  u8 h[20];
  nc_hmac_sha1(kck, 16, tmp, (u32)n, h);
  for (int i = 0; i < 16; i++) mic[i] = h[i];
}

static void wf_derive_ptk(const u8 *pmk, const u8 *aa, const u8 *spa,
                          const u8 *anonce, const u8 *snonce, u8 ptk[64]) {
  u8 seed[76];
  int n = 0;
  /* min/max of MAC + nonce */
  int cmp = 0;
  for (int i = 0; i < 6; i++) if (aa[i] != spa[i]) { cmp = aa[i] < spa[i] ? -1 : 1; break; }
  const u8 *mac1 = cmp <= 0 ? aa : spa;
  const u8 *mac2 = cmp <= 0 ? spa : aa;
  for (int i = 0; i < 6; i++) seed[n++] = mac1[i];
  for (int i = 0; i < 6; i++) seed[n++] = mac2[i];
  int ncmp = 0;
  for (int i = 0; i < 32; i++) if (anonce[i] != snonce[i]) { ncmp = anonce[i] < snonce[i] ? -1 : 1; break; }
  const u8 *n1 = ncmp <= 0 ? anonce : snonce;
  const u8 *n2 = ncmp <= 0 ? snonce : anonce;
  for (int i = 0; i < 32; i++) seed[n++] = n1[i];
  for (int i = 0; i < 32; i++) seed[n++] = n2[i];
  nc_wpa_prf(pmk, 32, "Pairwise key expansion", seed, n, ptk, 64);
}

/* 由密码派生 PMK */
static void wf_psk_to_pmk(const char *pass, const char *ssid, u8 pmk[32]) {
  nc_pbkdf2_sha1((const u8 *)pass, (u32)wf_slen(pass),
                 (const u8 *)ssid, (u32)wf_slen(ssid), 4096, pmk, 32);
}

/* 解 GTK（key data 里 EAPOL-Key 描述符，未加密时简化处理） */
static void wf_try_parse_gtk(const wf_Eapol *e, u8 *gtk, int *glen) {
  /* 最小解析：找 KDE 0xdd:00:0f:ac:01 */
  int off = 0;
  while (off + 6 < e->data_len) {
    u8 type = e->data[off];
    if (type == 0xdd) {
      u8 dlen = e->data[off + 1];
      if (off + 2 + dlen <= e->data_len && dlen >= 6 &&
          e->data[off + 2] == 0x00 && e->data[off + 3] == 0x0f &&
          e->data[off + 4] == 0xac && e->data[off + 5] == 0x01) {
        /* GTK KDE: OUI+type(4) + keyid(1) + reserved(1) + gtk */
        int gl = dlen - 6;
        if (gl > 32) gl = 32;
        if (gl >= 16) {
          for (int i = 0; i < gl; i++) gtk[i] = e->data[off + 8 + i];
          *glen = gl;
        }
        return;
      }
    }
    off += 2 + e->data[off + 1];
  }
}

/* ------------------------------------------------ 主机假模式 */
#ifdef WEM_HOST_BUILD
static void wf_fake_fill(void) {
  g_wf.fake = 1;
  g_wf.naps = 3;
  const char *ss[] = { "Home-5G", "Cafe_WiFi", "wem-test" };
  for (int i = 0; i < 3; i++) {
    wf_Ap *ap = &g_wf.aps[i];
    for (int j = 0; j < (int)sizeof(*ap); j++) ((u8 *)ap)[j] = 0;
    int k = 0;
    for (; ss[i][k]; k++) ap->ssid[k] = ss[i][k];
    ap->ssid[k] = 0;
    ap->signal = -40 - i * 15;
    ap->freq = (i == 0) ? 5180 : 2412;
    ap->privacy = i == 1 ? 0 : 1;
    ap->wpa2 = i == 1 ? 0 : 1;
    for (int j = 0; j < 6; j++) ap->bssid[j] = (u8)(0x20 + i * 8 + j);
  }
  wf_scpy(g_wf.err, "", (int)sizeof(g_wf.err));
}
#endif

/* ------------------------------------------------ 公开 API */
static void wf_init(void) {
  for (int i = 0; i < (int)sizeof(g_wf); i++) ((u8 *)&g_wf)[i] = 0;
#ifdef WEM_HOST_BUILD
  if (getenv("P3_WIFI_FAKE")) {
    wf_fake_fill();
    wf_scpy(g_wf.ifname, "wlan0", (int)sizeof(g_wf.ifname));
    g_wf.ifindex = 4;
    g_wf.nl_family = 28;
    return;
  }
#endif
  const char *nm = "wlan0";
  int k = 0;
  while (nm[k]) { g_wf.ifname[k] = nm[k]; k++; }
  g_wf.ifname[k] = 0;
  g_wf.ifindex = wf_ifindex(g_wf.ifname);
}

static int wf_scan(void) {
  if (g_wf.fake) {
#ifdef WEM_HOST_BUILD
    wf_fake_fill();
    return g_wf.naps;
#else
    return 0;
#endif
  }
  wf_rfkill_unblock();
  if (!g_wf.ifindex) g_wf.ifindex = wf_ifindex(g_wf.ifname);
  if (!g_wf.ifindex) {
    /* wlan0 可能在驱动重绑后才出现：最多再等 2 秒 */
    for (int t = 0; t < 10 && !g_wf.ifindex; t++) {
      wf_msleep(200);
      g_wf.ifindex = wf_ifindex(g_wf.ifname);
    }
#ifndef WEM_HOST_BUILD
    /* 扫描时再绑一次：开机绑可能赶上固件还没拷完/helper 还挂着 */
    if (!g_wf.ifindex) {
      wf_scpy(g_wf.err, "正在重试绑定 Wi-Fi 驱动…", (int)sizeof(g_wf.err));
      fw_rebind_wifi(1); /* 用户主动扫描：允许拉 modem */
      for (int t = 0; t < 20 && !g_wf.ifindex; t++) {
        wf_msleep(200);
        g_wf.ifindex = wf_ifindex(g_wf.ifname);
      }
    }
#endif
    if (!g_wf.ifindex) {
      /* 分层诊断：到底是固件没拷上，还是驱动没绑定。
       * 内核 wlan_pld 主固件是 athwlan.bin/athsetup.bin（缺这两个 probe 必败），
       * WCNSS_qcom_cfg.ini/wlan_mac.bin 只是配置与 MAC。 */
      int have_ini = 0, have_fw = 0, have_main = 0;
#ifdef WEM_HOST_BUILD
      have_ini = (access("/lib/firmware/wlan/qca_cld/WCNSS_qcom_cfg.ini", 0) == 0);
      have_fw = (access("/lib/firmware/wlan_mac.bin", 0) == 0) ||
                (access("/lib/firmware/wlan/qca_cld/wlan_mac.bin", 0) == 0);
      have_main = (access("/lib/firmware/athwlan.bin", 0) == 0) &&
                  (access("/lib/firmware/athsetup.bin", 0) == 0);
#else
      {
        long fd = x_open("/lib/firmware/wlan/qca_cld/WCNSS_qcom_cfg.ini", 0);
        if (fd >= 0) { have_ini = 1; x_close(fd); }
        fd = x_open("/lib/firmware/wlan_mac.bin", 0);
        if (fd < 0) fd = x_open("/lib/firmware/wlan/qca_cld/wlan_mac.bin", 0);
        if (fd >= 0) { have_fw = 1; x_close(fd); }
        fd = x_open("/lib/firmware/athwlan.bin", 0);
        if (fd >= 0) { x_close(fd);
          fd = x_open("/lib/firmware/athsetup.bin", 0);
          if (fd >= 0) { have_main = 1; x_close(fd); }
        }
      }
#endif
      if (!have_main)
        wf_scpy(g_wf.err, "Wi-Fi 主固件缺失（缺 athwlan/athsetup，查 logdump [fwload]）", (int)sizeof(g_wf.err));
      else if (!have_ini && !have_fw)
        wf_scpy(g_wf.err, "Wi-Fi 固件未就位（原厂 firmware/modem 分区未挂上）", (int)sizeof(g_wf.err));
      else
        wf_scpy(g_wf.err, "Wi-Fi 驱动未绑定（固件已就位，查 logdump [fwload] rebind）", (int)sizeof(g_wf.err));
      g_wf.naps = 0;
      return 0;
    }
  }
  wf_iface_up(g_wf.ifname);
  g_wf.ifindex = wf_ifindex(g_wf.ifname);
  if (!g_wf.ifindex) {
    wf_scpy(g_wf.err, "wlan0 未就绪", (int)sizeof(g_wf.err));
    g_wf.naps = 0;
    return 0;
  }
  int nl = wf_nl_sock();
  if (nl < 0) { wf_scpy(g_wf.err, "netlink 打开失败", (int)sizeof(g_wf.err)); return 0; }
  if (g_wf.nl_family <= 0) {
    g_wf.nl_family = wf_resolve_family(nl, "nl80211");
    if (g_wf.nl_family <= 0) {
      wf_scpy(g_wf.err, "nl80211 驱动未就绪", (int)sizeof(g_wf.err));
      wf_nl_close(nl);
      g_wf.naps = 0;
      return 0;
    }
  }
  g_wf.naps = 0;
  g_wf.err[0] = 0;
  wf_trigger_scan(nl, g_wf.ifindex);
  /* 轮询扫描结果（dump），最长约 9 秒；2.5s / 5.5s 各补一次触发 */
  for (int t = 0; t < 18; t++) {
    wf_msleep(500);
    if (t == 5 || t == 11) wf_trigger_scan(nl, g_wf.ifindex);
    wf_get_scan(nl, g_wf.ifindex);
    if (g_wf.naps > 0) break;
    /* 排空残留 netlink 消息，避免污染下一轮 dump */
    u8 drain[512];
    for (int d = 0; d < 8; d++) {
      if (wf_nl_recv(nl, drain, sizeof(drain), 1) <= 0) break;
    }
  }
  wf_nl_close(nl);
  if (g_wf.naps == 0 && !g_wf.err[0]) {
    wf_scpy(g_wf.err, "未扫描到热点（附近没有 Wi-Fi 或信号太弱）", (int)sizeof(g_wf.err));
  }
  return g_wf.naps;
}

/* 连接：pass 为空 = 开放网络；否则 WPA2-PSK */
static int wf_connect(const char *ssid, const char *pass) {
  if (g_wf.fake) {
#ifdef WEM_HOST_BUILD
    if (pass && pass[0] && wf_slen(pass) < 8) {
      wf_scpy(g_wf.err, "密码至少 8 位", (int)sizeof(g_wf.err));
      return -1;
    }
    int k = 0;
    for (; ssid[k] && k < 63; k++) g_wf.ssid[k] = ssid[k];
    g_wf.ssid[k] = 0;
    g_wf.connected = 1;
    g_wf.handshake_done = pass && pass[0] ? 1 : 1;
    wf_scpy(g_wf.err, "", (int)sizeof(g_wf.err));
    return 0;
#else
    return -1;
#endif
  }
  wf_rfkill_unblock();
  wf_iface_up(g_wf.ifname);
  if (!g_wf.ifindex) g_wf.ifindex = wf_ifindex(g_wf.ifname);
  if (!g_wf.ifindex) { wf_scpy(g_wf.err, "wlan0 不存在", (int)sizeof(g_wf.err)); return -1; }
  int privacy = (pass && pass[0]) ? 1 : 0;

  if (privacy) {
    if (wf_slen(pass) < 8) { wf_scpy(g_wf.err, "密码至少 8 位", (int)sizeof(g_wf.err)); return -1; }
    wf_psk_to_pmk(pass, ssid, g_wf.pmk);
  }

  int nl = wf_nl_sock();
  if (nl < 0) { wf_scpy(g_wf.err, "netlink 打开失败", (int)sizeof(g_wf.err)); return -1; }
  if (g_wf.nl_family <= 0) {
    g_wf.nl_family = wf_resolve_family(nl, "nl80211");
    if (g_wf.nl_family <= 0) {
      wf_scpy(g_wf.err, "nl80211 驱动未就绪", (int)sizeof(g_wf.err));
      wf_nl_close(nl);
      return -1;
    }
  }
  /* 拿 STA MAC */
  {
    int fd = wf_nl_sock();
    (void)fd;
    /* 从 ifindex 对应接口读：用 /sys/class/net/wlan0/address 太绕，连接后再对账 */
    for (int i = 0; i < 6; i++) g_wf.sta_mac[i] = 0;
  }
  if (wf_cmd_connect(nl, g_wf.ifindex, ssid, privacy) < 0) {
    wf_scpy(g_wf.err, "连接命令失败", (int)sizeof(g_wf.err));
    wf_nl_close(nl);
    return -1;
  }
  int k = 0;
  for (; ssid[k] && k < 63; k++) g_wf.ssid[k] = ssid[k];
  g_wf.ssid[k] = 0;

  if (!privacy) {
    /* 开放网络：等 3 秒看链路 */
    for (int t = 0; t < 12; t++) {
      char carrier[8];
      char path[64];
      int n = 0;
      const char *a = "/sys/class/net/";
      while (*a) path[n++] = *a++;
      for (int i = 0; g_wf.ifname[i]; i++) path[n++] = g_wf.ifname[i];
      const char *b = "/carrier";
      while (*b) path[n++] = *b++;
      path[n] = 0;
#ifdef WEM_HOST_BUILD
      carrier[0] = '1'; carrier[1] = 0;
#else
      long fd = sc6(56 /*openat*/, -100, (long)path, 0, 0, 0, 0);
      carrier[0] = 0;
      if (fd >= 0) {
        long r = sc6(63 /*read*/, fd, (long)carrier, 4, 0, 0, 0);
        if (r > 0) { if (carrier[r < 4 ? r : 3]) carrier[r > 0 ? r - 1 : 0] = 0; }
        wf_nl_close(fd);
      }
#endif
      if (carrier[0] == '1') {
        g_wf.connected = 1;
        g_wf.handshake_done = 1;
        wf_scpy(g_wf.err, "", (int)sizeof(g_wf.err));
        wf_nl_close(nl);
        return 0;
      }
      wf_msleep(250);
    }
    wf_scpy(g_wf.err, "开放网络关联超时", (int)sizeof(g_wf.err));
    wf_nl_close(nl);
    return -1;
  }

  /* WPA2：开 packet socket 跑四次握手 */
  int raw = wf_raw_sock(g_wf.ifindex);
  if (raw < 0) {
    wf_scpy(g_wf.err, "无法打开 EAPOL 原始套接字", (int)sizeof(g_wf.err));
    wf_nl_close(nl);
    return -1;
  }
  int step = 0;
  u8 frame[1024];
  wf_Eapol e;
  int ok = 0;
  for (int t = 0; t < 40 && step < 4; t++) {
    int rn = wf_raw_recv(raw, frame, sizeof(frame));
    if (rn <= 0) { wf_msleep(50); continue; }
    if (!wf_eapol_parse(frame, rn, &e)) continue;
    u16 ki = e.key_info;
    int has_mic = (ki & 0x0100) != 0;
    int ack = (ki & 0x0080) != 0;
    int install = (ki & 0x0040) != 0;
    if (step == 0 && ack && !has_mic) {
      /* M1 */
      for (int i = 0; i < 32; i++) g_wf.anonce[i] = e.nonce[i];
      for (int i = 0; i < 6; i++) g_wf.ap_mac[i] = frame[6 + i]; /* 源 */
      for (int i = 0; i < 6; i++) g_wf.sta_mac[i] = frame[i];
      /* SNonce */
#ifdef WEM_HOST_BUILD
      for (int i = 0; i < 32; i++) g_wf.snonce[i] = (u8)(i * 17 + 5);
      g_wf.snonce[0] = 0x11; g_wf.snonce[1] = 0x22;
#else
      {
        long r = sc6(278 /*getrandom*/, (long)g_wf.snonce, 32, 0, 0, 0, 0);
        if (r != 32) for (int i = 0; i < 32; i++) g_wf.snonce[i] = (u8)(i * 31 + 7);
      }
#endif
      wf_derive_ptk(g_wf.pmk, g_wf.ap_mac, g_wf.sta_mac, g_wf.anonce, g_wf.snonce, g_wf.ptk);
      /* 发 M2 */
      wf_Eapol m2;
      for (int i = 0; i < (int)sizeof(m2); i++) ((u8 *)&m2)[i] = 0;
      m2.ver = 2; m2.type = 3;
      m2.desc_type = 2;
      m2.key_info = 0x010a; /* MIC + ACK? M2: MIC=1, ACK=0, S=0, ver=2 -> 0x010a */
      m2.key_info = 0x010a;
      for (int i = 0; i < 8; i++) m2.replay[i] = e.replay[i];
      for (int i = 0; i < 32; i++) m2.nonce[i] = g_wf.snonce[i];
      m2.data_len = 0;
      u8 out[256];
      int on = wf_eapol_build(&m2, out, sizeof(out));
      if (on > 0) {
        u8 mic[16];
        for (int i = 0; i < 16; i++) out[18 + 77 + i] = 0;
        wf_mic(g_wf.ptk, out, on, mic);
        for (int i = 0; i < 16; i++) out[18 + 77 + i] = mic[i];
        wf_raw_send(raw, out, on);
      }
      step = 1;
    } else if (step >= 1 && has_mic && (install || (ki & 0x0020) /*SECURE*/)) {
      /* M3 */
      for (int i = 0; i < 8; i++) g_wf.replay |= (u32)e.replay[i] << (8 * i);
      wf_try_parse_gtk(&e, g_wf.gtk, &g_wf.gtk_len);
      /* 校验 MIC */
      u8 mic[16], frame_copy[1024];
      int cn = rn < 1024 ? rn : 1024;
      for (int i = 0; i < cn; i++) frame_copy[i] = frame[i];
      for (int i = 0; i < 16; i++) frame_copy[18 + 77 + i] = 0;
      wf_mic(g_wf.ptk, frame_copy, cn, mic);
      int mic_ok = 1;
      for (int i = 0; i < 16; i++) if (mic[i] != e.mic[i]) mic_ok = 0;
      if (!mic_ok) {
        wf_scpy(g_wf.err, "WPA2 校验失败（密码错误？）", (int)sizeof(g_wf.err));
        break;
      }
      /* 发 M4 */
      wf_Eapol m4;
      for (int i = 0; i < (int)sizeof(m4); i++) ((u8 *)&m4)[i] = 0;
      m4.ver = 2; m4.type = 3; m4.desc_type = 2;
      m4.key_info = 0x030a; /* MIC+SECURE+ACK */
      for (int i = 0; i < 8; i++) m4.replay[i] = e.replay[i];
      u8 out4[256];
      int on4 = wf_eapol_build(&m4, out4, sizeof(out4));
      if (on4 > 0) {
        for (int i = 0; i < 16; i++) out4[18 + 77 + i] = 0;
        u8 mic4[16];
        wf_mic(g_wf.ptk, out4, on4, mic4);
        for (int i = 0; i < 16; i++) out4[18 + 77 + i] = mic4[i];
        wf_raw_send(raw, out4, on4);
      }
      /* 装密钥 */
      wf_install_key(nl, g_wf.ifindex, WF_KEYTYPE_PAIRWISE, 0, WF_CIPHER_CCMP,
                     g_wf.ptk + 32, 16, g_wf.ap_mac);
      if (g_wf.gtk_len >= 16) {
        wf_install_key(nl, g_wf.ifindex, WF_KEYTYPE_GROUP, 1, WF_CIPHER_CCMP,
                       g_wf.gtk, 16, 0);
      }
      g_wf.handshake_done = 1;
      g_wf.connected = 1;
      wf_scpy(g_wf.err, "", (int)sizeof(g_wf.err));
      ok = 1;
      step = 4;
    }
  }
  wf_raw_close(raw);
  wf_nl_close(nl);
  if (!ok && !g_wf.handshake_done) {
    if (!g_wf.err[0]) wf_scpy(g_wf.err, "WPA2 四次握手超时", (int)sizeof(g_wf.err));
    return -1;
  }
  return 0;
}

static void wf_disconnect(void) {
  if (g_wf.fake) {
    g_wf.connected = 0;
    g_wf.handshake_done = 0;
    return;
  }
  if (!g_wf.ifindex) return;
  int nl = wf_nl_sock();
  if (nl >= 0) {
    if (g_wf.nl_family > 0) wf_cmd_disconnect(nl, g_wf.ifindex);
    wf_nl_close(nl);
  }
  g_wf.connected = 0;
  g_wf.handshake_done = 0;
}

#endif /* P3_WIFI_H */
