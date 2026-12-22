# 共用 STM32G431 的 LLVM 裸机设置；入口指定编译器搜索范围及配套工具名称。
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# 显式入口仍按各自的工具链范围解析短名称。
if(NOT IS_ABSOLUTE "${CMAKE_C_COMPILER}")
    unset(resolved_compiler)
    find_program(resolved_compiler NAMES "${CMAKE_C_COMPILER}"
        PATHS ${compiler_search_paths} NO_DEFAULT_PATH NO_CACHE REQUIRED)
    set(CMAKE_C_COMPILER "${resolved_compiler}" CACHE FILEPATH "固件 C 编译器" FORCE)
    set(CMAKE_C_COMPILER "${resolved_compiler}")
endif()

get_filename_component(toolchain_bin "${CMAKE_C_COMPILER}" DIRECTORY)
find_program(CMAKE_CXX_COMPILER NAMES "${compiler_prefix}clang++"
    PATHS "${toolchain_bin}" NO_DEFAULT_PATH REQUIRED)
set(CMAKE_ASM_COMPILER "${CMAKE_C_COMPILER}")
find_program(CMAKE_LINKER NAMES "${linker_name}"
    PATHS "${toolchain_bin}" NO_DEFAULT_PATH REQUIRED)
foreach(tool AR RANLIB OBJCOPY SIZE)
    string(TOLOWER "${tool}" tool_name)
    find_program(CMAKE_${tool} NAMES "${tools_prefix}${tool_name}"
        PATHS "${toolchain_bin}" NO_DEFAULT_PATH REQUIRED)
endforeach()
# LTO 静态库也使用同一发行包的归档工具，不依赖主机 LLVM 的版本。
# Debug 也须启用 LTO 才放得进 124 KiB Flash。不靠取消快环源文件的 -O2 来省空间，以免错过 PWM 提交截止窗口。
foreach(language C CXX)
    set(CMAKE_${language}_COMPILER_AR "${CMAKE_AR}")
    set(CMAKE_${language}_COMPILER_RANLIB "${CMAKE_RANLIB}")
    set(CMAKE_EXECUTABLE_SUFFIX_${language} ".elf")
    set(CMAKE_${language}_FLAGS_DEBUG "-Oz -g3 -flto=full" CACHE STRING "${language} Debug 编译选项")
    set(CMAKE_${language}_FLAGS_RELEASE "-Oz -g0 -flto=full" CACHE STRING "${language} Release 编译选项")
endforeach()
set(CMAKE_EXECUTABLE_SUFFIX_ASM ".elf")

set(target_flags "-mcpu=cortex-m4 -mfpu=fpv4-sp-d16 -mfloat-abi=hard")
set(CMAKE_C_FLAGS_INIT "${target_flags} -Wall -fdata-sections -ffunction-sections -ftls-model=local-exec -fstack-usage")
set(CMAKE_CXX_FLAGS_INIT "${CMAKE_C_FLAGS_INIT} -fno-rtti -fno-exceptions -fno-threadsafe-statics")
set(CMAKE_ASM_FLAGS_INIT "${target_flags} -x assembler-with-cpp -MP")
# Reset_Handler 负责数据、TLS 和构造函数初始化，不再加入运行库的默认启动对象。
set(CMAKE_EXE_LINKER_FLAGS_INIT "${target_flags} -nostartfiles -Wl,-z,norelro,-z,noexecstack")
# LTO 在链接时才生成机器码，-fstack-usage 不再产出 .su；改把栈用量写入 ELF 的 .stack_sizes 段，不占 Flash。
set(CMAKE_EXE_LINKER_FLAGS_DEBUG_INIT "-Wl,-mllvm,-stack-size-section")
