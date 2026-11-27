# STArmClang 入口：从 PATH 定位编译器，使用发行包默认的 Picolibc。
set(compiler_search_paths ENV PATH)
find_program(CMAKE_C_COMPILER NAMES starm-clang REQUIRED)
set(compiler_prefix "starm-")
set(tools_prefix "starm-")
set(linker_name "starm-lld")
include("${CMAKE_CURRENT_LIST_DIR}/llvm-arm.cmake")
