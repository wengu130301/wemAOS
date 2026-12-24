/* 主机端开机动画预览：用真实 canvas.c + art_assets.h + bootanim.h 逐帧渲染成 PPM
 * 编译：clang -O2 -DWEM_HOST_BUILD -I p3 -I p2 -I p2/interp -I p2/font p3/host/anim_preview.c p2/font/build/font_mac.S -o /tmp/anim_preview
 * 用法：/tmp/anim_preview /tmp/animshots   （输出 t=0..2400ms 每 100ms 一帧） */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef long long i64;
typedef signed int i32;
typedef signed int s32;
#include "wemthon.h"
#include "canvas.c"
#include "art_assets.h"
#include "bootanim.h"

static u32 fb[1080 * 2160];
static void dump(const char *dir, int t) {
  char p[300];
  snprintf(p, sizeof(p), "%s/frame_%04d.ppm", dir, t);
  FILE *f = fopen(p, "wb");
  if (!f) { perror(p); exit(1); }
  fprintf(f, "P6\n1080 2160\n255\n");
  for (int i = 0; i < 1080 * 2160; i++) {
    u32 v = fb[i];
    u8 c[3] = {(u8)(v >> 16), (u8)(v >> 8), (u8)v};
    fwrite(c, 1, 3, f);
  }
  fclose(f);
  printf("[frame] t=%d %s\n", t, p);
}
int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : "/tmp/animshots";
  for (int t = 0; t <= BOOTANIM_MS; t += 100) {
    cv_set_target(fb, 1080, 2160, 1080);
    bootanim_draw((u32)t);
    dump(dir, t);
  }
  return 0;
}
