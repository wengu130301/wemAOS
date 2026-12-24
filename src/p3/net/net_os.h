/* wemAOS P3.3 网络 OS 适配层（非阻塞 socket / 超时轮询 / 随机数）
 * 设备端：纯 Linux aarch64 syscall（无 libc）
 * 主机端（WEM_HOST_BUILD）：BSD/POSIX socket，供 sim 与主机联网单测使用
 */
#ifndef P3_NET_OS_H
#define P3_NET_OS_H

#ifdef WEM_HOST_BUILD
#ifdef _WIN32
/* ---------------- 主机端 · Win32（Winsock2，供 wemVM 的 Windows 版使用） ---------------- */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_n_wsa_ready = 0;
static void n_wsa_init(void) {
  if (g_n_wsa_ready) return;
  WSADATA w;
  if (WSAStartup(MAKEWORD(2, 2), &w) == 0) g_n_wsa_ready = 1;
}
static u64 n_now_ms(void) {
  static LARGE_INTEGER freq;
  LARGE_INTEGER now;
  if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&now);
  return (u64)((double)now.QuadPart * 1000.0 / (double)freq.QuadPart);
}
static u32 n_rand32(void) {
  u32 v = 0;
  arc4random_buf(&v, sizeof(v));
  return v;
}
static void n_rand_bytes(u8 *out, int n) { arc4random_buf(out, (size_t)n); }
static int n_socket(int type) {
  n_wsa_init();
  SOCKET s = socket(AF_INET, type, 0);
  if (s == INVALID_SOCKET) return -1;
  u_long on = 1;
  ioctlsocket(s, FIONBIO, &on); /* 非阻塞；Win32 没有 FD_CLOEXEC 等价物，子进程不继承即可 */
  return (int)s;
}
static int n_poll1(int fd, int wr, int timeout_ms) {
  WSAPOLLFD p;
  p.fd = (SOCKET)fd;
  p.events = (short)(wr ? POLLOUT : POLLIN);
  p.revents = 0;
  int r = WSAPoll(&p, 1, timeout_ms);
  if (r <= 0) return 0;
  if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
    if (!(p.revents & (POLLIN | POLLOUT))) return -1;
  }
  return 1;
}
static int n_connect_wait(int fd, u32 ip, u16 port, int timeout_ms) {
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = htons(port);
  sa.sin_addr.s_addr = htonl(ip);
  int r = connect((SOCKET)fd, (struct sockaddr *)&sa, sizeof(sa));
  if (r == 0) return 0;
  if (WSAGetLastError() != WSAEWOULDBLOCK) return -1;
  int pr = n_poll1(fd, 1, timeout_ms);
  if (pr <= 0) return -1;
  int err = 0;
  int el = (int)sizeof(err);
  if (getsockopt((SOCKET)fd, SOL_SOCKET, SO_ERROR, (char *)&err, &el) != 0 || err != 0) return -1;
  return 0;
}
static int n_send_wait(int fd, const void *buf, int len, int timeout_ms) {
  const u8 *p = (const u8 *)buf;
  int off = 0;
  u64 t0 = n_now_ms();
  while (off < len) {
    int remain = timeout_ms - (int)(n_now_ms() - t0);
    if (remain <= 0) return -1;
    int pr = n_poll1(fd, 1, remain);
    if (pr <= 0) return -1;
    int w = send((SOCKET)fd, (const char *)(p + off), len - off, 0);
    if (w < 0) {
      int e = WSAGetLastError();
      if (e == WSAEWOULDBLOCK || e == WSAEINTR) continue;
      return -1;
    }
    off += w;
  }
  return off;
}
/* 返回 >0 字节数；0 超时；-1 出错；-2 对端关闭 */
static int n_recv_wait(int fd, void *buf, int len, int timeout_ms) {
  u64 t0 = n_now_ms();
  for (;;) {
    int remain = timeout_ms - (int)(n_now_ms() - t0);
    if (remain <= 0) return 0;
    int pr = n_poll1(fd, 0, remain);
    if (pr == 0) return 0;
    if (pr < 0) return -2;
    int r = recv((SOCKET)fd, (char *)buf, len, 0);
    if (r == 0) return -2;
    if (r < 0) {
      int e = WSAGetLastError();
      if (e == WSAEWOULDBLOCK || e == WSAEINTR) continue;
      return -1;
    }
    return r;
  }
}
static void n_close(int fd) { if (fd >= 0) closesocket((SOCKET)fd); }

#else /* ---------------- 主机端 · POSIX（macOS / Linux） ---------------- */
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

static u64 n_now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (u64)ts.tv_sec * 1000ULL + (u64)ts.tv_nsec / 1000000ULL;
}
static u32 n_rand32(void) {
  u32 v = 0;
  arc4random_buf(&v, sizeof(v));
  return v;
}
static void n_rand_bytes(u8 *out, int n) { arc4random_buf(out, (size_t)n); }
static int n_socket(int type) {
  int fd = socket(AF_INET, type, 0);
  if (fd < 0) return -1;
  int fl = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, fl | O_NONBLOCK);
  fcntl(fd, F_SETFD, FD_CLOEXEC);
  return fd;
}
static int n_poll1(int fd, int wr, int timeout_ms) {
  struct pollfd p;
  p.fd = fd;
  p.events = (short)(wr ? POLLOUT : POLLIN);
  p.revents = 0;
  int r = poll(&p, 1, timeout_ms);
  if (r <= 0) return 0;
  if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
    /* 有事件也可能同时有数据；留给 recv 判断 EOF */
    if (!(p.revents & (POLLIN | POLLOUT))) return -1;
  }
  return 1;
}
static int n_connect_wait(int fd, u32 ip, u16 port, int timeout_ms) {
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = htons(port);
  sa.sin_addr.s_addr = htonl(ip);
  int r = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
  if (r == 0) return 0;
  if (errno != EINPROGRESS) return -1;
  int pr = n_poll1(fd, 1, timeout_ms);
  if (pr <= 0) return -1;
  int err = 0; socklen_t el = sizeof(err);
  if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err != 0) return -1;
  return 0;
}
static int n_send_wait(int fd, const void *buf, int len, int timeout_ms) {
  const u8 *p = (const u8 *)buf;
  int off = 0;
  u64 t0 = n_now_ms();
  while (off < len) {
    int remain = timeout_ms - (int)(n_now_ms() - t0);
    if (remain <= 0) return -1;
    int pr = n_poll1(fd, 1, remain);
    if (pr <= 0) return -1;
    ssize_t w = send(fd, p + off, (size_t)(len - off), 0);
    if (w < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
      return -1;
    }
    off += (int)w;
  }
  return off;
}
/* 返回 >0 字节数；0 超时；-1 出错；-2 对端关闭 */
static int n_recv_wait(int fd, void *buf, int len, int timeout_ms) {
  u64 t0 = n_now_ms();
  for (;;) {
    int remain = timeout_ms - (int)(n_now_ms() - t0);
    if (remain <= 0) return 0;
    int pr = n_poll1(fd, 0, remain);
    if (pr == 0) return 0;
    if (pr < 0) return -2;
    ssize_t r = recv(fd, buf, (size_t)len, 0);
    if (r == 0) return -2;
    if (r < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
      return -1;
    }
    return (int)r;
  }
}
static void n_close(int fd) { if (fd >= 0) close(fd); }

#endif /* _WIN32 */

#else /* ---------------- 设备端（aarch64 Linux syscall） ---------------- */

#define N_SYS_ppoll 73
#define N_SYS_getrandom 278
#define N_SYS_clock_gettime 113
#define N_SYS_socket 198
#define N_SYS_connect 203
#define N_SYS_sendto 206
#define N_SYS_recvfrom 207
#define N_SYS_setsockopt 208
#define N_SYS_getsockopt 209

#define N_AF_INET 2
#define N_SOCK_STREAM 1
#define N_SOCK_DGRAM 2
#define N_SOCK_NONBLOCK 04000
#define N_SOCK_CLOEXEC 02000000
#define N_SOL_SOCKET 1
#define N_SO_ERROR 4

struct n_pollfd { int fd; short events; short revents; };
struct n_ts { i64 sec; i64 nsec; };
struct n_sockaddr_in { u16 family; u16 port_be; u32 addr_be; u8 zero[8]; };

static int n_sys_ret(long r) { return (r < 0 && r > -4096) ? -1 : (int)r; }

static u64 n_now_ms(void) {
  struct n_ts ts;
  ts.sec = 0; ts.nsec = 0;
  sc3(N_SYS_clock_gettime, 1 /* CLOCK_MONOTONIC */, (long)&ts, 0);
  return (u64)ts.sec * 1000ULL + (u64)ts.nsec / 1000000ULL;
}
static u32 n_rand32(void) {
  u32 v = 0;
  long r = sc3(N_SYS_getrandom, (long)&v, 4, 0);
  if (r != 4) v = (u32)(n_now_ms() * 2654435761u) ^ 0x9e3779b9u;
  return v;
}
static void n_rand_bytes(u8 *out, int n) {
  long r = sc3(N_SYS_getrandom, (long)out, n, 0);
  if (r == n) return;
  u32 x = n_rand32() | 1u;
  for (int i = 0; i < n; i++) {
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    out[i] = (u8)(x & 0xff);
  }
}
static int n_socket(int type) {
  long r = sc6(N_SYS_socket, N_AF_INET, (long)type | N_SOCK_NONBLOCK | N_SOCK_CLOEXEC, 0, 0, 0, 0);
  return (r < 0) ? -1 : (int)r;
}
static int n_poll1(int fd, int wr, int timeout_ms) {
  struct n_pollfd p;
  struct n_ts ts;
  p.fd = fd;
  p.events = wr ? 0x004 : 0x001;
  p.revents = 0;
  if (timeout_ms < 0) timeout_ms = 0;
  ts.sec = timeout_ms / 1000;
  ts.nsec = (i64)(timeout_ms % 1000) * 1000000LL;
  long r = sc6(N_SYS_ppoll, (long)&p, 1, (long)&ts, 0, 0, 0);
  if (r <= 0) return (int)r;            /* 0 超时；<0 出错 */
  if (p.revents & 0x008) return -1;     /* POLLERR */
  if (p.revents & 0x001) return 1;
  if (p.revents & 0x004) return 1;
  return 1;
}
static void n_set_addr(struct n_sockaddr_in *sa, u32 ip, u16 port) {
  sa->family = (u16)N_AF_INET;
  sa->port_be = (u16)((port >> 8) | (port << 8));
  sa->addr_be = ((ip & 0xffu) << 24) | ((ip & 0xff00u) << 8) | ((ip >> 8) & 0xff00u) | ((ip >> 24) & 0xffu);
  for (int i = 0; i < 8; i++) sa->zero[i] = 0;
}
static int n_connect_wait(int fd, u32 ip, u16 port, int timeout_ms) {
  struct n_sockaddr_in sa;
  n_set_addr(&sa, ip, port);
  long r = sc3(N_SYS_connect, fd, (long)&sa, (long)sizeof(sa));
  if (r == 0) return 0;
  if (r != -115 && r != -114) return -1;  /* EINPROGRESS / EALREADY */
  if (n_poll1(fd, 1, timeout_ms) <= 0) return -1;
  int err = 0;
  unsigned int el = 4;
  long g = sc6(N_SYS_getsockopt, fd, N_SOL_SOCKET, N_SO_ERROR, (long)&err, (long)&el, 0);
  if (g < 0 || err != 0) return -1;
  return 0;
}
static int n_send_wait(int fd, const void *buf, int len, int timeout_ms) {
  const u8 *p = (const u8 *)buf;
  int off = 0;
  u64 t0 = n_now_ms();
  while (off < len) {
    int remain = timeout_ms - (int)(n_now_ms() - t0);
    if (remain <= 0) return -1;
    int pr = n_poll1(fd, 1, remain);
    if (pr <= 0) return -1;
    long w = sc6(N_SYS_sendto, fd, (long)(p + off), (long)(len - off), 0x4000 /*MSG_NOSIGNAL*/, 0, 0);
    if (w == -11 || w == -4) continue;  /* EAGAIN / EINTR */
    if (w < 0) return -1;
    off += (int)w;
  }
  return off;
}
static int n_recv_wait(int fd, void *buf, int len, int timeout_ms) {
  u64 t0 = n_now_ms();
  for (;;) {
    int remain = timeout_ms - (int)(n_now_ms() - t0);
    if (remain <= 0) return 0;
    int pr = n_poll1(fd, 0, remain);
    if (pr == 0) return 0;
    if (pr < 0) return -2;
    long r = sc6(N_SYS_recvfrom, fd, (long)buf, (long)len, 0, 0, 0);
    if (r == 0) return -2;
    if (r == -11 || r == -4) continue;
    if (r < 0) return -1;
    return (int)r;
  }
}
static void n_close(int fd) { if (fd >= 0) sc1(57, fd); }
#endif

/* 通用：IPv4 点分十进制解析（主机字节序 u32） */
static int n_parse_ip(const char *s, u32 *out) {
  u32 v = 0;
  int part = 0, nd = 0;
  while (*s) {
    if (*s >= '0' && *s <= '9') {
      part = part * 10 + (*s - '0');
      if (part > 255) return 0;
      nd = 1;
    } else if (*s == '.') {
      if (!nd) return 0;
      v = (v << 8) | (u32)part;
      part = 0; nd = 0;
      if (++nd < 0) return 0;
    } else return 0;
    s++;
  }
  if (!nd) return 0;
  v = (v << 8) | (u32)part;
  *out = v;
  return 1;
}
static void n_ip_str(u32 ip, char *out) {
  int n = 0;
  for (int i = 3; i >= 0; i--) {
    unsigned v = (ip >> (i * 8)) & 0xff;
    char b[4]; int bn = 0;
    if (v == 0) b[bn++] = '0';
    while (v) { b[bn++] = (char)('0' + v % 10); v /= 10; }
    while (bn) out[n++] = b[--bn];
    if (i) out[n++] = '.';
  }
  out[n] = 0;
}
static int n_looks_like_ipv4(const char *s) {
  u32 ip;
  for (const char *p = s; *p; p++) if (!((*p >= '0' && *p <= '9') || *p == '.')) return 0;
  return n_parse_ip(s, &ip);
}

#endif
