/* wemAOS P3.3 联网核心：DNS / NTP / HTTP(S) 抓取（设备与主机共用，靠 net_os.h 适配 socket）
 * 注意：TLS 不校验证书（见 tls.h），只用于个人设备上的普通网页阅读。
 */
#ifndef P3_NET_NETCORE_H
#define P3_NET_NETCORE_H

#include "crypto.h"
#include "net_os.h"
#include "tls.h"

typedef struct {
  u32 dns1, dns2;
  int have_dns;
} nc_NetCfg;
static nc_NetCfg g_nc_cfg;

static void net_set_dns(u32 d1, u32 d2) {
  g_nc_cfg.dns1 = d1;
  g_nc_cfg.dns2 = d2;
  g_nc_cfg.have_dns = (d1 != 0 || d2 != 0);
}

static u32 net_get_dns(int idx) {
  if (idx == 0 && g_nc_cfg.dns1) return g_nc_cfg.dns1;
  if (idx == 1 && g_nc_cfg.dns2) return g_nc_cfg.dns2;
  return 0;
}

/* ------------------------------------------------------------ 小工具 */
static int nc_slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }
static void nc_scopy(char *d, const char *s, int cap) {
  int i = 0;
  if (!s || cap <= 0) return;
  while (s[i] && i < cap - 1) { d[i] = s[i]; i++; }
  d[i] = 0;
}
static int nc_same(const char *a, const char *b) {
  while (*a && *b) { if (*a != *b) return 0; a++; b++; }
  return *a == *b;
}
static int nc_prefix(const char *s, const char *p) {
  while (*p) { if (*s != *p) return 0; s++; p++; }
  return 1;
}
static void nc_dbuf_append(char *err, u32 cap, const char *s) {
  if (!err || cap == 0) return;
  u32 n = 0; while (err[n] && n < cap - 1) n++;
  while (*s && n < cap - 1) err[n++] = *s++;
  err[n] = 0;
}

/* ------------------------------------------------------------ DNS A 记录查询 */
static int dns_skip_name(const u8 *p, u32 len, u32 *off) {
  u32 o = *off;
  int guard = 0;
  while (o < len) {
    u8 l = p[o];
    if (l == 0) { o++; *off = o; return 1; }
    if ((l & 0xC0) == 0xC0) {
      if (o + 1 >= len) return 0;
      *off = o + 2;
      return 1;
    }
    if ((l & 0xC0) != 0) return 0;
    o += 1 + l;
    if (++guard > 64) return 0;
  }
  return 0;
}

static u32 dns_query_server(const char *name, u32 server_ip, int timeout_ms) {
  u8 q[512];
  u32 n = 0;
  u16 id = (u16)(n_rand32() & 0xffff);
  q[n++] = (u8)(id >> 8); q[n++] = (u8)id;
  q[n++] = 0x01; q[n++] = 0x00; /* RD */
  q[n++] = 0; q[n++] = 1;       /* QDCOUNT */
  q[n++] = 0; q[n++] = 0;       /* ANCOUNT */
  q[n++] = 0; q[n++] = 0;       /* NSCOUNT */
  q[n++] = 0; q[n++] = 0;       /* ARCOUNT */
  const char *s = name;
  int total = 0;
  while (*s) {
    const char *dot = s;
    while (*dot && *dot != '.') dot++;
    int l = (int)(dot - s);
    if (l <= 0 || l > 63 || n + l + 2 >= sizeof(q)) return 0;
    q[n++] = (u8)l;
    for (int i = 0; i < l; i++) q[n++] = (u8)s[i];
    total += l + 1;
    if (total > 250) return 0;
    if (*dot == '.') s = dot + 1; else s = dot;
  }
  q[n++] = 0;
  q[n++] = 0; q[n++] = 1; /* QTYPE A */
  q[n++] = 0; q[n++] = 1; /* QCLASS IN */

  int fd = n_socket(2 /* DGRAM */);
  if (fd < 0) return 0;
  if (n_connect_wait(fd, server_ip, 53, timeout_ms) != 0) { n_close(fd); return 0; }
  if (n_send_wait(fd, q, (int)n, timeout_ms) != (int)n) { n_close(fd); return 0; }
  u8 r[1024];
  int rl = n_recv_wait(fd, r, sizeof(r), timeout_ms);
  n_close(fd);
  if (rl < 12) return 0;
  if (r[0] != (u8)(id >> 8) || r[1] != (u8)id) return 0;
  if ((r[3] & 0x0f) != 0) return 0;
  u16 qd = (u16)((r[4] << 8) | r[5]);
  u16 an = (u16)((r[6] << 8) | r[7]);
  u32 off = 12;
  for (u16 i = 0; i < qd; i++) {
    if (!dns_skip_name(r, (u32)rl, &off)) return 0;
    if (off + 4 > (u32)rl) return 0;
    off += 4;
  }
  for (u16 i = 0; i < an; i++) {
    if (!dns_skip_name(r, (u32)rl, &off)) return 0;
    if (off + 10 > (u32)rl) return 0;
    u16 type = (u16)((r[off] << 8) | r[off + 1]);
    u16 cls = (u16)((r[off + 2] << 8) | r[off + 3]);
    u16 rdlen = (u16)((r[off + 8] << 8) | r[off + 9]);
    off += 10;
    if (off + rdlen > (u32)rl) return 0;
    if (type == 1 && cls == 1 && rdlen == 4) {
      return ((u32)r[off] << 24) | ((u32)r[off + 1] << 16) | ((u32)r[off + 2] << 8) | r[off + 3];
    }
    off += rdlen;
  }
  return 0;
}

/* 解析域名（或直接 IPv4），失败返回 0 */
static u32 net_resolve(const char *host, int timeout_ms) {
  u32 ip = 0;
  if (n_looks_like_ipv4(host)) {
    n_parse_ip(host, &ip);
    return ip;
  }
  u32 servers[6];
  int ns = 0;
  if (g_nc_cfg.dns1) servers[ns++] = g_nc_cfg.dns1;
  if (g_nc_cfg.dns2 && g_nc_cfg.dns2 != g_nc_cfg.dns1) servers[ns++] = g_nc_cfg.dns2;
  /* 公共 DNS 兜底（用户网络若劫持/不通会顺延下一个） */
  servers[ns++] = 223u << 24 | 5u << 16 | 5u << 8 | 5u;      /* 223.5.5.5 阿里 */
  servers[ns++] = 119u << 24 | 29u << 16 | 29u << 8 | 29u;   /* 119.29.29.29 腾讯 */
  servers[ns++] = 114u << 24 | 114u << 16 | 114u << 8 | 114u;/* 114.114.114.114 */
  servers[ns++] = 8u << 24 | 8u << 16 | 8u << 8 | 8u;        /* 8.8.8.8 */
  if (timeout_ms <= 0) timeout_ms = 1500;
  u64 deadline = n_now_ms() + (u64)timeout_ms;
  for (int i = 0; i < ns; i++) {
    u64 now = n_now_ms();
    if (now >= deadline) break;
    int rem = (int)(deadline - now);
    int left = ns - i;
    int slice = rem / left;
    if (slice < 350 && rem > 350) slice = 350;   /* 单次 DNS 至少 350ms，但不超过剩余总预算 */
    if (slice > rem) slice = rem;
    ip = dns_query_server(host, servers[i], slice);
    if (ip) return ip;
  }
  return 0;
}

/* ------------------------------------------------------------ SNTP */
static i64 ntp_query_ip(u32 ip, int timeout_ms) {
  u8 pkt[48];
  for (int i = 0; i < 48; i++) pkt[i] = 0;
  pkt[0] = 0x23; /* LI=0 VN=4 mode=3 */
  int fd = n_socket(2);
  if (fd < 0) return 0;
  i64 result = 0;
  if (n_connect_wait(fd, ip, 123, timeout_ms) == 0 &&
      n_send_wait(fd, pkt, 48, timeout_ms) == 48) {
    u8 r[64];
    int rl = n_recv_wait(fd, r, sizeof(r), timeout_ms);
    if (rl >= 48 && (r[0] & 7) == 4 && r[1] != 0) {
      u32 sec = ((u32)r[40] << 24) | ((u32)r[41] << 16) | ((u32)r[42] << 8) | r[43];
      if (sec > 2208988800u) {
        i64 ep = (i64)(sec - 2208988800u);
        if (ep > 1577836800LL && ep < 2500000000LL) result = ep;
      }
    }
  }
  n_close(fd);
  return result;
}

/* 依次尝试服务器（域名或 IP），成功返回 epoch 并写出所用服务器名 */
static i64 net_ntp_sync(const char *const *servers, int nsrv, char *used, int ucap, int timeout_ms) {
  if (timeout_ms <= 0) timeout_ms = 1500;
  u64 deadline = n_now_ms() + (u64)timeout_ms;
  for (int i = 0; i < nsrv; i++) {
    u64 now = n_now_ms();
    if (now >= deadline) break;
    int rem = (int)(deadline - now);
    int left = nsrv - i;
    int rto = rem / left;
    if (rto < 250 && rem > 250) rto = 250;
    if (rto > rem) rto = rem;
    u32 ip = net_resolve(servers[i], rto);
    if (!ip) continue;
    now = n_now_ms();
    if (now >= deadline) break;
    int qto = (int)(deadline - now);
    i64 ep = ntp_query_ip(ip, qto);
    if (ep > 0) {
      if (used && ucap > 0) nc_scopy(used, servers[i], ucap);
      return ep;
    }
  }
  return 0;
}

/* ------------------------------------------------------------ HTTP / HTTPS */
typedef struct {
  char url[640];
  char host[128];
  char path[512];
  u16 port;
  int https;
} nc_Url;

static int nc_parse_url(const char *url, nc_Url *u) {
  u->url[0] = 0; u->host[0] = 0; u->port = 80; u->https = 0;
  nc_scopy(u->path, "/", sizeof(u->path));
  int n = 0;
  while (url[n] && n < (int)sizeof(u->url) - 1) { u->url[n] = url[n]; n++; }
  u->url[n] = 0;
  const char *p = url;
  if (nc_prefix(p, "http://")) { u->https = 0; p += 7; }
  else if (nc_prefix(p, "https://")) { u->https = 1; u->port = 443; p += 8; }
  else if (nc_prefix(p, "//")) { p += 2; }
  else return 0;
  const char *h = p;
  while (*p && *p != '/' && *p != '?' && *p != '#') p++;
  int hl = (int)(p - h);
  if (hl <= 0 || hl >= (int)sizeof(u->host)) return 0;
  /* 拆分 host:port */
  const char *colon = 0;
  for (int i = 0; i < hl; i++) if (h[i] == ':') colon = h + i;
  int hn = hl;
  if (colon) {
    hn = (int)(colon - h);
    int pv = 0;
    for (const char *q = colon + 1; q < h + hl; q++) {
      if (*q < '0' || *q > '9') return 0;
      pv = pv * 10 + (*q - '0');
      if (pv > 65535) return 0;
    }
    if (pv > 0) u->port = (u16)pv;
  }
  if (hn <= 0 || hn >= (int)sizeof(u->host)) return 0;
  for (int i = 0; i < hn; i++) u->host[i] = h[i];
  u->host[hn] = 0;
  if (*p == '\0') { nc_scopy(u->path, "/", sizeof(u->path)); }
  else {
    const char *hsh = p;
    while (*hsh && *hsh != '#') hsh++;
    int pl = (int)(hsh - p);
    if (pl >= (int)sizeof(u->path)) pl = (int)sizeof(u->path) - 1;
    for (int i = 0; i < pl; i++) u->path[i] = p[i];
    u->path[pl] = 0;
  }
  return 1;
}

static int nc_lower_eq(const char *a, const char *b, int n) {
  for (int i = 0; i < n; i++) {
    char x = a[i], y = b[i];
    if (x >= 'A' && x <= 'Z') x += 32;
    if (y >= 'A' && y <= 'Z') y += 32;
    if (x != y) return 0;
  }
  return 1;
}
static const char *nc_find_header_end(const u8 *buf, u32 len) {
  for (u32 i = 0; i + 4 <= len; i++) {
    if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') return (const char *)(buf + i);
  }
  return 0;
}
/* 在响应头里找某 header 的值（返回拷贝到 out） */
static int nc_header_val(const char *hdrs, u32 hlen, const char *name, char *out, int cap) {
  int nl = nc_slen(name);
  u32 i = 0;
  while (i < hlen) {
    u32 ls = i;
    while (i < hlen && hdrs[i] != '\n') i++;
    u32 le = i;
    if (le > ls && hdrs[le - 1] == '\r') le--;
    if (le - ls > (u32)nl + 1 && nc_lower_eq(hdrs + ls, name, nl) && hdrs[ls + nl] == ':') {
      u32 vs = ls + (u32)nl + 1;
      while (vs < le && hdrs[vs] == ' ') vs++;
      int k = 0;
      while (vs < le && k < cap - 1) out[k++] = hdrs[vs++];
      out[k] = 0;
      return 1;
    }
    if (i < hlen && hdrs[i] == '\n') i++;
  }
  return 0;
}
/* 相对 Location 解析为绝对 URL */
static void nc_resolve_location(const nc_Url *base, const char *loc, char *out, int cap) {
  if (nc_prefix(loc, "http://") || nc_prefix(loc, "https://")) { nc_scopy(out, loc, cap); return; }
  char tmp[768];
  int n = 0;
  const char *pre = base->https ? "https://" : "http://";
  while (*pre && n < (int)sizeof(tmp) - 1) tmp[n++] = *pre++;
  const char *h = base->host;
  while (*h && n < (int)sizeof(tmp) - 1) tmp[n++] = *h++;
  if (loc[0] == '/') {
    const char *p = loc;
    while (*p && n < (int)sizeof(tmp) - 1) tmp[n++] = *p++;
  } else {
    const char *p = base->path;
    const char *last = p;
    for (const char *q = p; *q; q++) if (*q == '/') last = q;
    while (p <= last && n < (int)sizeof(tmp) - 1) tmp[n++] = *p++;
    p = loc;
    while (*p && n < (int)sizeof(tmp) - 1) tmp[n++] = *p++;
  }
  tmp[n] = 0;
  nc_scopy(out, tmp, cap);
}

/* HTTP/1.1 body 解码（chunked）到位移后的缓冲区 */
static u32 nc_unchunk(u8 *buf, u32 len) {
  u32 r = 0, w = 0;
  while (r < len) {
    u32 sz = 0;
    int digits = 0;
    while (r < len) {
      u8 c = buf[r++];
      if (c == '\r') { if (r < len && buf[r] == '\n') r++; break; }
      if (c == ';') { while (r < len && buf[r] != '\n') r++; if (r < len) r++; break; }
      int v = -1;
      if (c >= '0' && c <= '9') v = c - '0';
      else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
      if (v < 0) return 0;
      sz = sz * 16 + (u32)v;
      digits++;
      if (sz > 64u * 1024u * 1024u) return 0;
    }
    if (!digits) break;
    if (sz == 0) break;
    u32 take = sz < len - r ? sz : len - r;
    for (u32 i = 0; i < take; i++) buf[w++] = buf[r + i];
    r += take;
    if (r + 2 <= len && buf[r] == '\r' && buf[r + 1] == '\n') r += 2;
    else if (r < len && buf[r] == '\n') r++;
  }
  return w;
}

static u8 g_nc_tx[1024];
static u8 g_nc_rx[70000];
static nc_tls g_nc_tls;

/* 获取 URL 内容（跟随最多 3 次重定向）。
 * out 大小 cap（含结尾 0）；成功返回 0，body 长度写到 *outlen，HTTP 状态码写 *status_out。
 * 失败返回 <0，原因写入 err。 */
static int net_http_get_t(const char *url, u8 *out, u32 cap, u32 *outlen, int *status_out,
                          char *final_url, int furl_cap, char *err, int errcap, int tmo) {
  char cur[640];
  nc_scopy(cur, url, sizeof(cur));
  if (err && errcap > 0) err[0] = 0;
  if (outlen) *outlen = 0;
  if (status_out) *status_out = 0;
  if (tmo <= 0) tmo = 6000;
#ifdef WEM_HOST_BUILD
  if (getenv("P3_NET_OFF") && getenv("P3_NET_OFF")[0] == '1') {
    if (err) nc_dbuf_append(err, (u32)errcap, "网络不可用（离线测试模式）");
    return -20;
  }
#endif
  u64 deadline = n_now_ms() + (u64)tmo;
  for (int hop = 0; hop <= 3; hop++) {
    u64 now = n_now_ms();
    if (now >= deadline) { if (err) nc_dbuf_append(err, (u32)errcap, "请求超时"); return -12; }
    int rem = (int)(deadline - now);
    nc_Url u;
    if (!nc_parse_url(cur, &u)) { if (err) nc_dbuf_append(err, (u32)errcap, "URL 格式不支持"); return -1; }
    u32 ip = net_resolve(u.host, rem);
    if (!ip) { if (err) { nc_dbuf_append(err, (u32)errcap, "无法解析域名 "); nc_dbuf_append(err, (u32)errcap, u.host); } return -2; }
    now = n_now_ms();
    if (now >= deadline) { if (err) nc_dbuf_append(err, (u32)errcap, "请求超时"); return -12; }
    int cto = (int)(deadline - now);
    if (cto < 100) cto = 100;
    /* 构造请求 */
    int tn = 0;
    const char *g1 = "GET "; while (*g1) g_nc_tx[tn++] = (u8)*g1++;
    for (int i = 0; u.path[i] && tn < 500; i++) g_nc_tx[tn++] = (u8)u.path[i];
    const char *g2 = " HTTP/1.1\r\nHost: "; while (*g2) g_nc_tx[tn++] = (u8)*g2++;
    for (int i = 0; u.host[i] && tn < 600; i++) g_nc_tx[tn++] = (u8)u.host[i];
    if (u.port != (u.https ? 443 : 80)) {
      g_nc_tx[tn++] = ':';
      int pn = 0; int pv = u.port;
      char tb[8]; while (pv) { tb[pn++] = (char)('0' + pv % 10); pv /= 10; }
      for (int i = pn - 1; i >= 0; i--) g_nc_tx[tn++] = (u8)tb[i];
    }
    const char *g3 = "\r\nUser-Agent: Mozilla/5.0 (Linux; wemAOS) AppleWebKit/537.36 (KHTML, like Gecko) wemBrowser/1.0\r\n"
                     "Accept: text/html,application/xhtml+xml,text/plain;q=0.9,*/*;q=0.8\r\n"
                     "Accept-Language: zh-CN,zh;q=0.9,en;q=0.6\r\n"
                     "Accept-Encoding: identity\r\nConnection: close\r\n\r\n";
    while (*g3 && tn < (int)sizeof(g_nc_tx) - 1) g_nc_tx[tn++] = (u8)*g3++;

    u32 total = 0;
    if (u.https) {
      int r = tls_connect(&g_nc_tls, u.host, ip, u.port, cto);
      if (r != 0) {
        if (err) { nc_dbuf_append(err, (u32)errcap, "HTTPS 握手失败("); nc_dbuf_append(err, (u32)errcap, tls_errstr(&g_nc_tls)); nc_dbuf_append(err, (u32)errcap, ")"); }
        g_nc_tls.failed = 1;
        tls_close(&g_nc_tls);
        return -3;
      }
      if (tls_write(&g_nc_tls, g_nc_tx, (u32)tn, cto) != tn) {
        tls_close(&g_nc_tls);
        if (err) nc_dbuf_append(err, (u32)errcap, "HTTPS 发送失败");
        return -4;
      }
      while (total < sizeof(g_nc_rx) - 1) {
        now = n_now_ms();
        if (now >= deadline) break;
        int rt = (int)(deadline - now);
        int r = tls_read(&g_nc_tls, g_nc_rx + total, (u32)(sizeof(g_nc_rx) - 1 - total), rt);
        if (r > 0) { total += (u32)r; continue; }
        break;
      }
      tls_close(&g_nc_tls);
    } else {
      int fd = n_socket(1);
      if (fd < 0) { if (err) nc_dbuf_append(err, (u32)errcap, "socket 失败"); return -5; }
      if (n_connect_wait(fd, ip, u.port, cto) != 0) {
        n_close(fd);
        if (err) nc_dbuf_append(err, (u32)errcap, "连接超时");
        return -6;
      }
      if (n_send_wait(fd, g_nc_tx, tn, cto) != tn) { n_close(fd); if (err) nc_dbuf_append(err, (u32)errcap, "HTTP 发送失败"); return -7; }
      while (total < sizeof(g_nc_rx) - 1) {
        now = n_now_ms();
        if (now >= deadline) break;
        int rt = (int)(deadline - now);
        int r = n_recv_wait(fd, g_nc_rx + total, (int)(sizeof(g_nc_rx) - 1 - total), rt);
        if (r > 0) { total += (u32)r; continue; }
        break;
      }
      n_close(fd);
    }
    if (total < 12) { if (err) nc_dbuf_append(err, (u32)errcap, "服务器无响应"); return -8; }
    if (!(g_nc_rx[0] == 'H' && g_nc_rx[1] == 'T' && g_nc_rx[2] == 'T' && g_nc_rx[3] == 'P')) {
      if (err) nc_dbuf_append(err, (u32)errcap, "响应异常（非 HTTP）");
      return -9;
    }
    int st = 0;
    u32 k = 9;
    while (k < total && g_nc_rx[k] >= '0' && g_nc_rx[k] <= '9') { st = st * 10 + (g_nc_rx[k] - '0'); k++; }
    const char *he = nc_find_header_end(g_nc_rx, total);
    if (!he) { if (err) nc_dbuf_append(err, (u32)errcap, "响应头不完整"); return -10; }
    u32 hlen = (u32)(he - (const char *)g_nc_rx);
    u32 bstart = hlen + 4;
    /* 重定向 */
    if ((st == 301 || st == 302 || st == 303 || st == 307 || st == 308) && hop < 3) {
      char loc[640];
      if (nc_header_val((const char *)g_nc_rx, hlen, "Location", loc, sizeof(loc))) {
        char nxt[640];
        nc_resolve_location(&u, loc, nxt, sizeof(nxt));
        nc_scopy(cur, nxt, sizeof(cur));
        continue;
      }
    }
    if (status_out) *status_out = st;
    if (final_url && furl_cap > 0) nc_scopy(final_url, cur, furl_cap);
    /* body */
    u32 blen = total - bstart;
    u8 *body = g_nc_rx + bstart;
    char te[64];
    if (nc_header_val((const char *)g_nc_rx, hlen, "Transfer-Encoding", te, sizeof(te)) &&
        (te[0] == 'c' || te[0] == 'C')) {
      blen = nc_unchunk(body, blen);
    }
    u32 outcap = cap > 0 ? cap - 1 : 0;
    if (blen > outcap) blen = outcap;
    if (out && outcap) {
      for (u32 i = 0; i < blen; i++) out[i] = body[i];
      out[blen] = 0;
    }
    if (outlen) *outlen = blen;
    return 0;
  }
  if (err) nc_dbuf_append(err, (u32)errcap, "重定向次数过多");
  return -11;
}

static int net_http_get(const char *url, u8 *out, u32 cap, u32 *outlen, int *status_out,
                        char *final_url, int furl_cap, char *err, int errcap) {
  return net_http_get_t(url, out, cap, outlen, status_out, final_url, furl_cap, err, errcap, 6000);
}

#endif
