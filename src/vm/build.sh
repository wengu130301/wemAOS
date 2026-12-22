#!/bin/sh
# wemVM 构建脚本（macOS / Linux）。
# 用法（在项目根目录或任意目录）: sh vm/build.sh
# 产物: vm/build/wemvm
set -e
cd "$(dirname "$0")/.."
ROOT="$(pwd)"

OUT=vm/build
mkdir -p "$OUT"

# 内置系统应用源码头（p3/apps/*.wpy → p3/build/sys_sources.h），与设备端构建用同一份
python3 p3/make_sources.py >/dev/null

case "$(uname -s)" in
  Darwin) TARGET=mac ;;
  Linux)  TARGET=linux ;;
  *) echo "不支持的宿主系统: $(uname -s)（Windows 请用 vm/build_win.sh）"; exit 1 ;;
esac
python3 vm/mkfont.py "$ROOT" "$TARGET" "$OUT/font_blob.S"

CC="${CC:-clang}"
CFLAGS="-O2 -DWEM_HOST_BUILD -DP3_HOST"
INC="-I vm -I p3 -I p3/build -I p2 -I p2/interp -I p2/font -I p2/font/build"

# shellcheck disable=SC2086
$CC $CFLAGS $INC vm/wemvm.c "$OUT/font_blob.S" -o "$OUT/wemvm"

echo "---- 构建完成 ----"
ls -la "$OUT/wemvm"
echo
echo "试跑:"
echo "  $OUT/wemvm --apps vm/apps --list"
