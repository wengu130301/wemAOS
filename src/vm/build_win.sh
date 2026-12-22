#!/bin/sh
# wemVM 交叉编译 Windows 版（在 macOS / Linux 上编出 wemvm.exe）。
#
# 用 zig cc 当交叉编译器：单个二进制自带 mingw-w64 的 Windows 头文件与库，
# 不需要装 mingw-w64（那要 1-2GB）。也可用环境变量 ZIG 指向任意 zig 可执行文件。
#
# 用法: sh vm/build_win.sh [zig 可执行文件路径]
# 产物: vm/build/wemvm.exe
set -e
cd "$(dirname "$0")/.."
ROOT="$(pwd)"

ZIG="${1:-${ZIG:-zig}}"
if ! command -v "$ZIG" >/dev/null 2>&1 && [ ! -x "$ZIG" ]; then
  echo "找不到 zig: $ZIG"
  echo "装法 A（brew）: brew install zig"
  echo "装法 B（免装，解压即用）: https://ziglang.org/download/  下 aarch64-macos 或 x86_64-linux 包，"
  echo "                          解压后把路径作为第一个参数传进来。"
  exit 1
fi

OUT=vm/build
mkdir -p "$OUT"

python3 p3/make_sources.py >/dev/null
python3 vm/mkfont.py "$ROOT" win "$OUT/font_blob_win.S"

CFLAGS="-O2 -DWEM_HOST_BUILD -DP3_HOST"
INC="-I vm -I p3 -I p3/build -I p2 -I p2/interp -I p2/font"
# bcrypt：arc4random_buf 的真随机源；ws2_32：Winsock
LIBS="-lbcrypt -lws2_32"

# shellcheck disable=SC2086
"$ZIG" cc -target x86_64-windows-gnu $CFLAGS $INC \
  vm/wemvm.c "$OUT/font_blob_win.S" -o "$OUT/wemvm.exe" $LIBS

echo "---- 构建完成 ----"
ls -la "$OUT/wemvm.exe"
echo
echo "拷到 Windows 上跑:"
echo "  wemvm.exe --apps apps --list"
echo "  wemvm.exe --apps apps --check"
echo "  wemvm.exe --apps apps --run demo --frames 30 --shot shots"
