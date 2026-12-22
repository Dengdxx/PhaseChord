cmake_minimum_required(VERSION 3.22)
project(phasechord_sdk VERSION 0.1.0 LANGUAGES C CXX)

# 只编译动态库需要 C++23；公开头文件是 C99 和 C++11，与使用方的标准无关。
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(firmware_src "${CMAKE_CURRENT_SOURCE_DIR}/../phasechord/src")

add_library(phasechord_sdk SHARED
  src/axis.cpp
  src/bus.cpp
  src/c_api.cpp
  # 与固件共用同一份线协议实现，不复制。
  "${firmware_src}/communication/can_impedance.c"
  "${firmware_src}/communication/isotp.c")
add_library(phasechord::sdk ALIAS phasechord_sdk)
target_include_directories(phasechord_sdk
  PUBLIC include
  PRIVATE "${firmware_src}")
target_compile_options(phasechord_sdk PRIVATE
  -Wall -Wextra -ffunction-sections -fdata-sections
  "$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti>")
target_link_options(phasechord_sdk PRIVATE
  "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/exports.map"
  -Wl,--no-undefined -Wl,--gc-sections "$<$<CONFIG:Release>:-Wl,--strip-all>")
set_target_properties(phasechord_sdk PROPERTIES
  C_VISIBILITY_PRESET hidden
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
  LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/exports.map"
  VERSION ${PROJECT_VERSION}
  # C ABI 有不兼容改动时递增，同时更新 exports.map 的版本节点。
  SOVERSION 0)

option(PHASECHORD_SDK_TESTS "构建 SDK 的测试、示例和性能测量" ${PROJECT_IS_TOP_LEVEL})
if(PHASECHORD_SDK_TESTS)
  enable_testing()
  add_subdirectory(examples)
  add_subdirectory(tests)
endif()
