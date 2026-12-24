/* wemAOS P3 · WEMFS：wemAOS 自用极简日志式块设备文件系统
 * 直接读写原始块设备（userdata 分区），不依赖内核文件系统驱动。
 *
 * 磁盘布局（逻辑块 4096 字节）：
 *   block 0/1   : 超级块 A/B（取 gen 较大的有效副本）
 *   block 2..5  : 目录表 256 项 × 64 字节（4 块）
 *   block 6..   : 数据区，顺序分配（覆盖写不回收旧块，空间足够大）
 * 目录项：name[32] | start(u32) | size(u32) | used(u32) | pad[4]
 * 文件名最长 31 字节（[A-Za-z0-9._-]）；单文件上限 128KB；最多 256 个文件。
 * 命名约定：s.<id>.wpy=系统应用  u.<id>.wpy=用户应用  d.<id>.<name>=应用数据
 *           cfg.txt=系统设置  wem.log=日志快照
 */
#ifdef P3_HOST
#include <unistd.h>
static long wf_rd(int fd, void *b, long n, long off) { return (long)pread(fd, b, (size_t)n, (off_t)off); }
static long wf_wr(int fd, const void *b, long n, long off) { return (long)pwrite(fd, b, (size_t)n, (off_t)off); }
static long wf_sync(int fd) { return (long)fsync(fd); }
#else
#ifndef SYS_pwrite64
#define SYS_pwrite64 68
#endif
static long wf_rd(int fd, void *b, long n, long off) { return sc4(SYS_pread64, fd, (long)b, n, off); }
static long wf_wr(int fd, const void *b, long n, long off) { return sc4(SYS_pwrite64, fd, (long)b, n, off); }
static long wf_sync(int fd) { return sc1(SYS_fsync, fd); }
#endif

#define WEMFS_BS 4096u
#define WEMFS_MAGIC 0x53464557u /* "WEFS" 小端 */
#define WEMFS_VER 1u
#define WEMFS_DIR_START 2u
#define WEMFS_DIR_BLOCKS 4u
#define WEMFS_DATA_START 6u
#define WEMFS_MAX_FILES 256
#define WEMFS_MAX_FILE (128u * 1024u)
#define WEMFS_ENT_SIZE 64

typedef struct {
  char name[32];
  u32 start;
  u32 size;
  u8 used;
} wemfs_ent;

typedef struct {
  int fd;
  int ready;
  int fresh;
  u64 dev_bytes;
  u32 total_blocks;
  u32 next_free;
  u32 gen;
  u32 nfiles;
  u32 used_blocks;
  char err[96];
} wemfs;

static u32 wf_get32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static void wf_put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static int wf_io_ok(long r, long n) { return r == n; }

static int wf_write_full(wemfs *fs, u64 off, const void *buf, u32 len) {
  const u8 *p = (const u8 *)buf;
  u32 done = 0;
  while (done < len) {
    long r = wf_wr(fs->fd, p + done, (long)(len - done), (long)(off + done));
    if (r <= 0) return 0;
    done += (u32)r;
  }
  return 1;
}
static int wf_read_full(wemfs *fs, u64 off, void *buf, u32 len) {
  u8 *p = (u8 *)buf;
  u32 done = 0;
  while (done < len) {
    long r = wf_rd(fs->fd, p + done, (long)(len - done), (long)(off + done));
    if (r <= 0) return 0;
    done += (u32)r;
  }
  return 1;
}

static int wf_name_ok(const char *name, int *outlen) {
  int n = 0;
  if (!name || !name[0]) return 0;
  while (name[n]) {
    char c = name[n];
    int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
             c == '.' || c == '_' || c == '-';
    if (!ok) return 0;
    n++;
    if (n >= 32) return 0;
  }
  if (outlen) *outlen = n;
  return 1;
}

static int wf_name_eq(const char *a, const char *b) {
  int i = 0;
  while (a[i] && b[i]) { if (a[i] != b[i]) return 0; i++; }
  return a[i] == b[i];
}
static void wf_name_cpy(char *dst, const char *src) {
  int i = 0;
  while (src[i] && i < 31) { dst[i] = src[i]; i++; }
  while (i < 32) dst[i++] = 0;
}

static void wf_set_err(wemfs *fs, const char *msg) {
  int i = 0;
  while (msg[i] && i < (int)sizeof(fs->err) - 1) { fs->err[i] = msg[i]; i++; }
  fs->err[i] = 0;
}

/* 从磁盘目录区读入内存（fs->dir 直接放在 wemfs 结构体后面? 这里用静态表节省结构体大小） */
static wemfs_ent g_wfs_dir[WEMFS_MAX_FILES];

static void wf_encode_super(u8 *blk, wemfs *fs, u32 gen) {
  for (u32 i = 0; i < WEMFS_BS; i++) blk[i] = 0;
  wf_put32(blk + 0, WEMFS_MAGIC);
  wf_put32(blk + 4, WEMFS_VER);
  wf_put32(blk + 8, fs->total_blocks);
  wf_put32(blk + 12, fs->next_free);
  wf_put32(blk + 16, gen);
  wf_put32(blk + 20, WEMFS_MAX_FILES);
  wf_put32(blk + 24, WEMFS_DATA_START);
  wf_put32(blk + 28, fs->nfiles);
  wf_put32(blk + 32, fs->used_blocks);
}

static int wf_write_super(wemfs *fs) {
  u8 blk[WEMFS_BS];
  u32 gen = fs->gen + 1;
  int slot = (int)(gen & 1u);
  wf_encode_super(blk, fs, gen);
  if (!wf_write_full(fs, (u64)slot * WEMFS_BS, blk, WEMFS_BS)) return 0;
  if (wf_sync(fs->fd) < 0) return 0;
  fs->gen = gen;
  return 1;
}

static int wf_write_dir(wemfs *fs) {
  u8 blk[WEMFS_BS];
  for (u32 b = 0; b < WEMFS_DIR_BLOCKS; b++) {
    for (u32 i = 0; i < WEMFS_BS; i++) blk[i] = 0;
    for (u32 k = 0; k < 64; k++) {
      u32 idx = b * 64 + k;
      if (idx >= WEMFS_MAX_FILES) break;
      wemfs_ent *e = &g_wfs_dir[idx];
      if (!e->used) continue;
      u8 *p = blk + k * WEMFS_ENT_SIZE;
      for (int j = 0; j < 32; j++) p[j] = (u8)e->name[j];
      wf_put32(p + 32, e->start);
      wf_put32(p + 36, e->size);
      wf_put32(p + 40, 1);
    }
    u64 off = (u64)(WEMFS_DIR_START + b) * WEMFS_BS;
    if (!wf_write_full(fs, off, blk, WEMFS_BS)) return 0;
  }
  return 1;
}

static int wf_load_dir(wemfs *fs) {
  u8 blk[WEMFS_BS];
  for (int i = 0; i < WEMFS_MAX_FILES; i++) {
    for (int j = 0; j < 32; j++) g_wfs_dir[i].name[j] = 0;
    g_wfs_dir[i].used = 0; g_wfs_dir[i].start = 0; g_wfs_dir[i].size = 0;
  }
  fs->nfiles = 0;
  for (u32 b = 0; b < WEMFS_DIR_BLOCKS; b++) {
    u64 off = (u64)(WEMFS_DIR_START + b) * WEMFS_BS;
    if (!wf_read_full(fs, off, blk, WEMFS_BS)) return 0;
    for (u32 k = 0; k < 64; k++) {
      u32 idx = b * 64 + k;
      u8 *p = blk + k * WEMFS_ENT_SIZE;
      u32 used = wf_get32(p + 40);
      if (!used) continue;
      u32 start = wf_get32(p + 32), size = wf_get32(p + 36);
      if (!wf_name_ok((const char *)p, 0)) continue;
      if (size > WEMFS_MAX_FILE || start < WEMFS_DATA_START || start > fs->next_free) continue;
      u32 nb = (size + WEMFS_BS - 1) / WEMFS_BS;
      if (start + nb > fs->total_blocks) continue;
      memcpy(g_wfs_dir[idx].name, p, 32);
      g_wfs_dir[idx].name[31] = 0;
      g_wfs_dir[idx].start = start;
      g_wfs_dir[idx].size = size;
      g_wfs_dir[idx].used = 1;
      fs->nfiles++;
    }
  }
  return 1;
}

static int wf_format(wemfs *fs) {
  u8 z[WEMFS_BS];
  for (u32 i = 0; i < WEMFS_BS; i++) z[i] = 0;
  for (u32 b = 0; b < WEMFS_DIR_BLOCKS; b++) {
    if (!wf_write_full(fs, (u64)(WEMFS_DIR_START + b) * WEMFS_BS, z, WEMFS_BS)) return 0;
  }
  for (int i = 0; i < WEMFS_MAX_FILES; i++) { g_wfs_dir[i].used = 0; g_wfs_dir[i].name[0] = 0; }
  fs->nfiles = 0;
  fs->next_free = WEMFS_DATA_START;
  fs->used_blocks = 0;
  fs->gen = 0;
  if (!wf_write_super(fs)) return 0;
  if (!wf_write_super(fs)) return 0;
  if (wf_sync(fs->fd) < 0) return 0;
  fs->fresh = 1;
  return 1;
}

/* 打开块设备/镜像并挂载（无效则格式化）
 * 返回：1=成功（fs->fresh 表示刚格式化），0=失败（fs->err）
 */
static int wemfs_open(wemfs *fs, int fd, u64 dev_bytes, char *why, int whycap) {
  fs->fd = fd;
  fs->ready = 0;
  fs->fresh = 0;
  fs->dev_bytes = dev_bytes;
  fs->err[0] = 0;
  fs->total_blocks = (u32)(dev_bytes / WEMFS_BS);
  if (fs->total_blocks < WEMFS_DATA_START + 64) {
    wf_set_err(fs, "设备容量太小");
    goto fail;
  }
  /* 读两个超级块，挑 gen 较大的有效副本 */
  u8 blk[WEMFS_BS];
  u32 best_gen = 0;
  int have = 0;
  u32 best_total = 0, best_next = 0, best_gen_v = 0, best_used = 0;
  for (int slot = 0; slot < 2; slot++) {
    if (!wf_read_full(fs, (u64)slot * WEMFS_BS, blk, WEMFS_BS)) continue;
    if (wf_get32(blk) != WEMFS_MAGIC) continue;
    if (wf_get32(blk + 4) != WEMFS_VER) continue;
    u32 total = wf_get32(blk + 8);
    u32 next = wf_get32(blk + 12);
    u32 gen = wf_get32(blk + 16);
    u32 used = wf_get32(blk + 32);
    if (total != fs->total_blocks) continue;
    if (next < WEMFS_DATA_START || next > total) continue;
    if (!have || gen > best_gen) {
      have = 1; best_gen = gen; best_total = total; best_next = next; best_gen_v = gen; best_used = used;
    }
  }
  if (!have) {
#ifdef P3_FS_RO
    wf_set_err(fs, "未发现 WEMFS 超级块（只读阶段不格式化）");
    goto fail;
#else
    if (!wf_format(fs)) { wf_set_err(fs, "格式化失败"); goto fail; }
    fs->ready = 1;
    return 1;
#endif
  }
  fs->total_blocks = best_total;
  fs->next_free = best_next;
  fs->gen = best_gen_v;
  fs->used_blocks = best_used;
  if (!wf_load_dir(fs)) { wf_set_err(fs, "读取目录失败"); goto fail; }
  fs->ready = 1;
  fs->fresh = 0;
  return 1;
fail:
  if (why && whycap > 0) {
    int i = 0;
    while (fs->err[i] && i < whycap - 1) { why[i] = fs->err[i]; i++; }
    why[i] = 0;
  }
  return 0;
}

static int wemfs_find(wemfs *fs, const char *name) {
  (void)fs;
  for (int i = 0; i < WEMFS_MAX_FILES; i++) {
    if (g_wfs_dir[i].used && wf_name_eq(g_wfs_dir[i].name, name)) return i;
  }
  return -1;
}

static int wemfs_exists(wemfs *fs, const char *name, u32 *out_size) {
  int idx = wemfs_find(fs, name);
  if (idx < 0) return 0;
  if (out_size) *out_size = g_wfs_dir[idx].size;
  return 1;
}

typedef struct { char name[32]; u32 size; } wemfs_info;

static int wemfs_list(wemfs *fs, wemfs_info *out, int max) {
  (void)fs;
  int n = 0;
  for (int i = 0; i < WEMFS_MAX_FILES && n < max; i++) {
    if (!g_wfs_dir[i].used) continue;
    for (int j = 0; j < 32; j++) out[n].name[j] = g_wfs_dir[i].name[j];
    out[n].name[31] = 0;
    out[n].size = g_wfs_dir[i].size;
    n++;
  }
  return n;
}

/* 读文件：返回字节数；失败返回 -1（缓冲区不足返回 -2） */
static int wemfs_read(wemfs *fs, const char *name, char *buf, u32 cap, u32 *out_len) {
  int idx = wemfs_find(fs, name);
  if (idx < 0) return -1;
  u32 size = g_wfs_dir[idx].size;
  if (size + 1 > cap) return -2;
  u32 start = g_wfs_dir[idx].start;
  if (size) {
    if (!wf_read_full(fs, (u64)start * WEMFS_BS, buf, size)) return -1;
  }
  buf[size] = 0;
  if (out_len) *out_len = size;
  return (int)size;
}

/* 写文件（新建或覆盖；覆盖时旧块泄漏不回收，容量足够） */
static int wemfs_write(wemfs *fs, const char *name, const char *data, u32 len) {
  if (!fs->ready) { wf_set_err(fs, "文件系统未就绪"); return 0; }
  if (!wf_name_ok(name, 0)) { wf_set_err(fs, "文件名非法"); return 0; }
  if (len > WEMFS_MAX_FILE) { wf_set_err(fs, "文件过大"); return 0; }
  int idx = wemfs_find(fs, name);
  if (idx < 0) {
    for (int i = 0; i < WEMFS_MAX_FILES; i++) if (!g_wfs_dir[i].used) { idx = i; break; }
    if (idx < 0) { wf_set_err(fs, "文件表已满"); return 0; }
  }
  u32 nb = (len + WEMFS_BS - 1) / WEMFS_BS;
  if (fs->next_free + nb > fs->total_blocks) { wf_set_err(fs, "存储空间不足"); return 0; }
  u32 start = fs->next_free;
  /* 写数据块 */
  u8 blk[WEMFS_BS];
  for (u32 b = 0; b < nb; b++) {
    u32 off = b * WEMFS_BS;
    u32 chunk = len - off > WEMFS_BS ? WEMFS_BS : len - off;
    for (u32 i = 0; i < WEMFS_BS; i++) blk[i] = i < chunk ? (u8)data[off + i] : 0;
    if (!wf_write_full(fs, (u64)(start + b) * WEMFS_BS, blk, WEMFS_BS)) { wf_set_err(fs, "写数据失败"); return 0; }
  }
  if (wf_sync(fs->fd) < 0) { wf_set_err(fs, "同步数据失败"); return 0; }
  /* 先推进超级块（只泄漏块，不会丢数据），再写目录 */
  fs->next_free += nb;
  fs->used_blocks += nb;
  int was_used = g_wfs_dir[idx].used;
  for (int j = 0; j < 32; j++) g_wfs_dir[idx].name[j] = 0;
  wf_name_cpy(g_wfs_dir[idx].name, name);
  g_wfs_dir[idx].start = start;
  g_wfs_dir[idx].size = len;
  g_wfs_dir[idx].used = 1;
  if (!was_used) fs->nfiles++;
  if (!wf_write_super(fs)) { wf_set_err(fs, "写超级块失败"); return 0; }
  if (!wf_write_dir(fs)) { wf_set_err(fs, "写目录失败"); return 0; }
  if (wf_sync(fs->fd) < 0) { wf_set_err(fs, "同步目录失败"); return 0; }
  return 1;
}

static int wemfs_delete(wemfs *fs, const char *name) {
  if (!fs->ready) return 0;
  if (wf_name_eq(name, "s.home.wpy")) { wf_set_err(fs, "启动器不可删除"); return 0; }
  int idx = wemfs_find(fs, name);
  if (idx < 0) { wf_set_err(fs, "文件不存在"); return 0; }
  g_wfs_dir[idx].used = 0;
  g_wfs_dir[idx].name[0] = 0;
  if (fs->nfiles > 0) fs->nfiles--;
  if (!wf_write_super(fs)) return 0;
  if (!wf_write_dir(fs)) return 0;
  if (wf_sync(fs->fd) < 0) return 0;
  return 1;
}

/* 字面量恒等写入：内容一致则不改写，避免反复启动泄漏块 */
static int wemfs_seed(wemfs *fs, const char *name, const char *data, u32 len) {
  static u8 cmp[WEMFS_MAX_FILE];
  if (!fs->ready) return 0;
  int idx = wemfs_find(fs, name);
  if (idx >= 0 && g_wfs_dir[idx].size == len && len <= WEMFS_MAX_FILE) {
    if (len == 0) return 1;
    if (wf_read_full(fs, (u64)g_wfs_dir[idx].start * WEMFS_BS, cmp, len)) {
      u32 i = 0;
      while (i < len && cmp[i] == (u8)data[i]) i++;
      if (i == len) return 1;
    }
  }
  return wemfs_write(fs, name, data, len);
}
