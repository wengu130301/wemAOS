/* 主机联网单测：DNS / NTP / HTTP / TLS1.3 / TLS1.2 抓取（需本机联网；只做自测，不参与构建） */
#include <stdio.h>
#include <string.h>
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32;
typedef unsigned long long u64; typedef long long i64;
#define WEM_HOST_BUILD 1
#include "../net/netcore.h"

static int fails = 0;
static void show_body_head(const u8 *b, u32 n) {
  u32 m = n < 120 ? n : 120;
  printf("     body[%u]: ", n);
  for (u32 i = 0; i < m; i++) { char c = (char)b[i]; putchar(c == '\n' || c == '\r' ? ' ' : (c >= 32 && c < 127 ? c : '.')); }
  printf("\n");
}
int main(int argc, char **argv) {
  u32 ip;
  if (n_parse_ip("127.0.0.1", &ip)) printf("[ OK ] parse ip %u.%u.%u.%u\n", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255); else { printf("[FAIL] parse ip\n"); fails++; }
  if (argc > 1 && strcmp(argv[1], "local") == 0) {
    /* 本地服务模式：argv[2]=url */
    static u8 body[65536];
    u32 bl = 0; int st = 0; char err[128] = "", final[640] = "";
    int r = net_http_get(argv[2], body, sizeof(body), &bl, &st, final, sizeof(final), err, sizeof(err));
    printf("[%s] local GET %s r=%d st=%d len=%u err=%s\n", (r == 0 && st == 200) ? " OK " : "FAIL", argv[2], r, st, bl, err);
    if (r != 0 || st != 200) fails++;
    if (bl) show_body_head(body, bl);
    printf("RESULT %s fails=%d\n", fails ? "FAIL" : "PASS", fails);
    return fails != 0;
  }
  if (argc > 2 && strcmp(argv[1], "url") == 0) {
    static u8 body[65536];
    u32 bl = 0; int st = 0; char err[128] = "", final[640] = "";
    int r = net_http_get(argv[2], body, sizeof(body), &bl, &st, final, sizeof(final), err, sizeof(err));
    printf("[%s] GET %s r=%d st=%d len=%u final=%s err=%s\n", (r == 0 && st > 0) ? " OK " : "FAIL", argv[2], r, st, bl, final, err);
    if (r != 0 || st <= 0) fails++;
    if (bl) show_body_head(body, bl);
    printf("RESULT %s fails=%d\n", fails ? "FAIL" : "PASS", fails);
    return fails != 0;
  }
  /* DNS */
  u32 d = net_resolve("example.com", 2500);
  printf("[%s] dns example.com -> %u.%u.%u.%u\n", d ? " OK " : "FAIL", d >> 24, (d >> 16) & 255, (d >> 8) & 255, d & 255);
  if (!d) fails++;
  /* NTP */
  static const char *ntp_servers[] = {"ntp.aliyun.com", "cn.ntp.org.cn", "pool.ntp.org", "203.107.6.88"};
  char used[64] = "";
  i64 ep = net_ntp_sync(ntp_servers, 4, used, sizeof(used), 2500);
  printf("[%s] ntp epoch=%lld via %s\n", ep > 1700000000LL ? " OK " : "FAIL", (long long)ep, used);
  if (ep <= 1700000000LL) fails++;
  /* HTTP / HTTPS 站点 */
  const char *urls[] = {
    "http://example.com/",
    "https://example.com/",
    "https://www.163.com/",
    "https://www.baidu.com/",
    "https://www.qq.com/",
    "https://www.sina.com.cn/",
    "http://www.baidu.com/",
    "https://www.people.com.cn/"
  };
  static u8 body[65536];
  for (unsigned i = 0; i < sizeof(urls) / sizeof(urls[0]); i++) {
    u32 bl = 0; int st = 0; char err[128] = "", final[640] = "";
    int r = net_http_get(urls[i], body, sizeof(body), &bl, &st, final, sizeof(final), err, sizeof(err));
    printf("[%s] GET %-32s r=%d st=%d len=%u final=%s err=%s\n", (r == 0 && st > 0) ? " OK " : "FAIL", urls[i], r, st, bl, final, err);
    if (r != 0 || st <= 0) fails++; else show_body_head(body, bl);
  }
  printf("RESULT %s fails=%d\n", fails ? "FAIL" : "PASS", fails);
  return fails != 0;
}
