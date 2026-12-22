#!/bin/sh
# 打包 wemAOS P3.14 的 recovery 刷机 zip。
#
# 用法:  sh flashable/mkzip.sh
# 产物:  flashable/wemAOS-P3.14-recovery.zip          （boot + logo，完整版）
#        flashable/wemAOS-P3.14-recovery-bootonly.zip （只刷 boot，安全版）
set -e
cd "$(dirname "$0")/.."

REL=release/P3.14
BUILD=flashable/build
OUT_FULL=flashable/wemAOS-P3.14-recovery.zip
OUT_BOOT=flashable/wemAOS-P3.14-recovery-bootonly.zip

for f in "$REL/wem-boot-p3.14.img" "$REL/wem-logo-mix2s.img"; do
  [ -f "$f" ] || { echo "缺少 $f"; exit 1; }
done

pack() {
  out="$1"; with_logo="$2"
  tmp=$(mktemp -d)
  mkdir -p "$tmp/META-INF/com/google/android"
  cp "$BUILD/update-binary"  "$tmp/META-INF/com/google/android/update-binary"
  chmod 755 "$tmp/META-INF/com/google/android/update-binary"
  cp "$REL/wem-boot-p3.14.img" "$tmp/boot.img"
  if [ "$with_logo" = "yes" ]; then
    cp "$BUILD/updater-script" "$tmp/META-INF/com/google/android/updater-script"
    cp "$REL/wem-logo-mix2s.img" "$tmp/logo.img"
  else
    cp "$BUILD/updater-script-bootonly" "$tmp/META-INF/com/google/android/updater-script"
  fi
  rm -f "$out"
  ( cd "$tmp" && zip -r -9 -q "$OLDPWD/$out" . )
  rm -rf "$tmp"
  echo "已生成 $out"
}

pack "$OUT_FULL" yes
pack "$OUT_BOOT" no

echo
echo "=== 校验 ==="
for z in "$OUT_FULL" "$OUT_BOOT"; do
  echo "--- $z ---"
  unzip -l "$z"
  echo -n "update-binary 权限: "
  unzip -Z "$z" META-INF/com/google/android/update-binary | awk '{print $1}'
  unzip -t "$z" | tail -1
  shasum -a 256 "$z"
  echo
done
