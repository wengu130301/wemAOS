/* 主机单测：Wi-Fi WPA2 握手相关的 EAPOL 组帧 / MIC / PTK 推导 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32;
typedef unsigned long long u64; typedef long long i64; typedef signed int s32;
#include "../net/crypto.h"

/* 只测纯函数：把 wifi.h 的解析/推导抽出来重算（不依赖 netlink） */
static int fails = 0;
static void ok(const char *n, int cond) {
  printf("[%s] %s\n", cond ? " OK " : "FAIL", n);
  if (!cond) fails++;
}

/* 复刻 wifi.h 的 PTK 推导 */
static void derive_ptk(const u8 *pmk, const u8 *aa, const u8 *spa,
                       const u8 *anonce, const u8 *snonce, u8 ptk[64]) {
  u8 seed[76];
  int n = 0;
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

int main(void) {
  /* PMK IEEE 向量 */
  u8 pmk[32];
  nc_pbkdf2_sha1((const u8*)"password", 8, (const u8*)"IEEE", 4, 4096, pmk, 32);
  u8 exp[32] = {
    0xf4,0x2c,0x6f,0xc5,0x2d,0xf0,0xeb,0xef,0x9e,0xbb,0x4b,0x90,0xb3,0x8a,0x5f,0x90,
    0x2e,0x83,0xfe,0x1b,0x13,0x5a,0x70,0xe2,0x3a,0xed,0x76,0x2e,0x97,0x10,0xa1,0x2e
  };
  ok("pmk ieee vector", memcmp(pmk, exp, 32) == 0);

  /* PTK：同输入两次结果一致，KCK/KEK/TK 各 16 字节 */
  u8 aa[6] = {0x00,0x11,0x22,0x33,0x44,0x55};
  u8 spa[6] = {0x66,0x77,0x88,0x99,0xaa,0xbb};
  u8 an[32], sn[32], ptk1[64], ptk2[64];
  for (int i = 0; i < 32; i++) { an[i] = (u8)(i + 1); sn[i] = (u8)(0xA0 + i); }
  derive_ptk(pmk, aa, spa, an, sn, ptk1);
  derive_ptk(pmk, aa, spa, an, sn, ptk2);
  ok("ptk deterministic", memcmp(ptk1, ptk2, 64) == 0);
  ok("ptk not zero", ptk1[0] | ptk1[31] | ptk1[63]);

  /* MAC 交换后 PTK 的 min/max 部分应相同（seed 顺序对调后一致） */
  u8 ptk3[64];
  derive_ptk(pmk, spa, aa, an, sn, ptk3);
  ok("ptk mac order independent", memcmp(ptk1, ptk3, 64) == 0);

  /* EAPOL MIC：MIC 字段清零后 HMAC-SHA1-128 稳定 */
  u8 frame[128];
  for (int i = 0; i < 128; i++) frame[i] = (u8)i;
  for (int i = 0; i < 16; i++) frame[18 + 77 + i] = 0;
  u8 mic1[20], mic2[20];
  nc_hmac_sha1(ptk1, 16, frame, 118, mic1);
  nc_hmac_sha1(ptk1, 16, frame, 118, mic2);
  ok("mic deterministic", memcmp(mic1, mic2, 16) == 0);
  /* 改一比特 MIC 必变 */
  frame[10] ^= 1;
  nc_hmac_sha1(ptk1, 16, frame, 118, mic2);
  ok("mic sensitive", memcmp(mic1, mic2, 16) != 0);

  /* WPA PRF 输出长度 */
  u8 prf[64];
  nc_wpa_prf(pmk, 32, "Pairwise key expansion", spa, 6, prf, 64);
  ok("prf fills 64", prf[0] | prf[63]);

  printf("RESULT %s fails=%d\n", fails ? "FAIL" : "PASS", fails);
  return fails ? 1 : 0;
}
