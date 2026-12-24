#!/bin/sh
# wemAOS 镜像构建（5 阶段渐进验证）：
#   1) probe    只读探针（p3/probe_main.inc）：dmesg/pstore/GPT/userdata 读测试 → logdump
#   2) drm      P3 init 本体，仅 DRM 双缓冲页面（-DP3_STAGE_DRM，不进外壳/不碰数据区）
#   3) shellmem 完整外壳，不碰块设备（-DP3_NO_FS）
#   4) fsread   完整外壳 + 挂载/读取 userdata，不格式化（-DP3_FS_RO）
#   5) full     完整镜像（WEMFS 持久化 + 全部应用 + 键盘 + 新图标/logo + 开机动画 + 电量修复 + 恢复模式入口）
# 全部用同一内核 p0/artifacts/Image.gz-dtb 与同一 cmdline，产物在 p3/build/stages/。
#
# 用法: sh p3/rebuild.sh [版本, 默认 p3.14]
set -e
cd "$(dirname "$0")/.."
VER="${1:-p3.14}"
NDK="${ANDROID_NDK_HOME:-/Users/wenwen/Library/Android/sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/darwin-x86_64/bin}"
CFLAGS="--target=aarch64-linux-gnu -O2 -ffreestanding -fno-builtin -fno-stack-protector -fno-math-errno -nostdlib -static -Wl,--build-id=none -Wl,-e,_start -Wl,--gc-sections -ffunction-sections -fdata-sections"
CMD="console=ttyMSM0,115200n8 earlycon=msm_geni_serial,0xA84000 androidboot.hardware=qcom androidboot.console=ttyMSM0 video=vfb:640x400,bpp=32,memsize=3072000 msm_rtb.filter=0x237 ehci-hcd.park=3 lpm_levels.sleep_disabled=1 service_locator.enable=1 swiotlb=2048 androidboot.configfs=true loop.max_part=7 androidboot.usbcontroller=a600000.dwc3 buildvariant=userdebug"
INC="-I p3 -I p3/build -I p2 -I p2/interp -I p2/font -I p1 -I splash"
OUT=p3/build/stages
mkdir -p "$OUT"
# 清理旧版本与上一次的全部阶段产物，保证 SHA256SUMS 只含本次 5 个镜像
rm -f "$OUT"/wem-boot-*.img "$OUT"/wem-init-* "$OUT"/initramfs-* "$OUT/SHA256SUMS.txt"
rm -f "p3/build/wem-boot-$VER.img" "p3/build/wem-init-$VER"

python3 p3/make_sources.py
python3 p3/make_init.py
python3 p3/make_probe.py

build_one() {
  name="$1"; src="$2"; extra="$3"
  $NDK/clang $CFLAGS $extra --ld-path="$NDK/ld.lld" $INC "$src" p2/font/build/font_lnx.S -o "$OUT/wem-init-$name"
  if $NDK/llvm-nm -u "$OUT/wem-init-$name" | grep -q ' U '; then
    echo "有未定义符号 ($name):"; $NDK/llvm-nm -u "$OUT/wem-init-$name"; exit 1
  fi
  python3 p0/mkinitramfs.py "$OUT/wem-init-$name" "$OUT/initramfs-$name.cpio.gz"
  python3 p0/mkbootimg.py --kernel p0/artifacts/Image.gz-dtb --ramdisk "$OUT/initramfs-$name.cpio.gz" --cmdline "$CMD" --out "$OUT/wem-boot-$name.img"
}

build_one "${VER}-probe"     p3/build/probe_init.c ""
build_one "${VER}-drm"       p3/init.c "-DP3_STAGE_DRM"
build_one "${VER}-shellmem"  p3/init.c "-DP3_NO_FS"
build_one "${VER}-fsread"    p3/init.c "-DP3_FS_RO"
build_one "$VER"           p3/init.c ""

# 完整镜像同时放一份到 p3/build/
cp "$OUT/wem-boot-$VER.img" "p3/build/wem-boot-$VER.img"
cp "$OUT/wem-init-$VER" "p3/build/wem-init-$VER"
python3 p3/make_logo.py | tail -3
shasum -a 256 "$OUT"/wem-boot-*.img | sed 's#p3/build/stages/##' > "$OUT/SHA256SUMS.txt"
cat "$OUT/SHA256SUMS.txt"
