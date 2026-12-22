/* wemVM 平台层：把 wemAOS 项目源码在主机上跑起来所需的 POSIX 面补齐。
 *
 * 必须在任何项目源码（wemthon.h / wemfs.c / system.c ...）之前 include，
 * 因为 wemfs.c 的主机分支会直接调 pread/pwrite，net_os.h 会调 arc4random_buf。
 *
 * - POSIX（macOS / Linux）：什么都不补，直接用系统头。
 * - Win32（mingw-w64 / zig cc -target x86_64-windows-gnu）：补 mingw 缺的那几样。
 *
 * 刻意不补的：fork / waitpid / kill。子进程语义由 wemvm.c 自己实现
 * （POSIX 用 fork，Win32 用 CreateProcess 重新拉起自己 + --worker=<name>），
 * 这样崩溃隔离语义在两个平台上一致。
 */
#ifndef WEMVM_WPLAT_H
#define WEMVM_WPLAT_H

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
/* 必须用 long long，不能用 long：Win64 是 LLP64，long 只有 32 位，
 * 而 i64 承载 epoch 时间戳与毫秒计数（netcore.h 里有 ep < 2500000000LL 这类比较）。
 * 设备端 p1/init.c、p2/init.c 的 `typedef long i64` 在 aarch64 Linux（LP64）上是对的，不要照抄到主机端。
 * p3/host/sim.c 目前也写的 long —— 在 macOS/Linux 上等价，但那份不能拿去编 Windows。 */
typedef long long i64;
typedef signed int i32;
typedef signed int s32;

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1
#endif

#include <winsock2.h>
#include <windows.h>
#include <io.h>
#include <process.h>
#include <direct.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <bcrypt.h>

/* ---- mingw 缺 pread / pwrite：用 OVERLAPPED 偏移实现（wemfs.c 主机分支依赖） ---- */
static long wem_pread(int fd, void *b, unsigned long n, long long off) {
  HANDLE h = (HANDLE)_get_osfhandle(fd);
  if (h == INVALID_HANDLE_VALUE) return -1;
  OVERLAPPED ov;
  memset(&ov, 0, sizeof(ov));
  ov.Offset = (DWORD)((unsigned long long)off & 0xFFFFFFFFu);
  ov.OffsetHigh = (DWORD)((unsigned long long)off >> 32);
  DWORD got = 0;
  if (!ReadFile(h, b, (DWORD)n, &got, &ov)) return -1;
  return (long)got;
}
static long wem_pwrite(int fd, const void *b, unsigned long n, long long off) {
  HANDLE h = (HANDLE)_get_osfhandle(fd);
  if (h == INVALID_HANDLE_VALUE) return -1;
  OVERLAPPED ov;
  memset(&ov, 0, sizeof(ov));
  ov.Offset = (DWORD)((unsigned long long)off & 0xFFFFFFFFu);
  ov.OffsetHigh = (DWORD)((unsigned long long)off >> 32);
  DWORD put = 0;
  if (!WriteFile(h, b, (DWORD)n, &put, &ov)) return -1;
  return (long)put;
}
#define pread wem_pread
#define pwrite wem_pwrite

/* ---- mingw 的 unistd.h 不声明 fsync（wemfs.c 主机分支依赖） ---- */
static int wem_fsync(int fd) { return _commit(fd); }
#define fsync(fd) wem_fsync(fd)

/* ---- macOS 专有：arc4random_buf（net_os.h 主机分支依赖） ---- */
static void wem_arc4random_buf(void *out, unsigned long n) {
  if (BCryptGenRandom(NULL, (PUCHAR)out, (ULONG)n,
                      BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) {
    return;
  }
  /* 兜底：BCrypt 不可用时用 xorshift。功能测试够用，但不要拿它做真加密。 */
  static u64 s = 0x9E3779B97F4A7C15ULL;
  u8 *p = (u8 *)out;
  for (unsigned long i = 0; i < n; i++) {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    p[i] = (u8)(s >> 24);
  }
}
#define arc4random_buf wem_arc4random_buf

/* ---- mingw 的 mkdir 只有单参数版本（fwload.h / udisk.h 主机分支按 POSIX 两参数调） ---- */
static int wem_mkdir2(const char *p, int mode) {
  (void)mode;
  return _mkdir(p);
}
#define mkdir(p, m) wem_mkdir2((p), (m))

/* ---- mingw 没有 usleep 的 useconds_t；统一成毫秒入口 ---- */
#ifndef WEM_NO_USLEEP_SHIM
static int wem_usleep(unsigned int us) {
  Sleep((DWORD)((us + 999u) / 1000u));
  return 0;
}
#define usleep(us) wem_usleep(us)
#endif

#endif /* _WIN32 */

#endif /* WEMVM_WPLAT_H */
