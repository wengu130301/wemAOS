/* wemAOS P3.6 固件加载：把手机上原有 Android 分区里的 Wi-Fi / 基带固件挂进来
 * 供内核 request_firmware（/lib/firmware）使用。只读挂载，不改写分区。
 * 设备端：扫 /dev/block/by-name/{modem,firmware,system,vendor}，拷贝匹配文件。
 * 主机端（WEM_HOST_BUILD）：从 P3_FW_SRC 目录读，便于自测。
 */
#ifndef P3_FWLOAD_H
#define P3_FWLOAD_H

#ifdef WEM_HOST_BUILD
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

static int fw_host_copy(const char *src, const char *dst) {
  FILE *in = fopen(src, "rb");
  if (!in) return -1;
  FILE *out = fopen(dst, "wb");
  if (!out) { fclose(in); return -1; }
  char buf[8192];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
    if (fwrite(buf, 1, n, out) != n) { fclose(in); fclose(out); return -1; }
  }
  fclose(in);
  fclose(out);
  return 0;
}
static void fw_mkdir_p(const char *path) {
  char tmp[256];
  snprintf(tmp, sizeof(tmp), "%s", path);
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
  }
  mkdir(tmp, 0755);
}
static int fw_ends(const char *n, const char *suf) {
  int ln = 0, ls = 0;
  while (n[ln]) ln++;
  while (suf[ls]) ls++;
  if (ls > ln) return 0;
  for (int i = 0; i < ls; i++) if (n[ln - ls + i] != suf[i]) return 0;
  return 1;
}
static int fw_is_fw_name(const char *n) {
  if (!n || n[0] == '.') return 0;
  /* 段文件：modem.b00..modem.b47 / mba.bNN / wcnss.bNN（内核 PIL 按 .mdt 列表逐段加载） */
  int L = 0; while (n[L]) L++;
  if (L >= 4 && n[L - 4] == '.' && n[L - 3] == 'b') {
    int ok = 1;
    for (int i = L - 2; i < L; i++) {
      char c = n[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) ok = 0;
    }
    if (ok) return 1;
  }
  if (fw_ends(n, ".mdt") || fw_ends(n, ".mbn") || fw_ends(n, ".elf")) return 1;
  /* 内核 wlan_pld 实际请求名（Image.gz-dtb 字符串）：athwlan.bin / athsetup.bin /
   * otp.bin / utf.bin / epping.bin / fakeboar.bin。缺 athwlan/athsetup 时 probe 必败，
   * 即使 WCNSS_qcom_cfg.ini 与 wlan_mac.bin 已就位（真机「固件已就位但驱动未就绪」根因）。 */
  const char *keys[] = {
    "athwlan", "athsetup", "otp.bin", "utf.bin", "epping", "fakeboar",
    "wlan_mac.bin", "WCNSS_qcom_cfg.ini", "WCNSS", "bdwlan", "m3.bin",
    "wlanmdsp", "wcnss", "ipa_fws", "amss", NULL
  };
  for (int i = 0; keys[i]; i++) if (strstr(n, keys[i])) return 1;
  if (fw_ends(n, ".ini") && strstr(n, "wlan")) return 1;
  return 0;
}
/* 内核按裸名（相对 /lib/firmware）请求的 WLAN 主固件：除落根目录外，
 * 再双写一份到 wlan/qca_cld/，避免路径差异导致 request_firmware 落空 */
static int fw_wlan_bare(const char *n) {
  const char *ks[] = {
    "athwlan.bin", "athsetup.bin", "otp.bin", "utf.bin",
    "epping.bin", "fakeboar.bin", "m3.bin", "wlanmdsp.mbn", 0
  };
  for (int i = 0; ks[i]; i++) {
    int a = 1;
    for (int j = 0; ks[i][j] || n[j]; j++) if (ks[i][j] != n[j]) { a = 0; break; }
    if (a) return 1;
  }
  return 0;
}
/* 目标路径锚定：内核 request_firmware 相对 /lib/firmware 查找。
 * 真机分区里文件多在 image/ 或分区根（如 image/wlan/qca_cld/X、image/modem.mdt），
 * 必须剥掉 image/ 等前缀：含 wlan/ 则从 wlan/ 起；含 ipa/ 从 ipa/ 起；
 * 其余（modem.mdt / mba.mbn / modem.bNN）只取基名落 /lib/firmware 根。 */
static void fw_dest_rel(const char *rel2, char *out, int cap) {
  const char *w = NULL, *ip = NULL, *b = rel2;
  for (const char *q = rel2; *q; q++) {
    if (!w && q[0] == 'w' && q[1] == 'l' && q[2] == 'a' && q[3] == 'n' && q[4] == '/') w = q;
    if (!ip && q[0] == 'i' && q[1] == 'p' && q[2] == 'a' && q[3] == '/') ip = q;
    if (q[0] == '/') b = q + 1;
  }
  const char *p = w ? w : (ip ? ip : b);
  int i = 0;
  while (p[i] && i < cap - 1) { out[i] = p[i]; i++; }
  out[i] = 0;
}
static void fw_walk(const char *src, const char *rel, const char *dstroot, int depth, int *out) {
  if (depth > 6 || *out >= 800) return;
  char sd[320], dd[320];
  if (rel[0]) snprintf(sd, sizeof(sd), "%s/%s", src, rel);
  else snprintf(sd, sizeof(sd), "%s", src);
  DIR *d = opendir(sd);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d)) && *out < 800) {
    if (e->d_name[0] == '.') continue;
    char rel2[256];
    if (rel[0]) snprintf(rel2, sizeof(rel2), "%s/%s", rel, e->d_name);
    else snprintf(rel2, sizeof(rel2), "%s", e->d_name);
    char sp[320], dp[320], anch[256];
    snprintf(sp, sizeof(sp), "%s/%s", src, rel2);
    struct stat st;
    if (stat(sp, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      fw_walk(src, rel2, dstroot, depth + 1, out);
    } else if (fw_is_fw_name(e->d_name)) {
      fw_dest_rel(rel2, anch, sizeof(anch));
      snprintf(dp, sizeof(dp), "%s/%s", dstroot, anch);
      fw_mkdir_p(dp);
      if (fw_host_copy(sp, dp) == 0) {
        printf("[fwload] staged %s -> %s\n", rel2, dp);
        (*out)++;
      }
      /* 裸名 WLAN 主固件双写：根 + wlan/qca_cld */
      if (fw_wlan_bare(e->d_name)) {
        char dp2[320];
        snprintf(dp2, sizeof(dp2), "%s/wlan/qca_cld/%s", dstroot, e->d_name);
        fw_mkdir_p(dp2);
        fw_host_copy(sp, dp2);
        snprintf(dp2, sizeof(dp2), "%s/%s", dstroot, e->d_name);
        fw_mkdir_p(dp2);
        fw_host_copy(sp, dp2);
      }
    }
  }
  closedir(d);
}
static int fw_stage_all(void) {
  const char *src = getenv("P3_FW_SRC");
  const char *dst = getenv("P3_FW_DST");
  if (!dst) dst = "/tmp/wem_fw";
  if (!src) { printf("[fwload] no P3_FW_SRC (host stub)\n"); return 0; }
  fw_mkdir_p(dst);
  int n = 0;
  fw_walk(src, "", dst, 0, &n);
  printf("[fwload] staged %d files from %s\n", n, src);
  return n;
}

#else /* ---------------------- 设备端 ---------------------- */

#ifndef NULL
#define NULL ((void *)0)
#endif
#ifndef O_TRUNC
#define O_TRUNC 01000 /* aarch64 */
#endif
#ifndef P3_SYS_fsync
#define P3_SYS_fsync 82 /* aarch64 fsync，与 tail.c 一致 */
#endif

struct fw_de64 {
  u64 ino;
  u64 off;
  u16 reclen;
  u8 type;
  char name[];
};

static void fw_path_cat(char *out, int cap, const char *a, const char *b) {
  int n = 0;
  while (a[n] && n < cap - 1) { out[n] = a[n]; n++; }
  if (n && out[n - 1] != '/' && n < cap - 1) out[n++] = '/';
  int j = 0;
  while (b[j] && n < cap - 1) out[n++] = b[j++];
  out[n] = 0;
}
static int fw_ends(const char *n, const char *suf) {
  int ln = 0, ls = 0;
  while (n[ln]) ln++;
  while (suf[ls]) ls++;
  if (ls > ln) return 0;
  for (int i = 0; i < ls; i++) if (n[ln - ls + i] != suf[i]) return 0;
  return 1;
}
static int fw_is_fw_name(const char *n) {
  if (!n || !n[0] || n[0] == '.') return 0;
  /* PIL 段文件：modem.b00..modem.b47 / mba.bNN（只匹配 modem.b0 会漏掉 b10+，
   * 导致 modem.mdt 存在但段不全，PIL 加载失败 → 基带起不来） */
  int L = 0; while (n[L]) L++;
  if (L >= 4 && n[L - 4] == '.' && n[L - 3] == 'b') {
    int ok = 1;
    for (int i = L - 2; i < L; i++) {
      char c = n[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) ok = 0;
    }
    if (ok) return 1;
  }
  if (fw_ends(n, ".mdt") || fw_ends(n, ".mbn") || fw_ends(n, ".elf")) return 1;
  /* 内核 wlan_pld 实际请求名：athwlan.bin / athsetup.bin / otp.bin / utf.bin /
   * epping.bin / fakeboar.bin。缺 athwlan/athsetup 时 probe 必败（真机「固件已就位
   * 但驱动未就绪」根因）。 */
  const char *keys[] = {
    "athwlan", "athsetup", "otp.bin", "utf.bin", "epping", "fakeboar",
    "wlan_mac.bin", "WCNSS_qcom_cfg.ini", "WCNSS", "bdwlan", "m3.bin",
    "wlanmdsp", "wcnss", "ipa_fws", "amss", NULL
  };
  for (int i = 0; keys[i]; i++) {
    const char *h = keys[i];
    for (const char *p = n; *p; p++) {
      const char *a = p, *b = h;
      while (*a && *b && *a == *b) { a++; b++; }
      if (!*b) return 1;
    }
  }
  if (fw_ends(n, ".ini")) {
    for (const char *p = n; *p; p++) {
      if (p[0] == 'w' && p[1] == 'l' && p[2] == 'a' && p[3] == 'n') return 1;
    }
  }
  return 0;
}
/* 裸名 WLAN 主固件：根目录 + wlan/qca_cld 双写 */
static int fw_wlan_bare(const char *n) {
  const char *ks[] = {
    "athwlan.bin", "athsetup.bin", "otp.bin", "utf.bin",
    "epping.bin", "fakeboar.bin", "m3.bin", "wlanmdsp.mbn", 0
  };
  for (int i = 0; ks[i]; i++) {
    int a = 1;
    for (int j = 0; ks[i][j] || n[j]; j++) if (ks[i][j] != n[j]) { a = 0; break; }
    if (a) return 1;
  }
  return 0;
}
/* 只要路径里出现 wlan/ 段，目录里的文件一律拷走（qca_cld 固件除了主 bin
 * 还有 ini/bin/自定义名字，不靠文件名关键字过滤，避免漏文件）。 */
static int fw_in_wlan_dir(const char *rel) {
  for (const char *p = rel; *p; p++) {
    if ((p == rel || p[-1] == '/') &&
        p[0] == 'w' && p[1] == 'l' && p[2] == 'a' && p[3] == 'n' && p[4] == '/') return 1;
  }
  return 0;
}
/* 只把与 WLAN/基带关键固件相关的 staging 行打进日志：启动日志窗口只有 16KB，
 * 489 个文件逐条打印会把后面真正有用的诊断全挤出窗口。 */
static int fw_log_interesting(const char *rel) {
  static const char *ks[] = {
    "wlan", "ath", "otp.bin", "utf.bin", "wcnss", "bdwlan", "mba",
    "modem.mdt", "cfg.ini", 0
  };
  for (int i = 0; ks[i]; i++) {
    const char *h = ks[i];
    for (const char *p = rel; *p; p++) {
      const char *a = p, *b = h;
      while (*a && *b && *a == *b) { a++; b++; }
      if (!*b) return 1;
    }
  }
  return 0;
}
static int fw_exists(const char *p) {
  long fd = x_open(p, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;
  x_close(fd);
  return 1;
}
/* 目录必须用普通 O_RDONLY 打开：arm64 的 O_DIRECTORY 是 040000，
 * 0020000 是 O_DIRECT；带错标志打开 sysfs/分区目录会 EINVAL（固件扫描为 0 的主因）。 */
static long fw_open_dir(const char *p) {
  long fd = x_open(p, O_RDONLY | O_CLOEXEC);
  if (fd >= 0) return fd;
  return x_open(p, O_RDONLY);
}
/* 目标路径锚定：request_firmware 相对 /lib/firmware 查找。
 * 真机分区文件多在 image/ 之下（image/wlan/qca_cld/X、image/modem.mdt），
 * 必须剥掉 image/ 等前缀，否则内核按 /lib/firmware/wlan/... 找不到。 */
static void fw_dest_rel(const char *rel2, char *out, int cap) {
  const char *w = 0, *ip = 0, *b = rel2;
  for (const char *q = rel2; *q; q++) {
    if (!w && q[0] == 'w' && q[1] == 'l' && q[2] == 'a' && q[3] == 'n' && q[4] == '/') w = q;
    if (!ip && q[0] == 'i' && q[1] == 'p' && q[2] == 'a' && q[3] == '/') ip = q;
    if (q[0] == '/') b = q + 1;
  }
  const char *p = w ? w : (ip ? ip : b);
  int i = 0;
  while (p[i] && i < cap - 1) { out[i] = p[i]; i++; }
  out[i] = 0;
}

static int fw_copy_file(const char *src, const char *dst) {
  long in = x_open(src, O_RDONLY | O_CLOEXEC);
  if (in < 0) return -1;
  /* Read before creating the destination: a directory opens fine with
   * O_RDONLY but read fails with EISDIR, so this prevents ever materialising
   * a directory entry as an empty file in /lib/firmware. */
  static char buf[8192];
  long first = x_read(in, buf, (long)sizeof(buf));
  if (first <= 0) { x_close(in); return -1; }
  /* 先建父目录 */
  char dir[256];
  int n = 0;
  while (src[n] && n < 250) { dir[n] = src[n]; n++; }
  dir[n] = 0;
  /* dst 父目录 */
  {
    int m = 0;
    while (dst[m] && m < 250) { dir[m] = dst[m]; m++; }
    dir[m] = 0;
    int last = -1;
    for (int i = 0; dir[i]; i++) if (dir[i] == '/') last = i;
    if (last > 0) {
      dir[last] = 0;
      sc6(SYS_mkdirat, AT_FDCWD, (long)dir, 0755, 0, 0, 0);
      /* 再建一层（wlan/qca_cld） */
      int last2 = -1;
      for (int i = 0; dir[i]; i++) if (dir[i] == '/') last2 = i;
      if (last2 > 0) {
        char tmp = dir[last2];
        dir[last2] = 0;
        sc6(SYS_mkdirat, AT_FDCWD, (long)dir, 0755, 0, 0, 0);
        dir[last2] = tmp;
      }
      dir[last] = '/';
    }
  }
  long out = x_open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC);
  if (out < 0) { x_close(in); return -1; }
  x_write(out, buf, first);
  for (;;) {
    long r = x_read(in, buf, (long)sizeof(buf));
    if (r <= 0) break;
    x_write(out, buf, r);
  }
  x_close(in);
  sc1(P3_SYS_fsync, out);
  x_close(out);
  return 0;
}

static int fw_walk(const char *srcdir, const char *rel, int depth, int *out) {
  if (depth > 6 || *out >= 800) return 0;
  char dirp[256];
  if (rel[0]) fw_path_cat(dirp, sizeof(dirp), srcdir, rel);
  else fw_path_cat(dirp, sizeof(dirp), srcdir, "");
  long dfd = fw_open_dir(dirp);
  if (dfd < 0) return 0;
  /* Must be a local buffer: recursion into a subdirectory would otherwise
   * overwrite the parent's remaining dirents and make the parent misread
   * child entries as its own (copied a directory named qca_cld as a file). */
  char names[1024];
  for (;;) {
    long nr = sc6(SYS_getdents64, dfd, (long)names, (long)sizeof(names), 0, 0, 0);
    if (nr <= 0) break;
    long off = 0;
    while (off < nr && *out < 800) {
      struct fw_de64 *de = (struct fw_de64 *)(names + off);
      if (de->reclen < 20) break;
      const char *nm = de->name;
      if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) {
        off += de->reclen;
        continue;
      }
      char rel2[192];
      int k = 0;
      for (int i = 0; rel[i] && k < 160; i++) rel2[k++] = rel[i];
      if (k && k < 170) rel2[k++] = '/';
      for (int i = 0; nm[i] && k < 188; i++) rel2[k++] = nm[i];
      rel2[k] = 0;
      char sp[256], dp[256], anch[192];
      fw_path_cat(sp, sizeof(sp), srcdir, rel2);
      int is_dir = (de->type == 4) || (de->type == 0);
      if (is_dir) {
        fw_walk(srcdir, rel2, depth + 1, out);
      }
      /* Never copy a directory entry (e.g. qca_cld) over a firmware file
       * path: that turns /lib/firmware/wlan/qca_cld into a regular file and
       * blocks mkdir for every real firmware underneath it. */
      if (de->type != 4 && (fw_is_fw_name(nm) || fw_in_wlan_dir(rel2))) {
        fw_dest_rel(rel2, anch, sizeof(anch));
        fw_path_cat(dp, sizeof(dp), "/lib/firmware", anch);
        if (fw_copy_file(sp, dp) == 0) {
          (*out)++;
          if (fw_log_interesting(rel2)) {
            dstr("[fwload] "); dstr(rel2); dstr(" -> "); dstr(dp); dstr("\n");
          }
        }
        /* 裸名 WLAN 主固件双写：/lib/firmware 根 + wlan/qca_cld */
        if (fw_wlan_bare(nm)) {
          char dp2[256];
          fw_path_cat(dp2, sizeof(dp2), "/lib/firmware/wlan/qca_cld", nm);
          fw_copy_file(sp, dp2);
          fw_path_cat(dp2, sizeof(dp2), "/lib/firmware", nm);
          fw_copy_file(sp, dp2);
        }
      }
      off += de->reclen;
    }
    if (*out >= 800) break;
  }
  sc6(SYS_close, dfd, 0, 0, 0, 0, 0);
  return 0;
}

/* 分区名匹配（不区分大小写，容忍 GPT/uevent 名带 "N:" 前缀，如 0:modem） */
static int fw_low_eq(const char *a, const char *b) {
  while (*a && *b) {
    char ca = *a++, cb = *b++;
    if (ca >= 'A' && ca <= 'Z') ca += 32;
    if (cb >= 'A' && cb <= 'Z') cb += 32;
    if (ca != cb) return 0;
  }
  return *a == *b;
}
static int fw_part_name_match(const char *gpt, const char *want) {
  if (fw_low_eq(gpt, want)) return 1;
  const char *p = gpt;
  while (*p && *p != ':') p++;
  if (*p == ':') return fw_low_eq(p + 1, want);
  return 0;
}
/* GPT 直扫分区。/dev/block/by-name 与 sysfs uevent 通路在本机全部失效
 * （8 个分区全 not found），而 tail.c 的 GPT 解析（userdata → /dev/sda19）
 * 实测有效——把同一套通路搬进来：读 GPT 头 4096/512、解析 UTF-16 分区名。
 * 成功返回 1 并写 out=/dev/<disk><pno>。 */
static int fw_gpt_part_path(const char *want, char *out, int cap) {
  u8 hdr[512];
  const char *letters = "abcdef";
  for (int pi = 0; pi < 2; pi++) {
    const char *pfx = (pi == 0) ? "sd" : "vd";
    for (int i = 0; i < 6; i++) {
      char disk[20];
      int k = 0;
      const char *pre = "/dev/";
      while (*pre) disk[k++] = *pre++;
      disk[k++] = pfx[0]; disk[k++] = pfx[1]; disk[k++] = letters[i]; disk[k] = 0;
      long fd = x_open(disk, O_RDONLY | O_CLOEXEC);
      if (fd < 0) continue;
      long sec = 0;
      long n = x_pread(fd, hdr, 512, 4096);
      if (n == 512 && hdr[0] == 'E' && hdr[1] == 'F' && hdr[2] == 'I') sec = 4096;
      else {
        n = x_pread(fd, hdr, 512, 512);
        if (n == 512 && hdr[0] == 'E' && hdr[1] == 'F' && hdr[2] == 'I') sec = 512;
      }
      if (!sec) { x_close(fd); continue; }
      u64 pe = *(u64 *)(hdr + 72);
      u32 num = *(u32 *)(hdr + 80);
      u32 esz = *(u32 *)(hdr + 84);
      if (num == 0 || num > 256 || esz < 128 || esz > 512) { x_close(fd); continue; }
      int found = 0;
      for (u32 t = 0; t < num && !found; t++) {
        u8 e[128];
        if (x_pread(fd, e, 128, (long)(pe * (u64)sec + (u64)t * esz)) != 128) break;
        int nz = 0;
        for (int q = 0; q < 16; q++) if (e[q]) { nz = 1; break; }
        if (!nz) continue;
        char nm[40];
        int j = 0;
        for (int q = 0; q < 36; q++) {
          u16 c = *(u16 *)(e + 56 + q * 2);
          if (c == 0) break;
          nm[j++] = (char)(c & 0x7f);
        }
        nm[j] = 0;
        if (fw_part_name_match(nm, want)) {
          int z = 0;
          while (disk[z] && z < cap - 1) { out[z] = disk[z]; z++; }
          int v = (int)t + 1;
          char num2[12]; int nn = 0;
          do { num2[nn++] = (char)('0' + v % 10); v /= 10; } while (v);
          while (nn && z < cap - 1) out[z++] = num2[--nn];
          out[z] = 0;
          found = 1;
        }
      }
      x_close(fd);
      if (found) return 1;
    }
  }
  return 0;
}
/* 解析块设备路径：
 *  1) /dev/block/by-name/<name>（有 ueventd 时存在）
 *  2) /dev/block/bootdevice/by-name/<name>
 *  3) /dev/block/by-partlabel/<name>
 *  4) GPT 直扫（前三条全失效时的主通路，userdata 已验证）
 *  5) 扫 sys/class/block 下各盘的 uevent 文件（PARTLABEL/PARTNAME，容错大小写与 N: 前缀）
 * 成功返回 1 并写 out。 */
static int fw_part_path(const char *name, char *out, int cap) {
  char t[128];
  fw_path_cat(t, sizeof(t), "/dev/block/by-name", name);
  if (fw_exists(t)) { fw_path_cat(out, (int)cap, "/dev/block/by-name", name); return 1; }
  fw_path_cat(t, sizeof(t), "/dev/block/bootdevice/by-name", name);
  if (fw_exists(t)) { fw_path_cat(out, (int)cap, "/dev/block/bootdevice/by-name", name); return 1; }
  fw_path_cat(t, sizeof(t), "/dev/block/by-partlabel", name);
  if (fw_exists(t)) { fw_path_cat(out, (int)cap, "/dev/block/by-partlabel", name); return 1; }
  /* GPT 直扫（主通路） */
  if (fw_gpt_part_path(name, out, cap)) return 1;
  /* sysfs 扫 PARTLABEL */
  long dfd = fw_open_dir("/sys/class/block");
  if (dfd < 0) return 0;
  static char names[2048];
  int found = 0;
  for (;;) {
    long nr = sc6(SYS_getdents64, dfd, (long)names, (long)sizeof(names), 0, 0, 0);
    if (nr <= 0) break;
    long off = 0;
    while (off < nr && !found) {
      struct fw_de64 *de = (struct fw_de64 *)(names + off);
      if (de->reclen < 20) break;
      const char *nm = de->name;
      if (nm[0] == '.') { off += de->reclen; continue; }
      char up[160];
      fw_path_cat(up, sizeof(up), "/sys/class/block", nm);
      fw_path_cat(up, sizeof(up), up, "/uevent");
      long fd = x_open(up, O_RDONLY | O_CLOEXEC);
      if (fd >= 0) {
        char buf[512];
        long r = x_read(fd, buf, (long)sizeof(buf) - 1);
        x_close(fd);
        if (r > 0) {
          buf[r] = 0;
          /* 找 PARTLABEL=<name> 或 PARTNAME=<name>（独立行） */
          for (int i = 0; buf[i] && !found; i++) {
            int is_ll = (buf[i] == 'P' && buf[i + 1] == 'A' && buf[i + 2] == 'R' &&
                         buf[i + 3] == 'T' && buf[i + 4] == 'L' && buf[i + 5] == 'A' &&
                         buf[i + 6] == 'B' && buf[i + 7] == 'E' && buf[i + 8] == 'L' &&
                         buf[i + 9] == '=');
            int is_pn = (buf[i] == 'P' && buf[i + 1] == 'A' && buf[i + 2] == 'R' &&
                         buf[i + 3] == 'T' && buf[i + 4] == 'N' && buf[i + 5] == 'A' &&
                         buf[i + 6] == 'M' && buf[i + 7] == 'E' && buf[i + 8] == '=');
            if (!is_ll && !is_pn) continue;
            const char *v = buf + i + (is_ll ? 10 : 9);
            /* 取值到行尾后容错匹配（大小写不敏感、容忍 N: 前缀） */
            char val[48];
            int k = 0;
            while (v[k] && v[k] != '\n' && v[k] != '\r' && k < 47) { val[k] = v[k]; k++; }
            val[k] = 0;
            if (fw_part_name_match(val, name)) {
              fw_path_cat(out, (int)cap, "/dev/block", nm);
              found = 1;
            }
          }
        }
      }
      off += de->reclen;
    }
    if (found) break;
  }
  sc6(SYS_close, dfd, 0, 0, 0, 0, 0);
  return found;
}

/* 挂载一个分区到 /mntfw，扫固件；成功返回找到的文件数 */
static int fw_try_partition(const char *name) {
  char src[128];
  if (!fw_part_path(name, src, (int)sizeof(src))) {
    dstr("[fwload] part "); dstr(name); dstr(" not found\n");
    return 0;
  }
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/mntfw", 0755, 0, 0, 0);
  /* 先试 ext4，再 vfat；只读 */
  long r = x_mount(src, "/mntfw", "ext4", 1 /*MS_RDONLY*/, 0);
  if (r != 0) r = x_mount(src, "/mntfw", "ext4", 1, "noload");
  if (r != 0) r = x_mount(src, "/mntfw", "vfat", 1, 0);
  if (r != 0) {
    dstr("[fwload] mount "); dstr(name); dstr(" r="); dnum(r); dstr("\n");
    return 0;
  }
  dstr("[fwload] mounted "); dstr(name); dstr(" -> "); dstr(src); dstr("\n");
  int n = 0;
  /* Priority paths first; do not start with "" because the 800-file cap could
   * be consumed by unrelated .mbn/.elf files before reaching WLAN firmware.
   * Targeted dirs keep the walk fast; "" is only a fallback if nothing matched. */
  /* WLAN 固件通常在 modem 分区的 image/wlan/qca_cld/ 下。原先把 "image"
   * 放在 "image/wlan" 之前，按字母序扫 image/ 时 200 文件上限在 secauth.*
   * 就用完，wlan 子树永远走不到 —— 真机报 MISSING athwlan.bin 的根因。
   * 现改为 QCA WLAN 目录绝对优先，并提高上限到 800。 */
  static const char *subs[] = {
    "image/wlan/qca_cld", "image/wlan", "wlan/qca_cld", "wlan",
    "firmware", "etc/firmware", "vendor/firmware",
    "firmware_mnt", "firmware_mnt/image",
    "image", "ipa", NULL
  };
  for (int i = 0; subs[i]; i++) fw_walk("/mntfw", subs[i], 0, &n);
  if (n == 0) fw_walk("/mntfw", "", 0, &n);
  dstr("[fwload] part "); dstr(name); dstr(" staged="); dnum(n); dstr("\n");
  sc6(39 /*SYS_umount2*/, (long)"/mntfw", 2 /*MNT_DETACH*/, 0, 0, 0, 0);
  return n;
}

/* 默认 WCNSS_qcom_cfg.ini（若分区里没有则补一份，保证 icnss 能起） */
static void fw_default_ini(void) {
  long fd = x_open("/lib/firmware/wlan/qca_cld/WCNSS_qcom_cfg.ini", O_RDONLY | O_CLOEXEC);
  if (fd >= 0) { x_close(fd); return; }
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/lib", 0755, 0, 0, 0);
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/lib/firmware", 0755, 0, 0, 0);
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/lib/firmware/wlan", 0755, 0, 0, 0);
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/lib/firmware/wlan/qca_cld", 0755, 0, 0, 0);
  static const char ini[] =
    "gEnablePowerSaveOffload=2\n"
    "gEnableDynamicSmps=1\n"
    "gEnableSAP=0\n"
    "gChannelBondingMode24GHz=1\n"
    "gChannelBondingMode5GHz=1\n"
    "gEnable11d=1\n"
    "gEnableDFSChnlScan=1\n"
    "gVhtChannelWidth=2\n"
    "gEnableTxBFeeSAP=0\n"
    "gARPConnOffload=1\n"
    "gEnableTDLS=1\n"
    "gEnableTDLSSupport=1\n"
    "gFirmwarePath=/lib/firmware/wlan\n"
    "gEnableSelfRecovery=1\n"
    "gMaxMediumTime=6000\n"
    "gEnableMacAddrSpoof=0\n"
    "gEnableTxPower=1\n"
    "gRoamPrefer5GHz=1\n";
  long out = x_open("/lib/firmware/wlan/qca_cld/WCNSS_qcom_cfg.ini",
                   O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC);
  if (out >= 0) {
    x_write(out, ini, (long)(sizeof(ini) - 1));
    sc1(P3_SYS_fsync, out);
    x_close(out);
    dstr("[fwload] wrote default WCNSS_qcom_cfg.ini\n");
  }
}

static void fw_msleep(int ms); /* 定义在下方驱动重绑段 */
/* 读小文本文件并去掉尾换行 */
static int fw_read_small(const char *path, char *buf, int cap) {
  if (cap <= 1) return -1;
  long fd = x_open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  long r = x_read(fd, buf, (long)(cap - 1));
  x_close(fd);
  if (r < 0) return (int)r;
  buf[r] = 0;
  while (r > 0 && (buf[r - 1] == '\n' || buf[r - 1] == '\r' || buf[r - 1] == ' ')) buf[--r] = 0;
  return (int)r;
}
/* 枚举 /sys/bus/msm_subsys/devices/subsysN 的 name/state，返回 modem 的 state 路径。
 * 真机 WCN3990 的 QMI wlan/fw 服务运行在 modem(MPSS) 上：modem 不起，icnss 永远
 * 等不到服务，wlan0 就不会出现（这就是「固件齐了仍无 wlan0」的关键）。 */
static int fw_modem_state_path(char *out, int cap) {
  long dfd = fw_open_dir("/sys/bus/msm_subsys/devices");
  if (dfd < 0) { dstr("[fwload] no /sys/bus/msm_subsys/devices\n"); return 0; }
  static char names[2048];
  static int logged = 0;
  int found = 0;
  for (;;) {
    long nr = sc6(SYS_getdents64, dfd, (long)names, (long)sizeof(names), 0, 0, 0);
    if (nr <= 0) break;
    long off = 0;
    while (off < nr) {
      struct fw_de64 *de = (struct fw_de64 *)(names + off);
      if (de->reclen < 20) break;
      const char *nm = de->name;
      if (nm[0] != '.') {
        char base[160], pn[192], ps[192], namev[32], statev[24];
        fw_path_cat(base, sizeof(base), "/sys/bus/msm_subsys/devices", nm);
        fw_path_cat(pn, sizeof(pn), base, "name");
        fw_path_cat(ps, sizeof(ps), base, "state");
        int ln = fw_read_small(pn, namev, sizeof(namev));
        int ls = fw_read_small(ps, statev, sizeof(statev));
        if (!logged && (ln >= 0 || ls >= 0)) {
          dstr("[fwload] subsys "); dstr(nm);
          dstr(" name="); dstr(ln >= 0 ? namev : "?");
          dstr(" state="); dstr(ls >= 0 ? statev : "?"); dstr("\n");
        }
        if (ln > 0 && fw_low_eq(namev, "modem")) {
          int k = 0;
          while (ps[k] && k < cap - 1) { out[k] = ps[k]; k++; }
          out[k] = 0;
          found = 1;
        }
      }
      off += de->reclen;
    }
    if (found) break;
  }
  if (!logged) logged = 1;
  sc6(SYS_close, dfd, 0, 0, 0, 0, 0);
  return found;
}
static int fw_state_online(const char *state_path) {
  char st[24];
  if (fw_read_small(state_path, st, (int)sizeof(st)) < 0) return 0;
  return st[0] == 'O' && st[1] == 'N'; /* ONLINE；OFFLINE/OFFLINING 是 O+F */
}
/* 打开 /dev/subsys_modem 的子进程：open 会阻塞在 PIL 固件加载上，成功后保持 fd
 * 打开（subsystem_get 引用计数）并长眠，不能退出。sysfs state 是只读的，
 * 往 state 写 ONLINE 不会触发启动。 */
static u8 fw_pil_stack[8192];
static char fw_pil_path[64];
static void fw_pil_open_keep(void) {
  long fd = sc6(SYS_openat, AT_FDCWD, (long)fw_pil_path, O_RDONLY, 0, 0, 0);
  (void)fd;
  for (;;) {
    struct { i64 s, n; } ts;
    ts.s = 5; ts.n = 0;
    sc6(101 /*SYS_nanosleep*/, (long)&ts, 0, 0, 0, 0, 0);
  }
}
static long fw_pil_spawn(const char *path) {
  int i = 0;
  for (; path[i] && i < 60; i++) fw_pil_path[i] = path[i];
  fw_pil_path[i] = 0;
  unsigned long sp = (unsigned long)(fw_pil_stack + sizeof(fw_pil_stack));
  sp &= ~15UL;
  register long x0 __asm__("x0") = 17; /* SIGCHLD */
  register long x1 __asm__("x1") = (long)sp;
  register long x2 __asm__("x2") = (long)fw_pil_open_keep;
  register long x8 __asm__("x8") = 220; /* SYS_clone */
  __asm__ __volatile__(
      "svc #0\n"
      "cbnz x0, 1f\n"
      "blr x2\n"
      "mov x8, #93\n"
      "mov x0, #0\n"
      "svc #0\n"
      "1:\n"
      : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory", "cc");
  return x0;
}
/* 把 /dev 下与 subsys/at_/smd/glink 相关的节点名打出来（诊断 /dev/subsys_modem 是否存在） */
static void fw_list_dev_subsys(void) {
  long dfd = fw_open_dir("/dev");
  if (dfd < 0) { dstr("[fwload] cannot open /dev\n"); return; }
  static char names[2048];
  int shown = 0;
  for (;;) {
    long nr = sc6(SYS_getdents64, dfd, (long)names, (long)sizeof(names), 0, 0, 0);
    if (nr <= 0) break;
    long off = 0;
    while (off < nr) {
      struct fw_de64 *de = (struct fw_de64 *)(names + off);
      if (de->reclen < 20) break;
      const char *nm = de->name;
      if (nm[0] != '.') {
        int hit = 0;
        for (const char *p = nm; *p; p++) {
          if (p[0] == 's' && p[1] == 'u' && p[2] == 'b' && p[3] == 's' && p[4] == 'y' && p[5] == 's') hit = 1;
          if (p[0] == 'a' && p[1] == 't' && p[2] == '_') hit = 1;
          if (p[0] == 'g' && p[1] == 'l' && p[2] == 'i' && p[3] == 'n' && p[4] == 'k') hit = 1;
        }
        if (hit && shown < 24) {
          dstr("[fwload] dev/"); dstr(nm); dstr("\n");
          shown++;
        }
      }
      off += de->reclen;
    }
    if (shown >= 24) break;
  }
  sc6(SYS_close, dfd, 0, 0, 0, 0, 0);
  if (!shown) dstr("[fwload] no subsys/at/glink nodes in /dev\n");
}
/* ---- PIL 拉起 modem 的两道安全闸 --------------------------------------
 * 真机事故：上一版在**开机**就自动 open /dev/subsys_modem 触发 PIL。日志显示
 * /lib/firmware 里 mba.mbn 缺失，PIL 加载失败会走子系统重启（SSR），在 polaris
 * 上表现为「开机后什么都不碰，系统自己崩溃重启」。所以：
 *   1) 固件不齐（mba.mbn / modem.mdt 缺任一）→ 绝不碰 /dev/subsys_modem；
 *   2) 开机路径一律不拉 modem，只有用户明确点 Wi-Fi 扫描 / 蜂窝拨号才允许；
 *   3) 每次开机最多尝试一次，避免反复触发 SSR。 */
static int g_fw_modem_kicked = 0;
static int fw_modem_fw_ready(void) {
  static const char *need[] = { "/lib/firmware/mba.mbn", "/lib/firmware/modem.mdt", 0 };
  int ok = 1;
  for (int i = 0; need[i]; i++) {
    if (!fw_exists(need[i])) {
      dstr("[fwload] PIL firmware MISSING "); dstr(need[i]); dstr("\n");
      ok = 0;
    }
  }
  return ok;
}
static int fw_boot_modem(int budget_ms) {
  char sp[192];
  if (!fw_modem_state_path(sp, (int)sizeof(sp))) {
    dstr("[fwload] modem subsys not found\n");
    return -1;
  }
  if (fw_state_online(sp)) {
    dstr("[fwload] modem already ONLINE\n");
    return 0;
  }
  if (g_fw_modem_kicked) {
    dstr("[fwload] modem kick already attempted this boot, skip\n");
    return -1;
  }
  if (!fw_modem_fw_ready()) {
    dstr("[fwload] skip modem boot: PIL firmware incomplete (SSR risk)\n");
    return -1;
  }
  const char *dev = "/dev/subsys_modem";
  if (!fw_exists(dev)) {
    dstr("[fwload] MISSING /dev/subsys_modem\n");
    fw_list_dev_subsys();
    return -1;
  }
  g_fw_modem_kicked = 1;
  long pid = fw_pil_spawn(dev);
  dstr("[fwload] open /dev/subsys_modem pid="); dnum(pid); dstr("\n");
  int steps = budget_ms / 200;
  if (steps < 1) steps = 1;
  for (int t = 0; t < steps; t++) {
    if (fw_state_online(sp)) {
      dstr("[fwload] modem ONLINE after "); dnum((long)(t * 200)); dstr("ms\n");
      return 0;
    }
    fw_msleep(200);
  }
  char st[24];
  dstr("[fwload] modem NOT online after "); dnum(budget_ms); dstr("ms state=");
  if (fw_read_small(sp, st, (int)sizeof(st)) >= 0) dstr(st); else dstr("?");
  dstr("\n");
  return -1;
}
/* 把内核日志里与 WLAN/icnss/PIL 相关的行摘一段进 wem 日志（/dev/kmsg 只读不消费） */
static int fw_kmsg_match(const char *s) {
  static const char *ks[] = {
    "icnss", "wlan", "wlfw", "qca", "cld", "cnss", "subsys", "pil",
    "modem", "firmware", "glink", "qmi", 0
  };
  for (int i = 0; ks[i]; i++) {
    const char *h = ks[i];
    for (const char *p = s; *p; p++) {
      const char *a = p, *b = h;
      while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) break;
        a++; b++;
      }
      if (!*b) return 1;
    }
  }
  return 0;
}
static void fw_puts_n(const char *s, int n) {
  char t[2]; t[1] = 0;
  for (int i = 0; i < n; i++) { t[0] = s[i]; dstr(t); }
}
static void fw_kmsg_dump(int maxbytes) {
  long fd = x_open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
  if (fd < 0) {
    dstr("[kmsg] open /dev/kmsg r="); dnum(fd); dstr("\n");
    return;
  }
  int used = 0, total = 0, shown = 0;
  char rec[1024];
  for (int i = 0; i < 4000; i++) {
    long r = x_read(fd, rec, (long)sizeof(rec) - 1);
    if (r <= 0) break;
    total++;
    if (r > (long)sizeof(rec) - 1) r = (long)sizeof(rec) - 1;
    rec[r] = 0;
    const char *msg = rec;
    for (int k = 0; rec[k]; k++) if (rec[k] == ';') { msg = rec + k + 1; break; }
    if (!fw_kmsg_match(msg)) continue;
    int mlen = 0; while (msg[mlen] && msg[mlen] != '\n') mlen++;
    if (mlen > 240) mlen = 240;
    if (used + mlen + 8 > maxbytes && shown > 0) break;
    dstr("[kmsg] "); fw_puts_n(msg, mlen); dstr("\n");
    used += mlen + 8; shown++;
  }
  x_close(fd);
  dstr("[kmsg] scanned="); dnum(total); dstr(" shown="); dnum(shown);
  dstr(" bytes="); dnum(used); dstr("\n");
}

/* ---- 驱动重绑：固件必须在驱动 probe 之前就位，否则 probe 失败不再重试 ---- */
static void fw_wstr(const char *p, const char *s) {
  long fd = x_open(p, O_WRONLY | O_CLOEXEC);
  if (fd < 0) return;
  int n = 0;
  while (s[n]) n++;
  x_write(fd, s, n);
  x_close(fd);
}
static void fw_msleep(int ms) {
  struct { i64 s, n; } ts;
  ts.s = ms / 1000;
  ts.n = (i64)(ms % 1000) * 1000000LL;
  sc6(101 /*SYS_nanosleep*/, (long)&ts, 0, 0, 0, 0, 0);
}
static int fw_wlan_present(void) {
  return fw_exists("/sys/class/net/wlan0/flags");
}
/* 解绑再绑定驱动目录下的所有设备（如 18800000.icnss），触发重新 probe 并加载刚拷好的固件 */
static void fw_rebind_one(const char *drvdir) {
  char unb[192], bnd[192];
  fw_path_cat(unb, sizeof(unb), drvdir, "/unbind");
  fw_path_cat(bnd, sizeof(bnd), drvdir, "/bind");
  long dfd = fw_open_dir(drvdir);
  if (dfd < 0) return;
  static char names[1024];
  for (;;) {
    long nr = sc6(SYS_getdents64, dfd, (long)names, (long)sizeof(names), 0, 0, 0);
    if (nr <= 0) break;
    long off = 0;
    while (off < nr) {
      struct fw_de64 *de = (struct fw_de64 *)(names + off);
      if (de->reclen < 20) break;
      const char *nm = de->name;
      int skip = (nm[0] == '.') ? 1 : 0;
      if (!skip) {
        /* 跳过 bind/unbind/module/uevent 链接 */
        const char *sp[] = { "bind", "unbind", "module", "uevent", 0 };
        for (int k = 0; sp[k]; k++) {
          int same = 1;
          for (int c = 0; sp[k][c] || nm[c]; c++) {
            if (sp[k][c] != nm[c]) { same = 0; break; }
          }
          if (same) skip = 1;
        }
      }
      if (!skip) {
        fw_wstr(unb, nm);
        fw_msleep(150);
        fw_wstr(bnd, nm);
        dstr("[fwload] rebind "); dstr(nm); dstr("\n");
      }
      off += de->reclen;
    }
  }
  x_close(dfd);
}
/* 扫 platform 总线上的 wlan 节点（18800000.icnss 等），无论是否已绑驱动，
 * 都尝试 unbind/bind 或首次 bind —— probe 失败的设备不在驱动目录里，只扫
 * 驱动目录会漏掉它们，这是「拷了固件仍起不来」的根因之一。 */
static void fw_bind_platform_devices(void) {
  static const char *drvs[] = {
    "/sys/bus/platform/drivers/icnss",
    "/sys/bus/platform/drivers/qca_cld",
    "/sys/bus/platform/drivers/cld",
    "/sys/bus/platform/drivers/wcnss",
    "/sys/bus/platform/drivers/pronto",
    0
  };
  long dfd = fw_open_dir("/sys/bus/platform/devices");
  if (dfd < 0) return;
  static char names[2048];
  for (;;) {
    long nr = sc6(SYS_getdents64, dfd, (long)names, (long)sizeof(names), 0, 0, 0);
    if (nr <= 0) break;
    long off = 0;
    while (off < nr) {
      struct fw_de64 *de = (struct fw_de64 *)(names + off);
      if (de->reclen < 20) break;
      const char *nm = de->name;
      /* 只关心 wlan 相关节点 */
      int hit = 0;
      for (const char *p = nm; *p; p++) {
        if ((p[0] == 'i' && p[1] == 'c' && p[2] == 'n' && p[3] == 's' && p[4] == 's') ||
            (p[0] == 'w' && p[1] == 'c' && p[2] == 'n' && p[3] == 's' && p[4] == 's') ||
            (p[0] == 'p' && p[1] == 'r' && p[2] == 'o' && p[3] == 'n' && p[4] == 't' && p[5] == 'o') ||
            (p[0] == 'q' && p[1] == 'c' && p[2] == 'a' && p[3] == '_' && p[4] == 'c') ||
            (p[0] == '1' && p[1] == '8' && p[2] == '8' && p[3] == '0')) { hit = 1; break; }
      }
      if (hit && nm[0] != '.') {
        for (int i = 0; drvs[i]; i++) {
          char unb[192], bnd[192];
          fw_path_cat(unb, sizeof(unb), drvs[i], "/unbind");
          fw_path_cat(bnd, sizeof(bnd), drvs[i], "/bind");
          fw_wstr(unb, nm); /* 未绑定时失败，忽略 */
          fw_msleep(120);
          fw_wstr(bnd, nm);
        }
        dstr("[fwload] bind dev "); dstr(nm); dstr("\n");
      }
      off += de->reclen;
    }
  }
  x_close(dfd);
}
/* 中止仍在等用户态 helper 的 request_firmware（CONFIG_FW_LOADER_USER_HELPER_FALLBACK：
 * 开机 probe 时 /lib/firmware 还空，内核会空等 60s 超时）。拷完固件后先把 timeout
 * 调到 1 秒让悬挂请求失败，再 unbind/bind，才能重新走「直接读 /lib/firmware」路径。 */
static void fw_flush_pending_fw(void) {
  fw_wstr("/sys/class/firmware/timeout", "1");
  dstr("[fwload] firmware timeout -> 1s\n");
}

static void fw_rebind_wifi(int allow_modem) {
  if (fw_wlan_present()) {
    dstr("[fwload] wlan0 already present\n");
    return;
  }
  fw_flush_pending_fw();
  /* 0) 拉起 modem（MPSS）：WCN3990 的 QMI wlan/fw 服务在 modem 上，modem 不在线时
   *    icnss 拿不到服务，重绑多少次都不会有 wlan0。
   *    但**开机绝不自动拉**（PIL 失败会触发 SSR → 空闲崩溃重启），只有用户明确
   *    点 Wi-Fi 扫描时才允许，且 fw_boot_modem 内部还要过「固件齐备 + 一次」两道闸。 */
  if (allow_modem) {
    fw_boot_modem(7000);
  } else {
    dstr("[fwload] boot path: skip modem boot (only on explicit user action)\n");
  }
  /* 1) 等 icnss 收到 WLFW 服务后自动走完 FW ready -> qcacld probe（固件下载+初始化
   *    可能要 10 秒左右，这里给 12 秒） */
  for (int t = 0; t < 48; t++) {
    if (fw_wlan_present()) {
      dstr("[fwload] wlan0 up after modem boot\n");
      return;
    }
    fw_msleep(250);
  }
  static const char *drvs[] = {
    "/sys/bus/platform/drivers/icnss",
    "/sys/bus/platform/drivers/qca_cld",
    "/sys/bus/platform/drivers/cld",
    "/sys/bus/platform/drivers/wcnss",
    "/sys/bus/platform/drivers/pronto",
    0
  };
  for (int i = 0; drvs[i]; i++) fw_rebind_one(drvs[i]);
  fw_bind_platform_devices();
  /* 等 wlan0 出现（驱动重新 probe + 固件加载），最多 6 秒 */
  for (int t = 0; t < 24; t++) {
    if (fw_wlan_present()) {
      dstr("[fwload] wlan0 up after rebind\n");
      return;
    }
    fw_msleep(250);
  }
  /* 第二轮：等 helper 彻底超时后再绑一次 */
  dstr("[fwload] retry bind after flush\n");
  fw_flush_pending_fw();
  fw_msleep(800);
  for (int i = 0; drvs[i]; i++) fw_rebind_one(drvs[i]);
  fw_bind_platform_devices();
  for (int t = 0; t < 16; t++) {
    if (fw_wlan_present()) {
      dstr("[fwload] wlan0 up after retry\n");
      return;
    }
    fw_msleep(250);
  }
  dstr("[fwload] wlan0 still missing after rebind\n");
  /* 诊断：关键固件是否落盘（WCN3990 走 wlanmdsp/bdwlan + icnss；athwlan 旧名保留） */
  static const char *chk[] = {
    "/lib/firmware/wlanmdsp.mbn",
    "/lib/firmware/bdwlan.bin",
    "/lib/firmware/modem.mdt",
    "/lib/firmware/mba.mbn",
    "/lib/firmware/wlan/qca_cld/WCNSS_qcom_cfg.ini",
    "/lib/firmware/wlan/qca_cld/wlan_mac.bin",
    "/lib/firmware/athwlan.bin",
    0
  };
  for (int i = 0; chk[i]; i++) {
    dstr(fw_exists(chk[i]) ? "[fwload] have " : "[fwload] MISSING ");
    dstr(chk[i]); dstr("\n");
  }
  fw_kmsg_dump(2400);
}


static int fw_stage_all(void) {
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/lib", 0755, 0, 0, 0);
  sc6(SYS_mkdirat, AT_FDCWD, (long)"/lib/firmware", 0755, 0, 0, 0);
  int total = 0;
  /* Case-insensitive matching means listing modem+MODEM would mount the same
   * partition twice, copy duplicates and hit the per-partition cap before
   * reaching modem.mdt / WLAN firmware. Keep one name per partition. */
  static const char *parts[] = {
    "modem", "firmware", "system", "vendor", "bluetooth", "dsp", NULL
  };
  for (int i = 0; parts[i]; i++) total += fw_try_partition(parts[i]);
  fw_default_ini();
  dstr("[fwload] total staged "); dnum(total); dstr(" files\n");
  fw_rebind_wifi(0); /* 开机不拉 modem */
  return total;
}
#endif /* WEM_HOST_BUILD */

#endif /* P3_FWLOAD_H */
