# /utf-8 仅控制源码和执行字符集。依赖前缀须与真实编译使用同一 UTF-8 入口，
# 无控制台的 CI 也不能依赖 chcp 或 CMake 初始探测时的 AUTO 解码。
set(phasechord_msvc_environment "${CMAKE_CURRENT_LIST_DIR}/../tools/msvc-env.py")
if(CMAKE_HOST_WIN32)
    set(ENV{VSLANG} 1033)
endif()

# 重探测前缀并写入 Ninja 规则，缓存来自其他编码的配置也不会沿用错误前缀。
function(phasechord_configure_msvc_environment)
    if(MSVC AND CMAKE_GENERATOR MATCHES "^Ninja")
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set(environment "${Python3_EXECUTABLE}" "${phasechord_msvc_environment}")
        set(probe_dir "${CMAKE_BINARY_DIR}/CMakeFiles/phasechord-show-includes")
        file(MAKE_DIRECTORY "${probe_dir}")
        file(WRITE "${probe_dir}/probe.h" "\n")
        file(WRITE "${probe_dir}/probe.c" "#include \"probe.h\"\nint main(void) { return 0; }\n")
        separate_arguments(probe_arguments NATIVE_COMMAND "${CMAKE_CXX_COMPILER_ARG1}")
        execute_process(COMMAND ${environment} "${CMAKE_CXX_COMPILER}"
            ${probe_arguments} /nologo /showIncludes /c probe.c
            WORKING_DIRECTORY "${probe_dir}" OUTPUT_VARIABLE output ERROR_VARIABLE error
            RESULT_VARIABLE result ENCODING UTF-8)
        if(NOT result EQUAL 0 OR NOT output MATCHES
           "(^|\n)([^:\n][^:\n]+:[^:\n]*[^: \n][^: \n]:?[ \t]+)([A-Za-z]:\\\\|\\./|\\.\\\\|/)")
            message(FATAL_ERROR "Could not detect the UTF-8 MSVC include prefix:\n${output}${error}")
        endif()
        set(CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_2}" PARENT_SCOPE)
        set(CMAKE_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_2}" PARENT_SCOPE)
        set(launcher ${environment})
        list(APPEND launcher ${CMAKE_CXX_COMPILER_LAUNCHER})
        set(CMAKE_CXX_COMPILER_LAUNCHER "${launcher}" PARENT_SCOPE)
        set(phasechord_msvc_command "${environment}" PARENT_SCOPE)
    endif()
endfunction()
