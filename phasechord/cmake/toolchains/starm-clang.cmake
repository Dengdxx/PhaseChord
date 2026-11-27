# 默认工具链：从 PATH 定位 STArmClang，使用发行包默认的 Picolibc。
find_program(CMAKE_C_COMPILER NAMES starm-clang REQUIRED)
set(compiler_prefix "starm-")
set(tools_prefix "starm-")
set(linker_name "starm-lld")
include("${CMAKE_CURRENT_LIST_DIR}/llvm-arm.cmake")
