#!/bin/sh
# wemAOS 统一构建入口。
#
# 用法:
#   export ANDROID_NDK_HOME=/path/to/ndk/28.x/toolchains/llvm/prebuilt/<平台>
#   sh src/build.sh p3.14          # 只构建完整镜像（推荐，快）
#   sh src/build.sh p3.14 --all    # 构建 5 个阶段镜像（probe/drm/shellmem/fsread/full）
#
# ANDROID_NDK_HOME 可以指向 prebuilt/<平台> 或 prebuilt/<平台>/bin，两种都认。
#
# 产物: src/p3/build/stages/
#
# 依赖: Android NDK（提供 aarch64-linux-gnu 的 clang + lld）、python3、shasum
set -e
cd "$(dirname "$0")"

VER="${1:?用法: sh src/build.sh <版本, 如 p3.14> [--all]}"

if [ -z "$ANDROID_NDK_HOME" ]; then
  echo "错误: 未设置 ANDROID_NDK_HOME"
  echo
  echo "请先设置，例如:"
  echo "  export ANDROID_NDK_HOME=\$HOME/Library/Android/sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/darwin-x86_64"
  echo
  echo "（指向 prebuilt/<平台> 或 prebuilt/<平台>/bin 都可以）"
  exit 1
fi

# 兼容两种写法：prebuilt/<平台> 或 prebuilt/<平台>/bin
NDK="$ANDROID_NDK_HOME"
if [ ! -x "$NDK/clang" ] && [ -x "$NDK/bin/clang" ]; then
  NDK="$NDK/bin"
fi
export ANDROID_NDK_HOME="$NDK"

for t in clang ld.lld llvm-nm; do
  if [ ! -x "$NDK/$t" ]; then
    echo "错误: $NDK/$t 不存在或不可执行"
    echo
    echo "NDK 目录需要包含 clang / ld.lld / llvm-nm。"
    echo "当前 ANDROID_NDK_HOME=$ANDROID_NDK_HOME"
    exit 1
  fi
done

echo "== NDK: $NDK"
echo "== 目标版本: $VER"
echo

if [ "$2" = "--all" ]; then
  echo "== 构建 5 阶段镜像 =="
  sh p3/rebuild.sh "$VER"
else
  sh p3/build_one.sh "$VER"
fi

echo
echo "== 完成 =="
ls -l p3/build/stages/*.img 2>/dev/null || true
