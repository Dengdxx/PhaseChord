#!/usr/bin/env bash
# 编译并打包预编译 SDK，输出到 <输出目录>/*.tar.gz。
#
# 用法：tools/package.sh [输出目录] [架构]。默认输出到 build/package，
# 省略架构时打包 aarch64 和 x86_64 两种。
# 需要 CMake、Ninja，以及当前 python3 环境中的 ziglang 0.17.1（来自 PyPI）。
# Zig 首次运行会编译自带的 libc++，需要几分钟，之后走缓存。
set -euo pipefail

sdk="$(cd "$(dirname "$0")/.." && pwd)"
out="$(mkdir -p "${1:-$sdk/build/package}" && cd "${1:-$sdk/build/package}" && pwd)"
PHASECHORD_SDK_ZIG="$(python3 -c 'import pathlib, ziglang
print(pathlib.Path(ziglang.__file__).parent / "zig")')"
export PHASECHORD_SDK_ZIG

for arch in ${2:-aarch64 x86_64}; do
  export PHASECHORD_SDK_ARCH="$arch"
  build="$out/build-$arch"
  cmake -S "$sdk" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$sdk/cmake/zig.cmake" \
    -DCMAKE_INSTALL_LIBDIR=lib -DPHASECHORD_SDK_TESTS=OFF
  cmake --build "$build"
  cpack --config "$build/CPackConfig.cmake" -G TGZ -B "$out"
done
