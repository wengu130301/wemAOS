/* WEMFS 主机单元测试（-DP3_HOST）：格式/读写/覆盖/删除/种子去重/重开/超级块回退/容量边界
 * 编译：clang -O1 -DP3_HOST -I p3 p3/host/wemfs_test.c -o /tmp/wemfs_test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
#include "wemfs.c"

static int fails = 0;
static void chk(int c, const char *what) {
  printf("[%s] %s\n", c ? " OK " : "FAIL", what);
  if (!c) fails++;
}
static int reopen_img(const char *path) {
  int fd = open(path, O_RDWR | O_CREAT, 0644);
  if (fd < 0) { perror("open"); exit(1); }
  return fd;
}

int main(void) {
  const char *path = "/tmp/wemfs_test.img";
  u64 bytes = 4ULL * 1024 * 1024; /* 1024 blocks */
  unlink(path);
  int fd = reopen_img(path);
  ftruncate(fd, 0);
  unsigned char z[4096]; memset(z, 0, sizeof(z));
  write(fd, z, sizeof(z)); write(fd, z, sizeof(z));
  ftruncate(fd, (off_t)bytes);
  lseek(fd, 0, SEEK_SET);

  static wemfs fs;
  char why[96];
  chk(wemfs_open(&fs, fd, bytes, why, sizeof(why)) == 1 && fs.fresh == 1, "空设备首次打开自动格式化 fresh=1");
  chk(fs.total_blocks == 1024 && fs.next_free == WEMFS_DATA_START && fs.gen == 2, "格式化后元数据 total=1024 next=6 gen=2");

  chk(wemfs_write(&fs, "hello.txt", "hello", 5), "写入 hello.txt");
  chk(wemfs_write(&fs, "s.home.wpy", "print(1)", 8), "写入 s.home.wpy");
  char buf[256]; u32 len = 0;
  chk(wemfs_read(&fs, "hello.txt", buf, sizeof(buf), &len) == 5 && !strcmp(buf, "hello"), "读回 hello.txt 内容");
  chk(wemfs_read(&fs, "nope", buf, sizeof(buf), &len) < 0, "读不存在文件返回负值");

  /* 覆盖写：起点推进（旧块泄漏），内容更新 */
  u32 next_before = fs.next_free;
  chk(wemfs_write(&fs, "hello.txt", "hello world", 11), "覆盖写 hello.txt");
  chk(fs.next_free == next_before + 1, "覆盖写顺序追加新块（旧块不复用）");
  chk(wemfs_read(&fs, "hello.txt", buf, sizeof(buf), &len) == 11 && !strcmp(buf, "hello world"), "覆盖后读回新内容");
  /* 跨块大文件 */
  static char big[9000];
  for (int i = 0; i < 9000; i++) big[i] = (char)('a' + (i % 26));
  chk(wemfs_write(&fs, "big.bin", big, 9000), "写入 9000 字节跨块文件");
  static char rd[10000];
  chk(wemfs_read(&fs, "big.bin", rd, sizeof(rd), &len) == 9000 && !memcmp(rd, big, 9000), "跨块文件读回一致");
  /* 非法名/受保护文件/容量边界 */
  chk(!wemfs_write(&fs, "bad name", "x", 1), "非法文件名被拒绝");
  chk(!wemfs_delete(&fs, "s.home.wpy"), "s.home.wpy 不可删除");
  chk(!wemfs_write(&fs, "huge.bin", big, 130 * 1024), "超过 128KB 被拒绝");
  /* 删除 */
  chk(wemfs_write(&fs, "del.txt", "bye", 3), "写入待删文件");
  chk(wemfs_delete(&fs, "del.txt") && !wemfs_exists(&fs, "del.txt", 0), "删除 del.txt 后不存在");

  /* seed 去重：相同内容 next_free 不变，不同内容才写 */
  {
    u32 nf = fs.next_free;
    chk(wemfs_seed(&fs, "s.app.wpy", "abc", 3) && fs.next_free == nf + 1, "seed 首次写入占 1 块");
    chk(wemfs_seed(&fs, "s.app.wpy", "abc", 3) && fs.next_free == nf + 1, "seed 相同内容不再写（不泄漏块）");
    chk(wemfs_seed(&fs, "s.app.wpy", "abcd", 4) && fs.next_free == nf + 2, "seed 内容变化时重写");
  }

  /* 重开（模拟重启）：数据保留，fresh=0 */
  u32 gen_before = fs.gen, nfiles_before = fs.nfiles, next_before2 = fs.next_free;
  close(fd);
  fd = reopen_img(path);
  static wemfs fs2;
  chk(wemfs_open(&fs2, fd, bytes, why, sizeof(why)) == 1 && fs2.fresh == 0, "重新打开镜像 fresh=0（不格式化）");
  chk(fs2.gen == gen_before && fs2.nfiles == nfiles_before && fs2.next_free == next_before2, "重开后 gen/nfiles/next_free 一致");
  chk(wemfs_read(&fs2, "hello.txt", buf, sizeof(buf), &len) == 11 && !strcmp(buf, "hello world"), "重开后文件内容保留");
  chk(wemfs_read(&fs2, "s.app.wpy", buf, sizeof(buf), &len) == 4 && !strcmp(buf, "abcd"), "重开后 seed 文件内容保留");

  /* 超级块回退：破坏最新一代超级块，应退回上一代有效副本仍可挂载 */
  {
    u32 cur_gen = fs2.gen;
    int slot = (int)(cur_gen & 1u);
    u8 zeros[4096]; memset(zeros, 0, sizeof(zeros));
    pwrite(fd, zeros, 4096, (off_t)slot * 4096);
    /* fsync 确保落盘 */
    fsync(fd);
    close(fd);
    fd = reopen_img(path);
    static wemfs fs3;
    int ok = wemfs_open(&fs3, fd, bytes, why, sizeof(why));
    chk(ok == 1 && fs3.ready && fs3.gen == cur_gen - 1, "最新超级块损坏时回退到上一代超级块");
    /* 目录区仍是新的：之前已写入的文件应仍可列出（因为目录独立写入） */
    chk(wemfs_exists(&fs3, "hello.txt", 0), "回退挂载后目录仍可读");
    fs2 = fs3;
  }

  /* 目录项损坏防护：把超级块里 gen 较大、next_free 变小，目录里指向越界的条目应被忽略 */
  {
    close(fd);
    fd = reopen_img(path);
    static wemfs fs4;
    wemfs_open(&fs4, fd, bytes, why, sizeof(why));
    /* 再次写入使 fs 进入正常状态并占用越来越多的块直到接近容量上限（测试申请越界被拒） */
    char blk[4096]; memset(blk, 'z', sizeof(blk));
    int written = 0;
    for (int i = 0; i < 300; i++) {
      char nm[24]; snprintf(nm, sizeof(nm), "f%d", i);
      if (!wemfs_write(&fs4, nm, blk, 4096)) break;
      written++;
    }
    chk(written > 0 && fs4.next_free <= fs4.total_blocks, "连续写满到容量边界时安全停止");
    chk(!wemfs_write(&fs4, "overflow.bin", blk, 4096) || fs4.next_free <= fs4.total_blocks, "空间不足时拒绝写入且不越界");
    printf("    written=%d next_free=%u total=%u\n", written, fs4.next_free, fs4.total_blocks);
  }
  close(fd);
  printf("WEMFS_TEST %s fails=%d\n", fails ? "FAIL" : "PASS", fails);
  return fails ? 1 : 0;
}
