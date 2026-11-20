cmake_minimum_required(VERSION 3.25)
project(phasechord_desktop_superbuild LANGUAGES CXX)

if(WIN32)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
       OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR "Use an x64 MSVC developer shell with the Qt 6.12.0 MSVC x64 SDK.")
    endif()
    find_program(NMAKE_EXECUTABLE NAMES nmake REQUIRED)
    set(qwt_make "${NMAKE_EXECUTABLE}" /NOLOGO)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(MAKE_EXECUTABLE NAMES make REQUIRED)
    set(qwt_make "${MAKE_EXECUTABLE}")
    set(qwt_qmake_args "QMAKE_CXX=${CMAKE_CXX_COMPILER}"
        "QMAKE_LINK=${CMAKE_CXX_COMPILER}" "QMAKE_LINK_SHLIB=${CMAKE_CXX_COMPILER}")
else()
    message(FATAL_ERROR "The workbench superbuild supports Windows and Linux.")
endif()

include(ExternalProject)
find_package(Qt6 6.12.0 EXACT CONFIG REQUIRED COMPONENTS Widgets PrintSupport Concurrent SerialPort SerialBus)

get_filename_component(default_desktop_build "${CMAKE_CURRENT_SOURCE_DIR}/../../build/desktop" ABSOLUTE)
set(PhaseChordDesktop_BINARY_DIR "${default_desktop_build}" CACHE PATH "PhaseChord desktop build directory")
get_filename_component(desktop_build "${PhaseChordDesktop_BINARY_DIR}" ABSOLUTE BASE_DIR "${CMAKE_BINARY_DIR}")
if(desktop_build STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "The superbuild and desktop application require separate build directories.")
endif()

# 复用 Qwt 的本地配置入口，只构建工作台使用的 Release 动态库。
set(qwt_options [=[
CONFIG -= debug debug_and_release build_all
CONFIG += release
QWT_CONFIG -= QwtSvg QwtOpenGL
QWT_INSTALL_HEADERS = "$$(PHASECHORD_QWT_PREFIX)/include"
QWT_INSTALL_LIBS = "$$(PHASECHORD_QWT_PREFIX)/lib"
]=])
# Qt SDK、编译器或构建选项变化后重新构建 Qwt，避免复用旧套件的库。
string(SHA256 qwt_build_id "${Qt6_DIR}|${CMAKE_CXX_COMPILER}|${CMAKE_CXX_COMPILER_VERSION}|${qwt_options}")
string(SUBSTRING "${qwt_build_id}" 0 12 qwt_build_id)
set(qwt_prefix "${CMAKE_BINARY_DIR}/qwt-${qwt_build_id}")
set(qwt_install "${qwt_prefix}/install")
set(qwt_local_pri "${qwt_prefix}/workbench.pri")
file(GENERATE OUTPUT "${qwt_local_pri}" CONTENT "${qwt_options}")

# 重新生成 Makefile 时也需要同一份 qmake 配置和安装前缀。
set(qwt_environment "${CMAKE_COMMAND}" -E env
    "QWT_LOCAL_PRI=${qwt_local_pri}" "PHASECHORD_QWT_PREFIX=${qwt_install}")
ExternalProject_Add(qwt
    PREFIX "${qwt_prefix}"
    DOWNLOAD_DIR "${CMAKE_BINARY_DIR}/downloads"
    URL https://downloads.sourceforge.net/project/qwt/qwt/6.3.0/qwt-6.3.0.tar.bz2
    URL_HASH SHA256=dcb085896c28aaec5518cbc08c0ee2b4e60ada7ac929d82639f6189851a6129a
    TLS_VERIFY ON
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    INSTALL_DIR "${qwt_install}"
    CONFIGURE_COMMAND ${qwt_environment} "$<TARGET_FILE:Qt6::qmake>" "<SOURCE_DIR>/src/src.pro" ${qwt_qmake_args}
    BUILD_COMMAND ${qwt_environment} ${qwt_make}
    INSTALL_COMMAND ${qwt_environment} ${qwt_make} install
)

ExternalProject_Add(workbench
    DEPENDS qwt
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.."
    BINARY_DIR "${desktop_build}"
    CONFIGURE_COMMAND "${CMAKE_COMMAND}" --fresh -S <SOURCE_DIR> -B <BINARY_DIR> -G Ninja
        "-DCMAKE_BUILD_TYPE:STRING=Release"
        "-DCMAKE_CXX_COMPILER:FILEPATH=${CMAKE_CXX_COMPILER}"
        "-DQt6_DIR:PATH=${Qt6_DIR}"
        "-DQwt_ROOT:PATH=${qwt_install}"
    BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR>
    BUILD_ALWAYS TRUE
    INSTALL_COMMAND ""
)
