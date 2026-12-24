#!/bin/sh
# 只构建「完整 P3」一个镜像（U盘侧载迭代用，比 rebuild.sh 的 5 阶段快得多）。
# 用法: sh p3/build_one.sh p3.14
# 产物: p3/build/stages/wem-boot-<VER>.img  +  同目录 SHA256
set -e
cd "$(dirname "$0")/.."
VER="${1:?用法: sh p3/build_one.sh <版本, 如 p3.14>}"
NDK="${ANDROID_NDK_HOME:-/Users/wenwen/Library/Android/sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/darwin-x86_64/bin}"
CFLAGS="--target=aarch64-linux-gnu -O2 -ffreestanding -fno-builtin -fno-stack-protector -fno-math-errno -nostdlib -static -Wl,--build-id=none -Wl,-e,_start -Wl,--gc-sections -ffunction-sections -fdata-sections"
CMD="console=ttyMSM0,115200n8 earlycon=msm_geni_serial,0xA84000 androidboot.hardware=qcom androidboot.console=ttyMSM0 video=vfb:640x400,bpp=32,memsize=3072000 msm_rtb.filter=0x237 ehci-hcd.park=3 lpm_levels.sleep_disabled=1 service_locator.enable=1 swiotlb=2048 androidboot.configfs=true loop.max_part=7 androidboot.usbcontroller=a600000.dwc3 buildvariant=userdebug"
INC="-I p3 -I p3/build -I p2 -I p2/interp -I p2/font -I p2/font/build -I p1 -I splash"
ROOT=$(pwd)
OUT="$ROOT/p3/build/stages"
mkdir -p "$OUT"

echo "== 重新生成 sys_sources.h / init.c（init.c 由 tail.c 拼装，是唯一真源）=="
python3 p3/make_sources.py > /dev/null
python3 p3/make_init.py

echo "== 编译 $VER =="
# font_lnx.S uses .incbin "font.bin", so assemble from its own directory.
(cd p2/font/build && "$NDK/clang" $CFLAGS --ld-path="$NDK/ld.lld" \
  -I "$ROOT/p3" -I "$ROOT/p3/build" -I "$ROOT/p2" -I "$ROOT/p2/interp" \
  -I "$ROOT/p2/font" -I "$ROOT/p2/font/build" -I "$ROOT/p1" -I "$ROOT/splash" \
  "$ROOT/p3/init.c" "$ROOT/p2/font/build/font_lnx.S" -o "$OUT/wem-init-$VER")
UNDEF=$($NDK/llvm-nm -u "$OUT/wem-init-$VER" | grep ' U ' || true)
if [ -n "$UNDEF" ]; then
  echo "有未定义符号:"; echo "$UNDEF"; exit 1
fi
echo "未定义符号: 0"

python3 p0/mkinitramfs.py "$OUT/wem-init-$VER" "$OUT/initramfs-$VER.cpio.gz"
python3 p0/mkbootimg.py --kernel p0/artifacts/Image.gz-dtb --ramdisk "$OUT/initramfs-$VER.cpio.gz" --cmdline "$CMD" --out "$OUT/wem-boot-$VER.img"

shasum -a 256 "$OUT/wem-boot-$VER.img" | sed "s#$OUT/##" > "$OUT/SHA256SUMS-$VER.txt"
cat "$OUT/SHA256SUMS-$VER.txt"
ls -l "$OUT/wem-boot-$VER.img"
