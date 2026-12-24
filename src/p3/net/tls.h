/* wemAOS P3.3 最小 TLS 客户端：TLS 1.3（AES-128-GCM-SHA256）+ TLS 1.2（ECDHE-RSA/ECDSA-AES128-GCM-SHA256）
 * 仅用于普通网页浏览（不校验证书链与签名，不具备对抗中间人的安全性）；会话不需要客户端证书。
 * 依赖：p3/net/crypto.h、p3/net/net_os.h（n_socket/n_connect_wait/n_send_wait/n_recv_wait/n_close/n_rand_bytes）
 */
#ifndef P3_NET_TLS_H
#define P3_NET_TLS_H

#define TLS_MODE_PLAIN 0
#define TLS_MODE_13_HS 1
#define TLS_MODE_13_APP 2
#define TLS_MODE_12_HS 3
#define TLS_MODE_12_APP 4

typedef struct {
  int fd;
  int mode;
  int is13;
  int failed;
  int last_alert;
  u8 ckey[16], skey[16];
  u8 civ[12], siv[12];
  u64 cseq, sseq;
  nc_sha256_ctx trans;
  u8 hs_buf[24576];
  u32 hs_len;
  u8 raw[16640];
  u32 raw_len, raw_pos;
  u8 plain[16640];
  u32 plain_len, plain_pos;
} nc_tls;

static void tls_zero(void *p, u32 n) { u8 *b = (u8 *)p; for (u32 i = 0; i < n; i++) b[i] = 0; }
static void tls_copy(void *d, const void *s, u32 n) { u8 *a = (u8 *)d; const u8 *b = (const u8 *)s; for (u32 i = 0; i < n; i++) a[i] = b[i]; }
static int tls_memeq(const u8 *a, const u8 *b, u32 n) {
  u8 d = 0;
  for (u32 i = 0; i < n; i++) d |= (u8)(a[i] ^ b[i]);
  return d == 0;
}
static u16 tls_rd16(const u8 *p) { return (u16)(((u16)p[0] << 8) | p[1]); }
static void tls_wr16(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void tls_wr24(u8 *p, u32 v) { p[0] = (u8)(v >> 16); p[1] = (u8)(v >> 8); p[2] = (u8)v; }

/* 读取底层 socket 直到凑够 n 字节 */
static u8 tls_io_buf[16640];
static u8 tls_hs_rec[16640];
static u8 tls_enc_pt[16641];
static u8 tls_enc_ct[16640];
static u8 tls_enc_rec[16657];
static u8 tls_sh_msg[8192];

static int tls_raw_fill(nc_tls *t, int timeout_ms) {
  if (t->raw_pos > 0 && t->raw_pos < t->raw_len) {
    /* 保留未消费数据到开头 */
  }
  u32 left = t->raw_len - t->raw_pos;
  if (t->raw_pos > 0) {
    for (u32 i = 0; i < left; i++) t->raw[i] = t->raw[t->raw_pos + i];
    t->raw_len = left;
    t->raw_pos = 0;
  }
  if (t->raw_len >= sizeof(t->raw)) return -1;
  int r = n_recv_wait(t->fd, t->raw + t->raw_len, (int)(sizeof(t->raw) - t->raw_len), timeout_ms);
  if (r > 0) { t->raw_len += (u32)r; return 1; }
  if (r == 0) return 0;   /* 超时 */
  return -1;              /* 错/关闭 */
}
static int tls_raw_take(nc_tls *t, u8 *out, u32 n, int timeout_ms) {
  u32 got = 0;
  while (got < n) {
    u32 avail = t->raw_len - t->raw_pos;
    if (avail == 0) {
      int fr = tls_raw_fill(t, timeout_ms);
      if (fr <= 0) return fr;
      avail = t->raw_len - t->raw_pos;
    }
    u32 take = n - got < avail ? n - got : avail;
    for (u32 i = 0; i < take; i++) out[got + i] = t->raw[t->raw_pos + i];
    t->raw_pos += take;
    got += take;
  }
  return 1;
}

/* 发送一条 TLS 记录（已加密或明文由调用方给好 payload） */
static int tls_send_raw_record(nc_tls *t, u8 type, const u8 *payload, u32 len, int timeout_ms) {
  u8 hdr[5];
  hdr[0] = type; hdr[1] = 0x03; hdr[2] = (t->mode == TLS_MODE_PLAIN || t->mode == TLS_MODE_13_HS ? 0x03 : 0x03);
  tls_wr16(hdr + 3, (u16)len);
  if (n_send_wait(t->fd, hdr, 5, timeout_ms) != 5) return -1;
  if (len && n_send_wait(t->fd, payload, (int)len, timeout_ms) != (int)len) return -1;
  return 0;
}

static void tls13_nonce(const u8 iv[12], u64 seq, u8 nonce[12]) {
  for (int i = 0; i < 12; i++) nonce[i] = iv[i];
  for (int i = 0; i < 8; i++) nonce[11 - i] ^= (u8)(seq >> (i * 8));
}
static void tls12_nonce(const u8 iv4[12], const u8 explicit_nonce[8], u8 nonce[12]) {
  for (int i = 0; i < 4; i++) nonce[i] = iv4[i];
  for (int i = 0; i < 8; i++) nonce[4 + i] = explicit_nonce[i];
}
static void tls13_expand_label(u8 *out, u32 outlen, const u8 *secret, const char *label,
                               const u8 *ctx, u32 ctxlen) {
  u8 info[320];
  u32 n = 0;
  info[n++] = (u8)(outlen >> 8);
  info[n++] = (u8)outlen;
  u32 ll = 0;
  while (label[ll]) ll++;
  info[n++] = (u8)(6 + ll);
  const char *pre = "tls13 ";
  for (int i = 0; i < 6; i++) info[n++] = (u8)pre[i];
  for (u32 i = 0; i < ll; i++) info[n++] = (u8)label[i];
  info[n++] = (u8)ctxlen;
  for (u32 i = 0; i < ctxlen; i++) info[n++] = ctx[i];
  nc_hkdf_expand(secret, info, n, out, outlen);
}
static void tls_trans_hash(nc_tls *t, u8 out[32]) {
  nc_sha256_ctx c = t->trans;
  nc_sha256_final(&c, out);
}
static void tls13_derive_secret(u8 out[32], const u8 secret[32], const char *label, const u8 hash[32]) {
  tls13_expand_label(out, 32, secret, label, hash, 32);
}

/* 读取一条记录并完成解密，输出内容类型和明文（不含 TLS1.3 的尾部类型字节） */
static int tls_read_record(nc_tls *t, u8 *out_type, u8 *out, u32 *outlen, int timeout_ms) {
  for (;;) {
    u8 hdr[5];
    int r = tls_raw_take(t, hdr, 5, timeout_ms);
    if (r <= 0) return r;
    u8 rt = hdr[0];
    u32 rl = tls_rd16(hdr + 3);
    if (rl > 16640) return -1;
    u8 *buf = tls_io_buf;
    r = tls_raw_take(t, buf, rl, timeout_ms);
    if (r <= 0) return r;
    if (rt == 20) continue; /* ChangeCipherSpec 忽略 */
    if (t->mode == TLS_MODE_PLAIN) {
      if (rt == 21) { t->last_alert = rl >= 2 ? buf[1] : 0; return -1; }
      tls_copy(out, buf, rl);
      *out_type = rt; *outlen = rl;
      return 1;
    }
    if (t->mode == TLS_MODE_13_HS || t->mode == TLS_MODE_13_APP) {
      if (rt == 21) { /* 明文 alert */
        t->last_alert = rl >= 2 ? buf[1] : 0;
        return -1;
      }
      if (rt != 23 || rl < 17) return -1;
      u8 nonce[12];
      tls13_nonce(t->siv, t->sseq, nonce);
      u8 aad[5]; aad[0] = hdr[0]; aad[1] = hdr[1]; aad[2] = hdr[2]; aad[3] = hdr[3]; aad[4] = hdr[4];
      u32 clen = rl - 16;
      int ok = nc_aes_gcm_decrypt(t->skey, nonce, aad, 5, buf, clen, buf + clen, out);
      t->sseq++;
      if (!ok) return -1;
      u8 inner = out[clen - 1];
      if (inner == 21) { t->last_alert = clen >= 2 ? out[1] : 0; return -1; }
      *out_type = inner;
      *outlen = clen - 1;
      return 1;
    }
    /* TLS 1.2 加密记录 */
    if (t->mode == TLS_MODE_12_HS || t->mode == TLS_MODE_12_APP) {
      if (rt == 21) { t->last_alert = rl >= 2 ? buf[1] : 0; return -1; }
      if ((rt != 22 && rt != 23) || rl < 24) return -1;
      u8 exp[8];
      for (int i = 0; i < 8; i++) exp[i] = buf[i];
      u8 nonce[12];
      tls12_nonce(t->siv, exp, nonce);
      u8 aad[13];
      for (int i = 0; i < 8; i++) aad[i] = (u8)(t->sseq >> (56 - i * 8));
      aad[8] = rt; aad[9] = 0x03; aad[10] = 0x03;
      u32 clen = rl - 8 - 16;
      tls_wr16(aad + 11, (u16)clen);
      int ok = nc_aes_gcm_decrypt(t->skey, nonce, aad, 13, buf + 8, clen, buf + 8 + clen, out);
      t->sseq++;
      if (!ok) return -1;
      *out_type = rt; *outlen = clen;
      return 1;
    }
    return -1;
  }
}

/* 取一条完整握手消息（4字节头+体），累积在 hs_buf；返回消息长度，失败 -1/0(超时) */
static int tls_hs_next(nc_tls *t, u8 *msg, u32 cap, u32 *mlen, int timeout_ms) {
  for (;;) {
    if (t->hs_len >= 4) {
      u32 need = 4 + (((u32)t->hs_buf[1] << 16) | ((u32)t->hs_buf[2] << 8) | t->hs_buf[3]);
      if (need > cap || need > sizeof(t->hs_buf)) return -1;
      if (t->hs_len >= need) {
        tls_copy(msg, t->hs_buf, need);
        for (u32 i = need; i < t->hs_len; i++) t->hs_buf[i - need] = t->hs_buf[i];
        t->hs_len -= need;
        *mlen = need;
        return 1;
      }
    }
    u8 rt; u8 *rec = tls_hs_rec; u32 rl;
    int r = tls_read_record(t, &rt, rec, &rl, timeout_ms);
    if (r <= 0) return r;
    if (rt != 22) return -1;
    if (t->hs_len + rl > sizeof(t->hs_buf)) return -1;
    for (u32 i = 0; i < rl; i++) t->hs_buf[t->hs_len + i] = rec[i];
    t->hs_len += rl;
  }
}

static void tls_trans_add(nc_tls *t, const u8 *msg, u32 len) {
  nc_sha256_update(&t->trans, msg, len);
}

/* 发送握手消息（明文，客户端侧） */
static int tls_send_hs_plain(nc_tls *t, const u8 *msg, u32 len, int timeout_ms) {
  return tls_send_raw_record(t, 22, msg, len, timeout_ms);
}

/* 加密发送一条记录（按当前 mode 使用握手或应用密钥） */
static int tls_send_enc(nc_tls *t, u8 inner_type, const u8 *data, u32 len, int timeout_ms) {
  if (t->mode == TLS_MODE_13_HS || t->mode == TLS_MODE_13_APP) {
    u8 *pt = tls_enc_pt, *rec = tls_enc_rec;
    if (len > 16384) len = 16384;
    tls_copy(pt, data, len);
    pt[len] = inner_type;
    u32 plen = len + 1;
    u8 nonce[12];
    tls13_nonce(t->civ, t->cseq, nonce);
    u8 hdr[5];
    hdr[0] = 23; hdr[1] = 3; hdr[2] = 3;
    tls_wr16(hdr + 3, (u16)(plen + 16));
    u8 tag[16];
    nc_aes_gcm_encrypt(t->ckey, nonce, hdr, 5, pt, plen, tls_enc_ct, tag);
    tls_copy(rec, tls_enc_ct, plen);
    tls_copy(rec + plen, tag, 16);
    t->cseq++;
    if (tls_send_raw_record(t, 23, rec, plen + 16, timeout_ms) != 0) return -1;
    return (int)len;
  }
  if (t->mode == TLS_MODE_12_HS || t->mode == TLS_MODE_12_APP) {
    u8 *rec = tls_enc_rec;
    if (len > 16384) len = 16384;
    u8 exp[8];
    for (int i = 0; i < 8; i++) exp[i] = (u8)(t->cseq >> (56 - i * 8));
    u8 nonce[12];
    tls12_nonce(t->civ, exp, nonce);
    u8 aad[13];
    for (int i = 0; i < 8; i++) aad[i] = (u8)(t->cseq >> (56 - i * 8));
    aad[8] = inner_type; aad[9] = 3; aad[10] = 3;
    tls_wr16(aad + 11, (u16)len);
    u8 tag[16];
    nc_aes_gcm_encrypt(t->ckey, nonce, aad, 13, data, len, rec + 8, tag);
    tls_copy(rec, exp, 8);
    tls_copy(rec + 8 + len, tag, 16);
    t->cseq++;
    if (tls_send_raw_record(t, inner_type, rec, 8 + len + 16, timeout_ms) != 0) return -1;
    return (int)len;
  }
  return -1;
}

/* 调试错误码：存到 t->last_alert 与 t->failed */
static int tls_fail(nc_tls *t, int code) { t->failed = code; return -1; }

/* 建立 TLS 连接。成功返回 0；失败返回负的错误阶段码（见 tls_strerror） */
static int tls_connect(nc_tls *t, const char *host, u32 ip, u16 port, int timeout_ms) {
  tls_zero(t, sizeof(*t));
  t->fd = n_socket(1 /* SOCK_STREAM */);
  if (t->fd < 0) return tls_fail(t, -1);
  if (n_connect_wait(t->fd, ip, port, timeout_ms) != 0) return tls_fail(t, -2);
  t->mode = TLS_MODE_PLAIN;

  u8 cli_rand[32], sid[32], priv[32], pub[32];
  u8 ppriv[32], ppx[32], ppy[32];
  n_rand_bytes(cli_rand, 32);
  n_rand_bytes(sid, 32);
  n_rand_bytes(priv, 32);
  n_rand_bytes(ppriv, 32);
  ppriv[0] &= 0x7f; ppriv[31] |= 1;
  nc_x25519_base(pub, priv);
  p256_scalarmult_ex(ppx, ppy, ppriv, NC_P256_GX_BE, NC_P256_GY_BE);
  nc_sha256_init(&t->trans);

  /* ---------------- ClientHello ---------------- */
  u8 ch[640];
  u32 p = 4;
  tls_wr16(ch + p, 0x0303); p += 2;
  tls_copy(ch + p, cli_rand, 32); p += 32;
  ch[p++] = 32;
  tls_copy(ch + p, sid, 32); p += 32;
  /* cipher suites: TLS_AES_128_GCM_SHA256, ECDHE_RSA_AES128_GCM_SHA256, ECDHE_ECDSA_AES128_GCM_SHA256 */
  tls_wr16(ch + p, 6); p += 2;
  tls_wr16(ch + p, 0x1301); p += 2;
  tls_wr16(ch + p, 0xC02F); p += 2;
  tls_wr16(ch + p, 0xC02B); p += 2;
  ch[p++] = 1; ch[p++] = 0; /* compression methods */
  u32 ext_len_pos = p;
  p += 2;
  /* SNI */
  if (!n_looks_like_ipv4(host)) {
    u32 hl = 0; while (host[hl] && hl < 200) hl++;
    tls_wr16(ch + p, 0); p += 2;
    tls_wr16(ch + p, (u16)(5 + hl)); p += 2;
    tls_wr16(ch + p, (u16)(3 + hl)); p += 2;
    ch[p++] = 0;
    tls_wr16(ch + p, (u16)hl); p += 2;
    tls_copy(ch + p, host, hl); p += hl;
  }
  /* supported_groups: x25519, secp256r1 */
  tls_wr16(ch + p, 0x000a); p += 2;
  tls_wr16(ch + p, 6); p += 2;
  tls_wr16(ch + p, 4); p += 2;
  tls_wr16(ch + p, 0x001d); p += 2;
  tls_wr16(ch + p, 0x0017); p += 2;
  /* ec_point_formats */
  tls_wr16(ch + p, 0x000b); p += 2;
  tls_wr16(ch + p, 2); p += 2;
  ch[p++] = 1; ch[p++] = 0;
  /* signature_algorithms */
  tls_wr16(ch + p, 0x000d); p += 2;
  tls_wr16(ch + p, 14); p += 2;
  tls_wr16(ch + p, 12); p += 2;
  const u16 sigalgs[6] = {0x0403, 0x0804, 0x0401, 0x0503, 0x0805, 0x0501};
  for (int i = 0; i < 6; i++) { tls_wr16(ch + p, sigalgs[i]); p += 2; }
  /* ALPN http/1.1 */
  tls_wr16(ch + p, 0x0010); p += 2;
  tls_wr16(ch + p, 11); p += 2;
  tls_wr16(ch + p, 9); p += 2;
  ch[p++] = 8;
  const char *alpn = "http/1.1";
  for (int i = 0; i < 8; i++) ch[p++] = (u8)alpn[i];
  /* supported_versions */
  tls_wr16(ch + p, 0x002b); p += 2;
  tls_wr16(ch + p, 5); p += 2;
  ch[p++] = 4;
  tls_wr16(ch + p, 0x0304); p += 2;
  tls_wr16(ch + p, 0x0303); p += 2;
  /* psk_key_exchange_modes */
  tls_wr16(ch + p, 0x002d); p += 2;
  tls_wr16(ch + p, 2); p += 2;
  ch[p++] = 1; ch[p++] = 1;
  /* key_share: x25519 + secp256r1 */
  tls_wr16(ch + p, 0x0033); p += 2;
  tls_wr16(ch + p, 107); p += 2;
  tls_wr16(ch + p, 105); p += 2;
  tls_wr16(ch + p, 0x001d); p += 2;
  tls_wr16(ch + p, 32); p += 2;
  tls_copy(ch + p, pub, 32); p += 32;
  tls_wr16(ch + p, 0x0017); p += 2;
  tls_wr16(ch + p, 65); p += 2;
  ch[p++] = 4;
  tls_copy(ch + p, ppx, 32); p += 32;
  tls_copy(ch + p, ppy, 32); p += 32;
  /* renegotiation_info */
  tls_wr16(ch + p, 0xff01); p += 2;
  tls_wr16(ch + p, 1); p += 2;
  ch[p++] = 0;
  tls_wr16(ch + ext_len_pos, (u16)(p - ext_len_pos - 2));
  ch[0] = 1;
  tls_wr24(ch + 1, p - 4);
  nc_sha256_update(&t->trans, ch, p);
  if (tls_send_hs_plain(t, ch, p, timeout_ms) != 0) return tls_fail(t, -3);

  /* ---------------- ServerHello ---------------- */
  u8 *msg = tls_sh_msg;
  u32 ml = 0;
  int r = tls_hs_next(t, msg, sizeof(tls_sh_msg), &ml, timeout_ms);
  if (r <= 0) return tls_fail(t, -4);
  if (msg[0] != 2 || ml < 38) return tls_fail(t, -5);
  tls_trans_add(t, msg, ml);
  u8 *sh = msg + 4;
  u32 shl = ml - 4;
  u32 q = 2 + 32;
  u32 sidl = sh[q++];
  if (q + sidl + 3 > shl) return tls_fail(t, -6);
  q += sidl;
  u16 cs = tls_rd16(sh + q); q += 2;
  ch[0] = 0; /* unused */
  q += 1; /* compression */
  if (q + 2 <= shl) {
    u16 extl = tls_rd16(sh + q); q += 2;
    u32 end = q + extl;
    if (end > shl) return tls_fail(t, -7);
    int sv13 = 0, have_ks = 0;
    u16 ks_group = 0;
    u8 spub[65];
    while (q + 4 <= end) {
      u16 et = tls_rd16(sh + q); q += 2;
      u16 el = tls_rd16(sh + q); q += 2;
      if (q + el > end) return tls_fail(t, -8);
      if (et == 43) {
        if (el >= 2) {
          u16 v = tls_rd16(sh + q);
          if (v == 0x0304) sv13 = 1;
        }
      } else if (et == 51) {
        if (el >= 36) {
          /* group(2) keylen(2) key */
          u16 grp = tls_rd16(sh + q);
          u16 kl = tls_rd16(sh + q + 2);
          if (grp == 0x001d && kl == 32 && el >= 4 + 32) {
            tls_copy(spub, sh + q + 4, 32);
            have_ks = 1; ks_group = grp;
          } else if (grp == 0x0017 && kl == 65 && el >= 4 + 65 && sh[q + 4] == 4) {
            tls_copy(spub, sh + q + 4, 65);
            have_ks = 1; ks_group = grp;
          }
        }
      }
      q += el;
    }
    t->is13 = sv13;
    if (sv13) {
      if (cs != 0x1301) return tls_fail(t, -9);
      if (!have_ks) return tls_fail(t, -10);
      /* TLS 1.3 密钥推导 */
      u8 shared[32];
      if (ks_group == 0x0017) p256_scalarmult(shared, ppriv, spub + 1, spub + 33);
      else nc_x25519(shared, priv, spub);
      u8 zeros[32], early[32], der1[32], hs[32], empty_hash[32];
      tls_zero(zeros, 32);
      nc_sha256("", 0, empty_hash);
      nc_hkdf_extract(zeros, 32, zeros, 32, early);
      tls13_expand_label(der1, 32, early, "derived", empty_hash, 32);
      nc_hkdf_extract(der1, 32, shared, 32, hs);
      u8 th[32];
      tls_trans_hash(t, th);
      u8 c_hs[32], s_hs[32];
      tls13_derive_secret(c_hs, hs, "c hs traffic", th);
      tls13_derive_secret(s_hs, hs, "s hs traffic", th);
      tls13_expand_label(t->ckey, 16, c_hs, "key", 0, 0);
      tls13_expand_label(t->civ, 12, c_hs, "iv", 0, 0);
      tls13_expand_label(t->skey, 16, s_hs, "key", 0, 0);
      tls13_expand_label(t->siv, 12, s_hs, "iv", 0, 0);
      t->cseq = 0; t->sseq = 0;
      t->mode = TLS_MODE_13_HS;
      /* 读 EE / Certificate / CertificateVerify / Finished */
      int got_fin = 0;
      u32 fin_off = 0, fin_len = 0;
      static u8 fin_msg[128];
      int guard = 0;
      while (!got_fin) {
        if (++guard > 32) return tls_fail(t, -11);
        r = tls_hs_next(t, msg, sizeof(tls_sh_msg), &ml, timeout_ms);
        if (r <= 0) return tls_fail(t, -12);
        if (ml < 4) return tls_fail(t, -13);
        if (msg[0] == 8 || msg[0] == 11 || msg[0] == 15) {
          tls_trans_add(t, msg, ml);
        } else if (msg[0] == 20) {
          /* Finished */
          if (ml != 36) return tls_fail(t, -14);
          u8 th2[32];
          tls_trans_hash(t, th2);
          u8 sfk[32], exp[32];
          tls13_expand_label(sfk, 32, s_hs, "finished", 0, 0);
          nc_hmac_sha256(sfk, 32, th2, 32, exp);
          if (!tls_memeq(exp, msg + 4, 32)) return tls_fail(t, -15);
          tls_copy(fin_msg, msg, 36);
          fin_off = 0; fin_len = 36;
          tls_trans_add(t, fin_msg, 36);
          got_fin = 1;
        } else if (msg[0] == 4) {
          /* NewSessionTicket（握手期间少见）忽略 */
        } else {
          return tls_fail(t, -16);
        }
      }
      (void)fin_off; (void)fin_len;
      /* 应用流量密钥 */
      u8 th3[32], der2[32], master[32], c_ap[32], s_ap[32];
      tls_trans_hash(t, th3);
      tls13_expand_label(der2, 32, hs, "derived", empty_hash, 32);
      nc_hkdf_extract(der2, 32, zeros, 32, master);
      tls13_derive_secret(c_ap, master, "c ap traffic", th3);
      tls13_derive_secret(s_ap, master, "s ap traffic", th3);
      /* 客户端 Finished（用握手密钥） */
      u8 cfk[32], cver[32];
      tls13_expand_label(cfk, 32, c_hs, "finished", 0, 0);
      nc_hmac_sha256(cfk, 32, th3, 32, cver);
      u8 cfin[36];
      cfin[0] = 20; tls_wr24(cfin + 1, 32);
      tls_copy(cfin + 4, cver, 32);
      if (tls_send_enc(t, 22, cfin, 36, timeout_ms) < 0) return tls_fail(t, -17);
      /* 切换到应用密钥 */
      tls13_expand_label(t->ckey, 16, c_ap, "key", 0, 0);
      tls13_expand_label(t->civ, 12, c_ap, "iv", 0, 0);
      tls13_expand_label(t->skey, 16, s_ap, "key", 0, 0);
      tls13_expand_label(t->siv, 12, s_ap, "iv", 0, 0);
      t->cseq = 0; t->sseq = 0;
      t->mode = TLS_MODE_13_APP;
      return 0;
    }
  } else {
    return tls_fail(t, -18);
  }
  /* ---------------- TLS 1.2 ---------------- */
  t->is13 = 0;
  if (cs != 0xC02F && cs != 0xC02B) return tls_fail(t, -19);
  u8 srv_rand[32];
  tls_copy(srv_rand, sh + 2, 32);
  u8 spub[65];
  u16 srv_group = 0;
  int have_spub = 0;
  int got_shd = 0;
  int guard = 0;
  while (!got_shd) {
    if (++guard > 32) return tls_fail(t, -20);
    r = tls_hs_next(t, msg, sizeof(tls_sh_msg), &ml, timeout_ms);
    if (r <= 0) return tls_fail(t, -21);
    if (ml < 4) return tls_fail(t, -22);
    tls_trans_add(t, msg, ml);
    if (msg[0] == 12) {
      /* ServerKeyExchange */
      u8 *b = msg + 4; u32 bl = ml - 4;
      if (bl < 4 || b[0] != 3) return tls_fail(t, -23);
      u16 curve = tls_rd16(b + 1);
      u8 pl = b[3];
      if (4 + (u32)pl > bl) return tls_fail(t, -24);
      if (curve == 0x001d && pl == 32) {
        tls_copy(spub, b + 4, 32);
        srv_group = curve; have_spub = 1;
      } else if (curve == 0x0017 && pl == 65 && b[4] == 4) {
        tls_copy(spub, b + 4, 65);
        srv_group = curve; have_spub = 1;
      } else return tls_fail(t, -24);
    } else if (msg[0] == 11 || msg[0] == 13) {
      /* Certificate / CertificateRequest 忽略 */
    } else if (msg[0] == 14) {
      got_shd = 1;
    } else if (msg[0] == 2) {
      /* 重协商或重复 SH */
    } else {
      return tls_fail(t, -25);
    }
  }
  if (!have_spub) return tls_fail(t, -26);
  u8 shared[32];
  if (srv_group == 0x0017) p256_scalarmult(shared, ppriv, spub + 1, spub + 33);
  else nc_x25519(shared, priv, spub);
  /* master secret */
  u8 seed[64];
  tls_copy(seed, cli_rand, 32);
  tls_copy(seed + 32, srv_rand, 32);
  u8 master[48];
  nc_tls12_prf(shared, 32, "master secret", seed, 64, master, 48);
  /* key block: client key 16, server key 16, client iv 4, server iv 4 */
  u8 seed2[64];
  tls_copy(seed2, srv_rand, 32);
  tls_copy(seed2 + 32, cli_rand, 32);
  u8 kblock[40];
  nc_tls12_prf(master, 48, "key expansion", seed2, 64, kblock, 40);
  tls_copy(t->ckey, kblock, 16);
  tls_copy(t->skey, kblock + 16, 16);
  for (int i = 0; i < 4; i++) { t->civ[i] = kblock[32 + i]; t->siv[i] = kblock[36 + i]; }
  t->cseq = 0; t->sseq = 0;
  /* ClientKeyExchange（按服务器所选曲线发送公钥） */
  u8 cke[72];
  u32 cken;
  if (srv_group == 0x0017) {
    cke[0] = 16; tls_wr24(cke + 1, 66);
    cke[4] = 65; cke[5] = 4;
    tls_copy(cke + 6, ppx, 32);
    tls_copy(cke + 38, ppy, 32);
    cken = 70;
  } else {
    cke[0] = 16; tls_wr24(cke + 1, 33);
    cke[4] = 32;
    tls_copy(cke + 5, pub, 32);
    cken = 37;
  }
  tls_trans_add(t, cke, cken);
  if (tls_send_hs_plain(t, cke, cken, timeout_ms) != 0) return tls_fail(t, -27);
  /* client Finished */
  u8 th[32];
  tls_trans_hash(t, th);
  u8 cver[12];
  nc_tls12_prf(master, 48, "client finished", th, 32, cver, 12);
  u8 cfin[16];
  cfin[0] = 20; tls_wr24(cfin + 1, 12);
  tls_copy(cfin + 4, cver, 12);
  u8 ccs[1] = {1};
  if (tls_send_raw_record(t, 20, ccs, 1, timeout_ms) != 0) return tls_fail(t, -28);
  t->mode = TLS_MODE_12_HS;
  if (tls_send_enc(t, 22, cfin, 16, timeout_ms) < 0) return tls_fail(t, -29);
  tls_trans_add(t, cfin, 16);
  /* server Finished（TLS1.2 记录解密） */
  r = tls_hs_next(t, msg, sizeof(tls_sh_msg), &ml, timeout_ms);
  if (r <= 0) return tls_fail(t, -30);
  if (msg[0] != 20 || ml != 16) return tls_fail(t, -31);
  tls_trans_hash(t, th);
  u8 sexp[12];
  nc_tls12_prf(master, 48, "server finished", th, 32, sexp, 12);
  if (!tls_memeq(sexp, msg + 4, 12)) return tls_fail(t, -32);
  t->mode = TLS_MODE_12_APP;
  return 0;
}

static int tls_write(nc_tls *t, const u8 *data, u32 len, int timeout_ms) {
  if (t->failed) return -1;
  u32 off = 0;
  while (off < len) {
    u32 chunk = len - off > 16384 ? 16384 : len - off;
    int w = tls_send_enc(t, 23, data + off, chunk, timeout_ms);
    if (w <= 0) return -1;
    off += (u32)w;
  }
  return (int)off;
}

/* 读取应用数据：>0 字节数；0 超时/暂无；-1 连接关闭或错误 */
static int tls_read(nc_tls *t, u8 *out, u32 maxlen, int timeout_ms) {
  if (t->failed) return -1;
  for (;;) {
    if (t->plain_pos < t->plain_len) {
      u32 avail = t->plain_len - t->plain_pos;
      u32 take = maxlen < avail ? maxlen : avail;
      tls_copy(out, t->plain + t->plain_pos, take);
      t->plain_pos += take;
      return (int)take;
    }
    u8 rt; u32 rl;
    int r = tls_read_record(t, &rt, t->plain, &rl, timeout_ms);
    if (r <= 0) return r;
    if (rt == 23) {
      if (rl == 0) continue;
      t->plain_len = rl; t->plain_pos = 0;
      continue;
    }
    if (rt == 22) {
      /* 握手后消息（NewSessionTicket 等）忽略 */
      continue;
    }
    if (rt == 21) { t->last_alert = rl >= 2 ? t->plain[1] : 0; return -1; }
    /* TLS1.2 里新会话票据是 type 22 加密? 或是 23 里的握手，这里忽略未知 */
  }
}

static void tls_close(nc_tls *t) {
  if (t->fd >= 0) n_close(t->fd);
  t->fd = -1;
}

static const char *tls_errstr(nc_tls *t) {
  if (!t->failed) return "ok";
  switch (t->failed) {
    case -1: return "socket";
    case -2: return "tcp connect";
    case -3: return "send clienthello";
    case -4: return "read serverhello timeout";
    case -5: return "bad serverhello";
    case -9: return "cipher unsupported";
    case -10: return "no key_share";
    case -12: return "handshake timeout";
    case -15: return "server finished mismatch";
    case -17: return "send finished failed";
    case -19: return "tls12 cipher unsupported";
    case -32: return "tls12 server finished mismatch";
    default: return "tls handshake error";
  }
}

#endif
