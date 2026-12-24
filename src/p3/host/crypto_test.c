/* 主机单测：p3/net/crypto.h 的 SHA-256 / HMAC / HKDF / X25519 / AES-128-GCM */
#include <stdio.h>
#include <string.h>
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32;
typedef unsigned long long u64; typedef long long i64;
#include "../net/crypto.h"

static void hex2bin(const char *h, u8 *o, int n) {
  for (int i = 0; i < n; i++) { unsigned v; sscanf(h + i * 2, "%2x", &v); o[i] = (u8)v; }
}
static void printhex(const u8 *b, int n) { for (int i = 0; i < n; i++) printf("%02x", b[i]); }
static int fails = 0;
static void checkhex(const char *name, const u8 *got, const char *exp) {
  u8 e[64]; int n = (int)strlen(exp) / 2; hex2bin(exp, e, n);
  int ok = memcmp(got, e, (size_t)n) == 0;
  printf("[%s] %s\n", ok ? " OK " : "FAIL", name);
  if (!ok) { printf("     got "); printhex(got, n); printf("\n     exp %s\n", exp); fails++; }
}
int main(void) {
  u8 o[64], key[32], nonce[12], ct[64], tag[16], pt[64];
  /* SHA-1 */
  nc_sha1("abc", 3, o);
  checkhex("sha1('abc')", o, "a9993e364706816aba3e25717850c26c9cd0d89d");
  nc_sha1("", 0, o);
  checkhex("sha1('')", o, "da39a3ee5e6b4b0d3255bfef95601890afd80709");
  /* PBKDF2-HMAC-SHA1 RFC 6070 */
  nc_pbkdf2_sha1((const u8*)"password", 8, (const u8*)"salt", 4, 1, o, 20);
  checkhex("pbkdf2 iter1", o, "0c60c80f961f0e71f3a9b524af6012062fe037a6");
  nc_pbkdf2_sha1((const u8*)"password", 8, (const u8*)"salt", 4, 2, o, 20);
  checkhex("pbkdf2 iter2", o, "ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957");
  /* WPA2 PMK：IEEE 802.11i 附录（password / IEEE） */
  nc_pbkdf2_sha1((const u8*)"password", 8, (const u8*)"IEEE", 4, 4096, o, 32);
  checkhex("wpa2 pmk password/IEEE", o, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e");
  /* HMAC-SHA1 RFC 2202 case 2 */
  nc_hmac_sha1((const u8*)"Jefe", 4, (const u8*)"what do ya want for nothing?", 28, o);
  checkhex("hmac-sha1 rfc2202-2", o, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
  /* SHA-256 */
  nc_sha256("abc", 3, o); checkhex("sha256('abc')", o, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  nc_sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, o);
  checkhex("sha256(448bit)", o, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  /* HMAC RFC 4231 case 2 */
  memcpy(key, "Jefe", 4); nc_hmac_sha256(key, 4, (const u8 *)"what do ya want for nothing?", 28, o);
  checkhex("hmac rfc4231-2", o, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  /* HKDF RFC 5869 test 1 */
  u8 ikm[22], salt[13], info[10], prk[32], okm[42];
  for (int i = 0; i < 22; i++) ikm[i] = 0x0b; for (int i = 0; i < 13; i++) salt[i] = (u8)i;
  for (int i = 0; i < 10; i++) info[i] = (u8)(0xf0 + i);
  nc_hkdf_extract(salt, 13, ikm, 22, prk);
  checkhex("hkdf prk", prk, "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5");
  nc_hkdf_expand(prk, info, 10, okm, 42);
  checkhex("hkdf okm", okm, "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
  /* X25519 RFC 7748 */
  u8 ap[32], bp[32], apub[32], bpub[32], sh[32], sh2[32];
  hex2bin("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", ap, 32);
  hex2bin("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", bp, 32);
  nc_x25519_base(apub, ap); checkhex("x25519 alice pub", apub, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
  nc_x25519_base(bpub, bp); checkhex("x25519 bob pub", bpub, "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
  nc_x25519(sh, ap, bpub); checkhex("x25519 shared a", sh, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
  nc_x25519(sh2, bp, apub); checkhex("x25519 shared b", sh2, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
  /* AES-128 FIPS-197 vector */
  u8 ak[16], plain[16], cipher[16];
  hex2bin("000102030405060708090a0b0c0d0e0f", ak, 16);
  hex2bin("00112233445566778899aabbccddeeff", plain, 16);
  nc_aes_ctx ac; nc_aes128_init(&ac, ak); nc_aes128_encrypt_block(&ac, plain, cipher);
  checkhex("aes128 fips197", cipher, "69c4e0d86a7b0430d8cdb78070b4c55a");
  /* AES-GCM NIST vector (Test Case 1) */
  memset(ak, 0, 16); memset(nonce, 0, 12); memset(plain, 0, 16);
  nc_aes_gcm_encrypt(ak, nonce, 0, 0, plain, 16, ct, tag);
  checkhex("gcm tc1 ct", ct, "0388dace60b6a392f328c2b971b2fe78");
  checkhex("gcm tc1 tag", tag, "ab6e47d42cec13bdf53a67b21257bddf");
  int ok = nc_aes_gcm_decrypt(ak, nonce, 0, 0, ct, 16, tag, pt);
  printf("[%s] gcm decrypt valid\n", ok && memcmp(pt, plain, 16) == 0 ? " OK " : "FAIL");
  if (!(ok && memcmp(pt, plain, 16) == 0)) fails++;
  tag[0] ^= 1; ok = nc_aes_gcm_decrypt(ak, nonce, 0, 0, ct, 16, tag, pt);
  printf("[%s] gcm decrypt tampered rejected\n", ok == 0 ? " OK " : "FAIL");
  if (ok != 0) fails++;
  /* GCM with AAD + multi-block: NIST Test Case 2: key 0, IV 0, PT 16 zero, AAD 16 zero -> ct same? verify tag */
  {
    u8 aad[16] = {0}; u8 fullct[32], fulltag[16];
    nc_aes_gcm_encrypt(ak, nonce, aad, 16, plain, 16, fullct, fulltag);
    checkhex("gcm tc2 ct", fullct, "0388dace60b6a392f328c2b971b2fe78");
    checkhex("gcm tc2 tag (aad16)", fulltag, "d24e503a1bb037071c71b35d987b8657");
  }
  /* P-256 ECDH (vector via Node prime256v1) */
  {
    u8 apriv[32], bpub[64], sh[32], gx[32], gy[32], tx[32];
    hex2bin("d6863eae9203e9c5559aa6228430a9b637110e408ea27e948d28b2028f1ed6c5", apriv, 32);
    hex2bin("f8ae30c2f0604904dce621b16f71e289cef051b9282acc8f6c0433044809086d", bpub, 32);
    hex2bin("0435f8eb3f9364e90ccef1a0201d0d4750073d431e9080a266950358851bb41b", bpub + 32, 32);
    int okp = p256_scalarmult(sh, apriv, bpub, bpub + 32);
    (void)gx; (void)gy;
    checkhex("p256 ecdh shared", okp ? sh : (u8 *)"", "65aa38680954bd2e63d24519fe84cbb7c7509d852a407074222e2eeb8c347362");
    u8 one[32] = {0}; one[31] = 1;
    int ok1 = p256_scalarmult(tx, one, NC_P256_GX_BE, NC_P256_GY_BE);
    checkhex("p256 1*G x", ok1 ? tx : (u8 *)"", "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296");
  }
  printf("RESULT %s fails=%d\n", fails ? "FAIL" : "PASS", fails);
  return fails != 0;
}
