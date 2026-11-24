include(ExternalProject)

# 注册 Qwt 构建及其安装产物。调用方需先加载选定的 Qt SDK。
function(phasechord_build_qwt dependency_dir)
    if(WIN32)
        if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
           OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
            message(FATAL_ERROR "Build Qwt with an x64 MSVC developer environment or set Qwt_ROOT.")
        endif()
        find_program(qwt_nmake NAMES nmake REQUIRED)
        set(qwt_make "${qwt_nmake}" /NOLOGO)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_program(qwt_gmake NAMES make REQUIRED)
        set(qwt_make "${qwt_gmake}")
        set(qwt_qmake_args "QMAKE_CXX=${CMAKE_CXX_COMPILER}"
            "QMAKE_LINK=${CMAKE_CXX_COMPILER}" "QMAKE_LINK_SHLIB=${CMAKE_CXX_COMPILER}")
    else()
        message(FATAL_ERROR "Automatic Qwt builds support Windows and Linux. Set Qwt_ROOT.")
    endif()

    # Qwt 与工作台共用 Qt SDK 和 MSVC 运行库；Debug 在 Windows 上使用 qwtd。
    set(qwt_options [=[
CONFIG -= debug debug_and_release build_all
CONFIG += release
QWT_CONFIG -= QwtSvg QwtOpenGL
QWT_INSTALL_HEADERS = "$$(PHASECHORD_QWT_PREFIX)/include"
QWT_INSTALL_LIBS = "$$(PHASECHORD_QWT_PREFIX)/lib"
]=])
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        string(APPEND qwt_options "CONFIG -= release\nCONFIG += debug\n")
    endif()
    if(phasechord_static_qt)
        string(APPEND qwt_options "QWT_CONFIG -= QwtDll\nQMAKE_CFLAGS_RELEASE ~= s,[-/]MD,-MT,g\nQMAKE_CXXFLAGS_RELEASE ~= s,[-/]MD,-MT,g\n")
    elseif(PHASECHORD_RELEASE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        string(APPEND qwt_options "QMAKE_CXXFLAGS += -flto=full\nQMAKE_LFLAGS += -flto=full \"--ld-path=${phasechord_lld}\"\n")
    endif()
    set(qwt_sha dcb085896c28aaec5518cbc08c0ee2b4e60ada7ac929d82639f6189851a6129a)
    # SDK、编译器或构建选项变化时使用独立的安装目录，避免混用二进制。
    string(SHA256 qwt_build_id "${Qt6_DIR}|${CMAKE_CXX_COMPILER}|${CMAKE_CXX_COMPILER_VERSION}|${qwt_options}|${qwt_sha}")
    string(SUBSTRING "${qwt_build_id}" 0 12 qwt_build_id)
    set(qwt_prefix "${dependency_dir}/qwt-${qwt_build_id}")
    set(qwt_install "${qwt_prefix}/install")
    set(qwt_local_pri "${qwt_prefix}/workbench.pri")
    file(GENERATE OUTPUT "${qwt_local_pri}" CONTENT "${qwt_options}")

    set(qwt_include "${qwt_install}/include")
    if(WIN32)
        set(qwt_name qwt)
        if(CMAKE_BUILD_TYPE STREQUAL "Debug")
            set(qwt_name qwtd)
        endif()
        set(qwt_library "${qwt_install}/lib/${qwt_name}.lib")
        if(NOT phasechord_static_qt)
            set(qwt_dll "${qwt_install}/lib/${qwt_name}.dll")
        endif()
    else()
        set(qwt_library "${qwt_install}/lib/libqwt.so")
    endif()
    # 导入目标会在生成阶段验证 include 目录，头文件由 Qwt 构建安装。
    file(MAKE_DIRECTORY "${qwt_include}")
    set(qwt_environment "${CMAKE_COMMAND}" -E env
        "QWT_LOCAL_PRI=${qwt_local_pri}" "PHASECHORD_QWT_PREFIX=${qwt_install}")
    # 在构建步骤声明安装产物，让 Ninja 等到库和头文件就绪后再构建依赖目标。
    ExternalProject_Add(qwt
        PREFIX "${qwt_prefix}"
        DOWNLOAD_DIR "${dependency_dir}/downloads"
        URL https://downloads.sourceforge.net/project/qwt/qwt/6.3.0/qwt-6.3.0.tar.bz2
        URL_HASH "SHA256=${qwt_sha}"
        TLS_VERIFY ON
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE
        INSTALL_DIR "${qwt_install}"
        CONFIGURE_COMMAND ${qwt_environment} "$<TARGET_FILE:Qt6::qmake>" "<SOURCE_DIR>/src/src.pro" ${qwt_qmake_args}
        BUILD_COMMAND ${qwt_environment} ${qwt_make}
              COMMAND ${qwt_environment} ${qwt_make} install
        BUILD_BYPRODUCTS "${qwt_library}" ${qwt_dll}
        INSTALL_COMMAND ""
    )
    set(qwt_install "${qwt_install}" PARENT_SCOPE)
    set(QWT_INCLUDE_DIR "${qwt_include}" PARENT_SCOPE)
    set(QWT_LIBRARY "${qwt_library}" PARENT_SCOPE)
    set(QWT_DLL "${qwt_dll}" PARENT_SCOPE)
    set(QWT_LICENSE "${qwt_prefix}/src/qwt/COPYING" PARENT_SCOPE)
endfunction()
