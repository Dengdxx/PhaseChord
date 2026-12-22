# 发布构建使用的工具链：Zig 自带的 Clang、libc++ 和各版本 glibc 的符号表。
#
# 一台机器即可编出两种架构，并把 glibc 下限定为 2.28（Debian 10、Ubuntu 20.04 及
# 更新的系统都能加载）；libc++ 静态链入，成品不依赖板卡上的 C++ 运行库。
# 由 tools/package.sh 设置下面两个环境变量，它们会传给 CMake 的编译器探测子工程。
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR "$ENV{PHASECHORD_SDK_ARCH}")
set(target "$ENV{PHASECHORD_SDK_ARCH}-linux-gnu.2.28")
set(CMAKE_C_COMPILER "$ENV{PHASECHORD_SDK_ZIG}" cc -target ${target})
set(CMAKE_CXX_COMPILER "$ENV{PHASECHORD_SDK_ZIG}" c++ -target ${target})
