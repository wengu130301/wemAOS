/* wemAOS P3.3 网络加密原语（自包含、无 libc 依赖）：
 *   SHA-256 / HMAC-SHA256 / HKDF
 *   X25519（Curve25519 ECDH，TweetNaCl 风格 16x16-bit 表示）
 *   AES-128 / GCM（GHASH 逐位乘法，简单可靠）
 * 仅供 TLS 1.3 / TLS 1.2 最小客户端使用（不校验证书链，仅用于普通网页浏览）。
 */
#ifndef P3_NET_CRYPTO_H
#define P3_NET_CRYPTO_H

/* ============================================================ SHA-256 */
typedef struct {
  u32 h[8];
  u64 len;
  u8 buf[64];
  u32 n;
} nc_sha256_ctx;

static void nc_sha256_transform(nc_sha256_ctx *c, const u8 *p) {
  static const u32 K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
  };
  u32 w[64];
  for (int i = 0; i < 16; i++) {
    w[i] = ((u32)p[i * 4] << 24) | ((u32)p[i * 4 + 1] << 16) | ((u32)p[i * 4 + 2] << 8) | (u32)p[i * 4 + 3];
  }
  for (int i = 16; i < 64; i++) {
    u32 x = w[i - 15], y = w[i - 2];
    u32 s0 = ((x >> 7) | (x << 25)) ^ ((x >> 18) | (x << 14)) ^ (x >> 3);
    u32 s1 = ((y >> 17) | (y << 15)) ^ ((y >> 19) | (y << 13)) ^ (y >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  u32 a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
  u32 e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
  for (int i = 0; i < 64; i++) {
    u32 S1 = ((e >> 6) | (e << 26)) ^ ((e >> 11) | (e << 21)) ^ ((e >> 25) | (e << 7));
    u32 ch = (e & f) ^ ((~e) & g);
    u32 t1 = h + S1 + ch + K[i] + w[i];
    u32 S0 = ((a >> 2) | (a << 30)) ^ ((a >> 13) | (a << 19)) ^ ((a >> 22) | (a << 10));
    u32 maj = (a & b) ^ (a & cc) ^ (b & cc);
    u32 t2 = S0 + maj;
    h = g; g = f; f = e; e = d + t1;
    d = cc; cc = b; b = a; a = t1 + t2;
  }
  c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
  c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void nc_sha256_init(nc_sha256_ctx *c) {
  c->h[0] = 0x6a09e667u; c->h[1] = 0xbb67ae85u; c->h[2] = 0x3c6ef372u; c->h[3] = 0xa54ff53au;
  c->h[4] = 0x510e527fu; c->h[5] = 0x9b05688cu; c->h[6] = 0x1f83d9abu; c->h[7] = 0x5be0cd19u;
  c->len = 0; c->n = 0;
}

static void nc_sha256_update(nc_sha256_ctx *c, const void *data, u32 len) {
  const u8 *p = (const u8 *)data;
  c->len += (u64)len * 8;
  while (len) {
    u32 need = 64 - c->n;
    u32 take = len < need ? len : need;
    for (u32 i = 0; i < take; i++) c->buf[c->n + i] = p[i];
    c->n += take; p += take; len -= take;
    if (c->n == 64) { nc_sha256_transform(c, c->buf); c->n = 0; }
  }
}

static void nc_sha256_final(nc_sha256_ctx *c, u8 out[32]) {
  u64 bits = c->len;
  u8 pad[72];
  u32 padlen = (c->n < 56) ? (56 - c->n) : (120 - c->n);
  pad[0] = 0x80;
  for (u32 i = 1; i < padlen; i++) pad[i] = 0;
  for (int i = 0; i < 8; i++) pad[padlen + i] = (u8)(bits >> (56 - i * 8));
  nc_sha256_update(c, pad, padlen + 8);
  for (int i = 0; i < 8; i++) {
    out[i * 4] = (u8)(c->h[i] >> 24); out[i * 4 + 1] = (u8)(c->h[i] >> 16);
    out[i * 4 + 2] = (u8)(c->h[i] >> 8); out[i * 4 + 3] = (u8)c->h[i];
  }
}

static void nc_sha256(const void *data, u32 len, u8 out[32]) {
  nc_sha256_ctx c;
  nc_sha256_init(&c);
  nc_sha256_update(&c, data, len);
  nc_sha256_final(&c, out);
}

/* ============================================================ HMAC / HKDF */
static void nc_hmac_sha256(const u8 *key, u32 klen, const u8 *msg, u32 mlen, u8 out[32]) {
  u8 k[64];
  for (int i = 0; i < 64; i++) k[i] = 0;
  if (klen > 64) {
    u8 t[32];
    nc_sha256(key, klen, t);
    for (int i = 0; i < 32; i++) k[i] = t[i];
  } else {
    for (u32 i = 0; i < klen; i++) k[i] = key[i];
  }
  u8 ip[64], op[64], inner[32];
  for (int i = 0; i < 64; i++) { ip[i] = k[i] ^ 0x36u; op[i] = k[i] ^ 0x5cu; }
  nc_sha256_ctx c;
  nc_sha256_init(&c);
  nc_sha256_update(&c, ip, 64);
  if (mlen) nc_sha256_update(&c, msg, mlen);
  nc_sha256_final(&c, inner);
  nc_sha256_init(&c);
  nc_sha256_update(&c, op, 64);
  nc_sha256_update(&c, inner, 32);
  nc_sha256_final(&c, out);
}

static void nc_hkdf_extract(const u8 *salt, u32 slen, const u8 *ikm, u32 ilen, u8 prk[32]) {
  u8 z[32];
  if (!salt || slen == 0) { for (int i = 0; i < 32; i++) z[i] = 0; salt = z; slen = 32; }
  nc_hmac_sha256(salt, slen, ikm, ilen, prk);
}

static void nc_hkdf_expand(const u8 prk[32], const u8 *info, u32 ilen, u8 *out, u32 olen) {
  u8 t[32];
  u32 done = 0, tn = 0;
  u8 ctr = 1;
  while (done < olen) {
    u8 buf[256 + 64];
    u32 n = 0;
    if (tn) { for (u32 i = 0; i < tn; i++) buf[n++] = t[i]; }
    for (u32 i = 0; i < ilen && n < sizeof(buf) - 1; i++) buf[n++] = info[i];
    buf[n++] = ctr++;
    nc_hmac_sha256(prk, 32, buf, n, t);
    tn = 32;
    u32 take = olen - done < 32 ? olen - done : 32;
    for (u32 i = 0; i < take; i++) out[done + i] = t[i];
    done += take;
  }
}

/* TLS 1.2 PRF（P_SHA256） */
static void nc_tls12_prf(const u8 *secret, u32 slen, const char *label,
                         const u8 *seed, u32 seedlen, u8 *out, u32 olen) {
  u8 a[32], tmp[32];
  u8 buf[256 + 128];
  u32 n = 0;
  while (*label && n < 200) buf[n++] = (u8)*label++;
  for (u32 i = 0; i < seedlen && n < sizeof(buf); i++) buf[n++] = seed[i];
  nc_hmac_sha256(secret, slen, buf, n, a);
  u32 done = 0;
  while (done < olen) {
    u8 inner[256 + 64];
    u32 m = 0;
    for (int i = 0; i < 32; i++) inner[m++] = a[i];
    for (u32 i = 0; i < n; i++) inner[m++] = buf[i];
    nc_hmac_sha256(secret, slen, inner, m, tmp);
    u32 take = olen - done < 32 ? olen - done : 32;
    for (u32 i = 0; i < take; i++) out[done + i] = tmp[i];
    done += take;
    nc_hmac_sha256(secret, slen, a, 32, a);
  }
}

/* ============================================================ X25519（TweetNaCl 风格） */
typedef i64 nc_gf[16];

static void nc_car25519(nc_gf o) {
  for (int i = 0; i < 16; i++) {
    o[i] += (1LL << 16);
    i64 c = o[i] >> 16;
    o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
    o[i] -= c << 16;
  }
}
static void nc_sel25519(nc_gf p, nc_gf q, int b) {
  i64 c = ~(i64)(b - 1);
  for (int i = 0; i < 16; i++) {
    i64 t = c & (p[i] ^ q[i]);
    p[i] ^= t; q[i] ^= t;
  }
}
static void nc_pack25519(u8 *o, nc_gf n) {
  nc_gf m, t;
  for (int i = 0; i < 16; i++) t[i] = n[i];
  nc_car25519(t); nc_car25519(t); nc_car25519(t);
  for (int j = 0; j < 2; j++) {
    m[0] = t[0] - 0xffed;
    for (int i = 1; i < 15; i++) {
      m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
      m[i - 1] &= 0xffff;
    }
    m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
    int b = (int)((m[15] >> 16) & 1);
    m[14] &= 0xffff;
    nc_sel25519(t, m, 1 - b);
  }
  for (int i = 0; i < 16; i++) {
    o[2 * i] = (u8)(t[i] & 0xff);
    o[2 * i + 1] = (u8)((t[i] >> 8) & 0xff);
  }
}
static void nc_unpack25519(nc_gf o, const u8 *n) {
  for (int i = 0; i < 16; i++) o[i] = (i64)n[2 * i] + ((i64)n[2 * i + 1] << 8);
  o[15] &= 0x7fff;
}
static void nc_A(nc_gf o, const nc_gf a, const nc_gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void nc_Z(nc_gf o, const nc_gf a, const nc_gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }
static void nc_M(nc_gf o, const nc_gf a, const nc_gf b) {
  i64 t[31];
  for (int i = 0; i < 31; i++) t[i] = 0;
  for (int i = 0; i < 16; i++)
    for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
  for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
  for (int i = 0; i < 16; i++) o[i] = t[i];
  nc_car25519(o); nc_car25519(o);
}
static void nc_S(nc_gf o, const nc_gf a) { nc_M(o, a, a); }
static void nc_inv25519(nc_gf o, const nc_gf i) {
  nc_gf c;
  for (int a = 0; a < 16; a++) c[a] = i[a];
  for (int a = 253; a >= 0; a--) {
    nc_S(c, c);
    if (a != 2 && a != 4) nc_M(c, c, i);
  }
  for (int a = 0; a < 16; a++) o[a] = c[a];
}

static void nc_x25519(u8 *q, const u8 *n, const u8 *p) {
  static const nc_gf _121665 = {0xDB41, 1};
  u8 z[32];
  nc_gf x, a, b, c, d, e, f;
  for (int i = 0; i < 32; i++) z[i] = n[i];
  z[31] = (u8)((z[31] & 127) | 64);
  z[0] &= 248;
  nc_unpack25519(x, p);
  for (int i = 0; i < 16; i++) { b[i] = x[i]; d[i] = a[i] = c[i] = 0; }
  a[0] = d[0] = 1;
  for (int i = 254; i >= 0; --i) {
    int r = (z[i >> 3] >> (i & 7)) & 1;
    nc_sel25519(a, b, r); nc_sel25519(c, d, r);
    nc_A(e, a, c); nc_Z(a, a, c); nc_A(c, b, d); nc_Z(b, b, d);
    nc_S(d, e); nc_S(f, a); nc_M(a, c, a); nc_M(c, b, e); nc_A(e, a, c); nc_Z(a, a, c);
    nc_S(b, a); nc_Z(c, d, f); nc_M(a, c, _121665); nc_A(a, a, d);
    nc_M(c, c, a); nc_M(a, d, f); nc_M(d, b, x); nc_S(b, e);
    nc_sel25519(a, b, r); nc_sel25519(c, d, r);
  }
  nc_inv25519(c, c);
  nc_M(a, a, c);
  nc_pack25519(q, a);
}

/* basepoint = 9 */
static void nc_x25519_base(u8 *q, const u8 *n) {
  static const u8 base[32] = {9};
  nc_x25519(q, n, base);
}

/* ============================================================ P-256 ECDH（NIST P-256 / secp256r1） */
typedef u32 nc_p256[8];
static const nc_p256 NC_P256_P = {0xffffffffu, 0xffffffffu, 0xffffffffu, 0x00000000u,
                                  0x00000000u, 0x00000000u, 0x00000001u, 0xffffffffu};
static const nc_p256 NC_P256_B = {0x27d2604bu, 0x3bce3c3eu, 0xcc53b0f6u, 0x651d06b0u,
                                  0x769886bcu, 0xb3ebbd55u, 0xaa3a93e7u, 0x5ac635d8u};
static const nc_p256 NC_P256_GX = {0xd898c296u, 0xf4a13945u, 0x2deb33a0u, 0x77037d81u,
                                   0x63a440f2u, 0xf8bce6e5u, 0xe12c4247u, 0x6b17d1f2u};
static const nc_p256 NC_P256_GY = {0x37bf51f5u, 0xcbb64068u, 0x6b315eceu, 0x2bce3357u,
                                   0x7c0f9e16u, 0x8ee7eb4au, 0xfe1a7f9bu, 0x4fe342e2u};

static int p256_cmp(const nc_p256 a, const nc_p256 b) {
  for (int i = 7; i >= 0; i--) {
    if (a[i] < b[i]) return -1;
    if (a[i] > b[i]) return 1;
  }
  return 0;
}
static void p256_add(nc_p256 o, const nc_p256 a, const nc_p256 b) {
  u64 c = 0;
  for (int i = 0; i < 8; i++) { u64 s = (u64)a[i] + b[i] + c; o[i] = (u32)s; c = s >> 32; }
  if (c || p256_cmp(o, NC_P256_P) >= 0) {
    u64 br = 0;
    for (int i = 0; i < 8; i++) {
      i64 d = (i64)o[i] - (i64)NC_P256_P[i] - br;
      if (d < 0) { d += 0x100000000LL; br = 1; } else br = 0;
      o[i] = (u32)d;
    }
  }
}
static void p256_sub(nc_p256 o, const nc_p256 a, const nc_p256 b) {
  i64 br = 0;
  for (int i = 0; i < 8; i++) {
    i64 d = (i64)a[i] - (i64)b[i] - br;
    if (d < 0) { d += 0x100000000LL; br = 1; } else br = 0;
    o[i] = (u32)d;
  }
  if (br) {
    u64 c = 0;
    for (int i = 0; i < 8; i++) { u64 s = (u64)o[i] + NC_P256_P[i] + c; o[i] = (u32)s; c = s >> 32; }
  }
}
static void p256_mul(nc_p256 o, const nc_p256 a, const nc_p256 b) {
  u32 t[16];
  for (int i = 0; i < 16; i++) t[i] = 0;
  for (int i = 0; i < 8; i++) {
    u64 c = 0;
    for (int j = 0; j < 8; j++) {
      u64 cur = (u64)t[i + j] + (u64)a[i] * b[j] + c;
      t[i + j] = (u32)cur;
      c = cur >> 32;
    }
    t[i + 8] = (u32)(t[i + 8] + c);
  }
  /* 逐位模减：for k=511..256，若第 k 位为 1 则减 (p << (k-256)) */
  for (int k = 511; k >= 256; k--) {
    if (!((t[k >> 5] >> (k & 31)) & 1u)) continue;
    int sh = k - 256, w = sh >> 5, bs = sh & 31;
    i64 br = 0;
    for (int i = 0; i < 16; i++) {
      u32 pw = 0;
      int idx = i - w;
      if (idx >= 0 && idx < 8) pw |= NC_P256_P[idx] << bs;
      if (bs && idx - 1 >= 0 && idx - 1 < 8) pw |= NC_P256_P[idx - 1] >> (32 - bs);
      i64 d = (i64)t[i] - (i64)pw - br;
      if (d < 0) { d += 0x100000000LL; br = 1; } else br = 0;
      t[i] = (u32)d;
    }
  }
  for (int i = 0; i < 8; i++) o[i] = t[i];
}
static void p256_sqr(nc_p256 o, const nc_p256 a) { p256_mul(o, a, a); }
static void p256_inv(nc_p256 o, const nc_p256 a) {
  /* a^(p-2) */
  nc_p256 e, r, b;
  for (int i = 0; i < 8; i++) e[i] = NC_P256_P[i];
  { u64 br = 1; for (int i = 0; i < 8; i++) { i64 d = (i64)e[i] - (i64)br; if (d < 0) { d += 0x100000000LL; br = 1; } else br = 0; e[i] = (u32)d; } }
  { u64 br = 1; for (int i = 0; i < 8; i++) { i64 d = (i64)e[i] - (i64)br; if (d < 0) { d += 0x100000000LL; br = 1; } else br = 0; e[i] = (u32)d; } }
  for (int i = 0; i < 8; i++) { r[i] = 0; b[i] = a[i]; }
  r[0] = 1;
  for (int bit = 255; bit >= 0; bit--) {
    p256_sqr(r, r);
    if ((e[bit >> 5] >> (bit & 31)) & 1u) p256_mul(r, r, b);
  }
  for (int i = 0; i < 8; i++) o[i] = r[i];
}
static void p256_from_be(nc_p256 o, const u8 *b) {
  for (int i = 0; i < 8; i++)
    o[7 - i] = ((u32)b[4 * i] << 24) | ((u32)b[4 * i + 1] << 16) | ((u32)b[4 * i + 2] << 8) | b[4 * i + 3];
}
static void p256_to_be(u8 *b, const nc_p256 a) {
  for (int i = 0; i < 8; i++) {
    u32 w = a[7 - i];
    b[4 * i] = (u8)(w >> 24); b[4 * i + 1] = (u8)(w >> 16); b[4 * i + 2] = (u8)(w >> 8); b[4 * i + 3] = (u8)w;
  }
}
static int p256_is_zero(const nc_p256 a) {
  u32 v = 0; for (int i = 0; i < 8; i++) v |= a[i]; return v == 0;
}
static int p256_on_curve(const nc_p256 x, const nc_p256 y) {
  if (p256_cmp(x, NC_P256_P) >= 0 || p256_cmp(y, NC_P256_P) >= 0) return 0;
  nc_p256 rhs, lhs, t;
  p256_sqr(lhs, y);
  p256_sqr(t, x); p256_mul(rhs, t, x);          /* x^3 */
  p256_add(t, x, x); p256_add(t, t, x);         /* 3x */
  p256_sub(rhs, rhs, t);                        /* x^3 - 3x */
  p256_add(rhs, rhs, NC_P256_B);
  return p256_cmp(lhs, rhs) == 0;
}
typedef struct { nc_p256 x, y, z; } nc_p256j;

static void p256j_dbl(nc_p256j *o, const nc_p256j *p) {
  nc_p256 delta, gamma, beta, alpha, t1, t2, x3, y3, z3;
  if (p256_is_zero(p->z) || p256_is_zero(p->y)) {
    for (int i = 0; i < 8; i++) { o->x[i] = 0; o->y[i] = 0; o->z[i] = 0; }
    return;
  }
  p256_sqr(delta, p->z);
  p256_sqr(gamma, p->y);
  p256_mul(beta, p->x, gamma);
  p256_sub(t1, p->x, delta);
  p256_add(t2, p->x, delta);
  p256_mul(alpha, t1, t2);
  p256_add(t1, alpha, alpha); p256_add(alpha, t1, alpha);   /* 3*(x-d)(x+d) */
  p256_sqr(x3, alpha);
  p256_add(t1, beta, beta); p256_add(t1, t1, t1);           /* 4*beta */
  p256_add(t2, t1, t1);                                     /* 8*beta */
  p256_sub(x3, x3, t2);
  p256_add(t1, p->y, p->z); p256_sqr(z3, t1);
  p256_sub(z3, z3, gamma); p256_sub(z3, z3, delta);
  p256_sqr(t1, gamma); p256_add(t1, t1, t1); p256_add(t1, t1, t1); p256_add(t1, t1, t1); /* 8*gamma^2 */
  p256_add(t2, beta, beta); p256_add(t2, t2, t2);          /* 4*beta */
  p256_sub(t2, t2, x3);
  p256_mul(y3, alpha, t2);
  p256_sub(y3, y3, t1);
  for (int i = 0; i < 8; i++) { o->x[i] = x3[i]; o->y[i] = y3[i]; o->z[i] = z3[i]; }
}
static void p256j_add_affine(nc_p256j *o, const nc_p256j *p, const nc_p256 qx, const nc_p256 qy) {
  nc_p256 z2, u2, s2, h, hh, i4, j, r, v, t, x3, y3, z3, y1j;
  if (p256_is_zero(p->z)) {
    for (int i = 0; i < 8; i++) { o->x[i] = qx[i]; o->y[i] = qy[i]; o->z[i] = 0; }
    o->z[0] = 1;
    return;
  }
  p256_sqr(z2, p->z);
  p256_mul(u2, qx, z2);
  p256_mul(t, p->z, z2);
  p256_mul(s2, qy, t);
  p256_sub(h, u2, p->x);
  p256_sqr(hh, h);
  p256_add(i4, hh, hh); p256_add(i4, i4, i4);              /* 4*HH */
  p256_mul(j, h, i4);
  p256_sub(r, s2, p->y); p256_add(r, r, r);                /* 2*(S2-Y1) */
  p256_mul(v, p->x, i4);
  p256_sqr(x3, r);
  p256_sub(x3, x3, j);
  p256_add(t, v, v);
  p256_sub(x3, x3, t);
  p256_mul(y1j, p->y, j); p256_add(y1j, y1j, y1j); /* 2*Y1*J */
  p256_sub(t, v, x3);
  p256_mul(y3, r, t);
  p256_sub(y3, y3, y1j);
  p256_add(z3, p->z, h); p256_sqr(z3, z3);
  p256_sub(z3, z3, z2); p256_sub(z3, z3, hh);
  if (p256_is_zero(h)) {
    if (p256_is_zero(r)) { p256j_dbl(o, p); return; }
    /* 相反点 -> 无穷远 */
    for (int k = 0; k < 8; k++) { o->x[k] = 0; o->y[k] = 0; o->z[k] = 0; }
    return;
  }
  for (int i = 0; i < 8; i++) { o->x[i] = x3[i]; o->y[i] = y3[i]; o->z[i] = z3[i]; }
}
/* 标量乘（big-endian 32 字节标量，任意仿射点 Q） */
static int p256_scalarmult_ex(u8 out_x[32], u8 out_y[32], const u8 scalar_be[32], const u8 q_x_be[32], const u8 q_y_be[32]) {
  nc_p256 qx, qy;
  p256_from_be(qx, q_x_be);
  p256_from_be(qy, q_y_be);
  if (!p256_on_curve(qx, qy)) return 0;
  nc_p256j r, tmp;
  for (int i = 0; i < 8; i++) { r.x[i] = 0; r.y[i] = 0; r.z[i] = 0; }
  for (int bit = 255; bit >= 0; bit--) {
    p256j_dbl(&tmp, &r);
    r = tmp;
    if ((scalar_be[31 - (bit >> 3)] >> (bit & 7)) & 1) {
      p256j_add_affine(&tmp, &r, qx, qy);
      r = tmp;
    }
  }
  if (p256_is_zero(r.z)) return 0;
  nc_p256 zi, zi2, zi3, ax, ay;
  p256_inv(zi, r.z);
  p256_sqr(zi2, zi);
  p256_mul(zi3, zi2, zi);
  p256_mul(ax, r.x, zi2);
  p256_mul(ay, r.y, zi3);
  p256_to_be(out_x, ax);
  if (out_y) p256_to_be(out_y, ay);
  return 1;
}
static int p256_scalarmult(u8 out_x[32], const u8 scalar_be[32], const u8 q_x_be[32], const u8 q_y_be[32]) {
  return p256_scalarmult_ex(out_x, 0, scalar_be, q_x_be, q_y_be);
}

static const u8 NC_P256_GX_BE[32] = {
  0x6b,0x17,0xd1,0xf2,0xe1,0x2c,0x42,0x47,0xf8,0xbc,0xe6,0xe5,0x63,0xa4,0x40,0xf2,
  0x77,0x03,0x7d,0x81,0x2d,0xeb,0x33,0xa0,0xf4,0xa1,0x39,0x45,0xd8,0x98,0xc2,0x96
};
static const u8 NC_P256_GY_BE[32] = {
  0x4f,0xe3,0x42,0xe2,0xfe,0x1a,0x7f,0x9b,0x8e,0xe7,0xeb,0x4a,0x7c,0x0f,0x9e,0x16,
  0x2b,0xce,0x33,0x57,0x6b,0x31,0x5e,0xce,0xcb,0xb6,0x40,0x68,0x37,0xbf,0x51,0xf5
};

/* ============================================================ AES-128 */
static u8 nc_aes_sbox[256];
static int nc_aes_sbox_ready = 0;

static u8 nc_gf_mul(u8 a, u8 b) {
  u8 p = 0;
  for (int i = 0; i < 8; i++) {
    if (b & 1) p ^= a;
    u8 hi = (u8)(a & 0x80);
    a = (u8)(a << 1);
    if (hi) a ^= 0x1b;
    b >>= 1;
  }
  return p;
}
static u8 nc_gf_pow(u8 a, int e) {
  u8 r = 1;
  while (e) {
    if (e & 1) r = nc_gf_mul(r, a);
    a = nc_gf_mul(a, a);
    e >>= 1;
  }
  return r;
}
static u8 nc_rotl8(u8 x, int n) { return (u8)((x << n) | (x >> (8 - n))); }
static void nc_aes_sbox_init(void) {
  if (nc_aes_sbox_ready) return;
  for (int i = 0; i < 256; i++) {
    u8 inv = (i == 0) ? 0 : nc_gf_pow((u8)i, 254);
    nc_aes_sbox[i] = (u8)(inv ^ nc_rotl8(inv, 1) ^ nc_rotl8(inv, 2) ^ nc_rotl8(inv, 3) ^ nc_rotl8(inv, 4) ^ 0x63);
  }
  nc_aes_sbox_ready = 1;
}
static u8 nc_aes_mul2(u8 x) { return (u8)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

typedef struct { u8 rk[176]; } nc_aes_ctx;

static void nc_aes128_init(nc_aes_ctx *c, const u8 key[16]) {
  nc_aes_sbox_init();
  for (int i = 0; i < 16; i++) c->rk[i] = key[i];
  u8 rcon = 1;
  for (int i = 4; i < 44; i++) {
    u8 t[4];
    for (int j = 0; j < 4; j++) t[j] = c->rk[(i - 1) * 4 + j];
    if (i % 4 == 0) {
      u8 tmp = t[0];
      t[0] = (u8)(nc_aes_sbox[t[1]] ^ rcon);
      t[1] = nc_aes_sbox[t[2]];
      t[2] = nc_aes_sbox[t[3]];
      t[3] = nc_aes_sbox[tmp];
      rcon = nc_aes_mul2(rcon);
    }
    for (int j = 0; j < 4; j++) c->rk[i * 4 + j] = (u8)(c->rk[(i - 4) * 4 + j] ^ t[j]);
  }
}

static void nc_aes128_encrypt_block(const nc_aes_ctx *c, const u8 in[16], u8 out[16]) {
  u8 s[16];
  for (int i = 0; i < 16; i++) s[i] = (u8)(in[i] ^ c->rk[i]);
  for (int round = 1; round <= 10; round++) {
    for (int i = 0; i < 16; i++) s[i] = nc_aes_sbox[s[i]];
    /* ShiftRows (column-major state: s[r + 4c]) */
    u8 t[16];
    for (int r = 0; r < 4; r++)
      for (int cc = 0; cc < 4; cc++)
        t[r + 4 * cc] = s[r + 4 * ((cc + r) & 3)];
    if (round != 10) {
      for (int cc = 0; cc < 4; cc++) {
        u8 a0 = t[4 * cc], a1 = t[4 * cc + 1], a2 = t[4 * cc + 2], a3 = t[4 * cc + 3];
        u8 x = (u8)(a0 ^ a1 ^ a2 ^ a3);
        s[4 * cc]     = (u8)(a0 ^ x ^ nc_aes_mul2((u8)(a0 ^ a1)));
        s[4 * cc + 1] = (u8)(a1 ^ x ^ nc_aes_mul2((u8)(a1 ^ a2)));
        s[4 * cc + 2] = (u8)(a2 ^ x ^ nc_aes_mul2((u8)(a2 ^ a3)));
        s[4 * cc + 3] = (u8)(a3 ^ x ^ nc_aes_mul2((u8)(a3 ^ a0)));
      }
    } else {
      for (int i = 0; i < 16; i++) s[i] = t[i];
    }
    for (int i = 0; i < 16; i++) s[i] ^= c->rk[round * 16 + i];
  }
  for (int i = 0; i < 16; i++) out[i] = s[i];
}

/* ============================================================ AES-GCM */
static void nc_gf128_mul(const u8 X[16], const u8 H[16], u8 out[16]) {
  u8 Z[16], V[16];
  for (int i = 0; i < 16; i++) { Z[i] = 0; V[i] = H[i]; }
  for (int i = 0; i < 128; i++) {
    if (X[i >> 3] & (0x80 >> (i & 7))) {
      for (int j = 0; j < 16; j++) Z[j] ^= V[j];
    }
    int lsb = V[15] & 1;
    for (int j = 15; j > 0; j--) V[j] = (u8)((V[j] >> 1) | ((V[j - 1] & 1) << 7));
    V[0] >>= 1;
    if (lsb) V[0] ^= 0xe1;
  }
  for (int i = 0; i < 16; i++) out[i] = Z[i];
}

static void nc_ghash_core(const u8 H[16], u8 Y[16], const u8 *data, u32 len) {
  u32 off = 0;
  while (off < len) {
    u8 blk[16];
    for (int i = 0; i < 16; i++) blk[i] = (off + (u32)i < len) ? data[off + (u32)i] : 0;
    for (int i = 0; i < 16; i++) Y[i] ^= blk[i];
    nc_gf128_mul(Y, H, Y);
    off += 16;
  }
}

static void nc_ghash(const u8 H[16], const u8 *aad, u32 alen, const u8 *ct, u32 clen, u8 out[16]) {
  u8 Y[16];
  for (int i = 0; i < 16; i++) Y[i] = 0;
  nc_ghash_core(H, Y, aad, alen);
  nc_ghash_core(H, Y, ct, clen);
  u8 lenblk[16];
  u64 ab = (u64)alen * 8, cb = (u64)clen * 8;
  for (int i = 0; i < 8; i++) {
    lenblk[i] = (u8)(ab >> (56 - i * 8));
    lenblk[8 + i] = (u8)(cb >> (56 - i * 8));
  }
  nc_ghash_core(H, Y, lenblk, 16);
  for (int i = 0; i < 16; i++) out[i] = Y[i];
}

static void nc_gcm_ctr(const nc_aes_ctx *aes, const u8 J0[16], const u8 *in, u32 len, u8 *out) {
  u8 ctr[16], ks[16];
  for (int i = 0; i < 16; i++) ctr[i] = J0[i];
  u32 off = 0;
  while (off < len) {
    /* inc32 */
    for (int i = 15; i >= 12; i--) {
      ctr[i]++;
      if (ctr[i]) break;
    }
    nc_aes128_encrypt_block(aes, ctr, ks);
    u32 take = len - off < 16 ? len - off : 16;
    for (u32 i = 0; i < take; i++) out[off + i] = (u8)(in[off + i] ^ ks[i]);
    off += take;
  }
}

/* 加密（tag 输出 16 字节） */
static void nc_aes_gcm_encrypt(const u8 key[16], const u8 nonce[12], const u8 *aad, u32 alen,
                               const u8 *pt, u32 len, u8 *ct, u8 tag[16]) {
  nc_aes_ctx aes;
  nc_aes128_init(&aes, key);
  u8 H[16], J0[16], E0[16];
  for (int i = 0; i < 16; i++) H[i] = 0;
  nc_aes128_encrypt_block(&aes, H, H);
  for (int i = 0; i < 12; i++) J0[i] = nonce[i];
  J0[12] = 0; J0[13] = 0; J0[14] = 0; J0[15] = 1;
  nc_gcm_ctr(&aes, J0, pt, len, ct);
  nc_aes128_encrypt_block(&aes, J0, E0);
  u8 S[16];
  nc_ghash(H, aad, alen, ct, len, S);
  for (int i = 0; i < 16; i++) tag[i] = (u8)(S[i] ^ E0[i]);
}

/* 解密：tag 校验失败返回 0，成功返回 1 */
static int nc_aes_gcm_decrypt(const u8 key[16], const u8 nonce[12], const u8 *aad, u32 alen,
                              const u8 *ct, u32 len, const u8 tag[16], u8 *pt) {
  nc_aes_ctx aes;
  nc_aes128_init(&aes, key);
  u8 H[16], J0[16], E0[16], S[16];
  for (int i = 0; i < 16; i++) H[i] = 0;
  nc_aes128_encrypt_block(&aes, H, H);
  for (int i = 0; i < 12; i++) J0[i] = nonce[i];
  J0[12] = 0; J0[13] = 0; J0[14] = 0; J0[15] = 1;
  nc_aes128_encrypt_block(&aes, J0, E0);
  nc_ghash(H, aad, alen, ct, len, S);
  u8 diff = 0;
  for (int i = 0; i < 16; i++) diff |= (u8)(S[i] ^ E0[i] ^ tag[i]);
  if (diff != 0) return 0;
  nc_gcm_ctr(&aes, J0, ct, len, pt);
  return 1;
}

/* 常数时间比较 */
static int nc_memeq(const u8 *a, const u8 *b, u32 n) {
  u8 d = 0;
  for (u32 i = 0; i < n; i++) d |= (u8)(a[i] ^ b[i]);
  return d == 0;
}

/* ============================================================ SHA-1 / HMAC-SHA1 / PBKDF2（WPA2 四次握手用） */
typedef struct {
  u32 h[5];
  u64 len;
  u8 buf[64];
  u32 n;
} nc_sha1_ctx;

static void nc_sha1_transform(nc_sha1_ctx *c, const u8 *p) {
  u32 w[80];
  for (int i = 0; i < 16; i++)
    w[i] = ((u32)p[i * 4] << 24) | ((u32)p[i * 4 + 1] << 16) | ((u32)p[i * 4 + 2] << 8) | p[i * 4 + 3];
  for (int i = 16; i < 80; i++) {
    u32 x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
    w[i] = (x << 1) | (x >> 31);
  }
  u32 a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4];
  for (int i = 0; i < 80; i++) {
    u32 f, k;
    if (i < 20) { f = (b & cc) | ((~b) & d); k = 0x5A827999u; }
    else if (i < 40) { f = b ^ cc ^ d; k = 0x6ED9EBA1u; }
    else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8F1BBCDCu; }
    else { f = b ^ cc ^ d; k = 0xCA62C1D6u; }
    u32 t = ((a << 5) | (a >> 27)) + f + e + k + w[i];
    e = d; d = cc; cc = (b << 30) | (b >> 2); b = a; a = t;
  }
  c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

static void nc_sha1_init(nc_sha1_ctx *c) {
  c->h[0] = 0x67452301u; c->h[1] = 0xEFCDAB89u; c->h[2] = 0x98BADCFEu;
  c->h[3] = 0x10325476u; c->h[4] = 0xC3D2E1F0u;
  c->len = 0; c->n = 0;
}
static void nc_sha1_update(nc_sha1_ctx *c, const void *data, u32 len) {
  const u8 *p = (const u8 *)data;
  c->len += (u64)len * 8;
  while (len) {
    u32 need = 64 - c->n;
    u32 take = len < need ? len : need;
    for (u32 i = 0; i < take; i++) c->buf[c->n + i] = p[i];
    c->n += take; p += take; len -= take;
    if (c->n == 64) { nc_sha1_transform(c, c->buf); c->n = 0; }
  }
}
static void nc_sha1_final(nc_sha1_ctx *c, u8 out[20]) {
  u64 bits = c->len;
  u8 pad[72];
  u32 padlen = (c->n < 56) ? (56 - c->n) : (120 - c->n);
  pad[0] = 0x80;
  for (u32 i = 1; i < padlen; i++) pad[i] = 0;
  for (int i = 0; i < 8; i++) pad[padlen + i] = (u8)(bits >> (56 - i * 8));
  nc_sha1_update(c, pad, padlen + 8);
  for (int i = 0; i < 5; i++) {
    out[i * 4] = (u8)(c->h[i] >> 24); out[i * 4 + 1] = (u8)(c->h[i] >> 16);
    out[i * 4 + 2] = (u8)(c->h[i] >> 8); out[i * 4 + 3] = (u8)c->h[i];
  }
}
static void nc_sha1(const void *data, u32 len, u8 out[20]) {
  nc_sha1_ctx c;
  nc_sha1_init(&c);
  nc_sha1_update(&c, data, len);
  nc_sha1_final(&c, out);
}

static void nc_hmac_sha1(const u8 *key, u32 klen, const u8 *msg, u32 mlen, u8 out[20]) {
  u8 k[64];
  for (int i = 0; i < 64; i++) k[i] = 0;
  if (klen > 64) { u8 t[20]; nc_sha1(key, klen, t); for (int i = 0; i < 20; i++) k[i] = t[i]; }
  else for (u32 i = 0; i < klen; i++) k[i] = key[i];
  u8 ip[64], op[64], inner[20];
  for (int i = 0; i < 64; i++) { ip[i] = (u8)(k[i] ^ 0x36u); op[i] = (u8)(k[i] ^ 0x5cu); }
  nc_sha1_ctx c;
  nc_sha1_init(&c);
  nc_sha1_update(&c, ip, 64);
  if (mlen) nc_sha1_update(&c, msg, mlen);
  nc_sha1_final(&c, inner);
  nc_sha1_init(&c);
  nc_sha1_update(&c, op, 64);
  nc_sha1_update(&c, inner, 20);
  nc_sha1_final(&c, out);
}

/* PBKDF2-HMAC-SHA1：由 Wi-Fi 密码 + SSID 派生 PMK（32 字节） */
static void nc_pbkdf2_sha1(const u8 *pass, u32 plen, const u8 *salt, u32 slen,
                           u32 iters, u8 *out, u32 olen) {
  u32 blk = 1, done = 0;
  while (done < olen) {
    u8 u[20], t[20];
    u8 *p = (u8 *)salt;
    /* U1 = HMAC(P, S || INT(block)) */
    u8 blkbe[4] = { (u8)(blk >> 24), (u8)(blk >> 16), (u8)(blk >> 8), (u8)blk };
    {
      nc_sha1_ctx unused; (void)unused;
      u8 *ibuf = 0;
      /* 直接分段 HMAC：先 S，再 4 字节块号 */
      u8 k[64];
      for (int i = 0; i < 64; i++) k[i] = 0;
      if (plen > 64) { u8 t2[20]; nc_sha1(pass, plen, t2); for (int i = 0; i < 20; i++) k[i] = t2[i]; }
      else for (u32 i = 0; i < plen; i++) k[i] = pass[i];
      u8 ipad[64], opad[64];
      for (int i = 0; i < 64; i++) { ipad[i] = (u8)(k[i] ^ 0x36u); opad[i] = (u8)(k[i] ^ 0x5cu); }
      nc_sha1_ctx c;
      nc_sha1_init(&c);
      nc_sha1_update(&c, ipad, 64);
      if (slen) nc_sha1_update(&c, salt, slen);
      nc_sha1_update(&c, blkbe, 4);
      nc_sha1_final(&c, u);
      nc_sha1_init(&c);
      nc_sha1_update(&c, opad, 64);
      nc_sha1_update(&c, u, 20);
      nc_sha1_final(&c, t);
      (void)ibuf; (void)p;
    }
    for (u32 i = 0; i < 20; i++) u[i] = t[i];
    for (u32 it = 1; it < iters; it++) {
      u8 w[20];
      nc_hmac_sha1(pass, plen, u, 20, w);
      for (u32 i = 0; i < 20; i++) { u[i] = w[i]; t[i] ^= w[i]; }
    }
    u32 take = olen - done < 20 ? olen - done : 20;
    for (u32 i = 0; i < take; i++) out[done + i] = t[i];
    done += take;
    blk++;
  }
}

/* WPA2 PRF-384/512（HMAC-SHA1）：用于 PTK/GTK 推导 */
static void nc_wpa_prf(const u8 *key, u32 klen, const char *label,
                       const u8 *seed, u32 slen, u8 *out, u32 olen) {
  u32 done = 0, ctr = 0;
  while (done < olen) {
    u8 msg[128];
    u32 n = 0;
    for (const char *p = label; *p; p++) msg[n++] = (u8)*p;
    msg[n++] = 0;
    for (u32 i = 0; i < slen; i++) msg[n++] = seed[i];
    msg[n++] = (u8)ctr;
    u8 a[20];
    nc_hmac_sha1(key, klen, msg, n, a);
    u32 take = olen - done < 20 ? olen - done : 20;
    for (u32 i = 0; i < take; i++) out[done + i] = a[i];
    done += take;
    ctr++;
    if (ctr > 8) break;
  }
}

#endif
