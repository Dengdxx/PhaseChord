# 可随 SDK 一起构建，也可单独对已安装的预编译包构建：
#   cmake -S . -B build -DCMAKE_PREFIX_PATH=<解压目录>
cmake_minimum_required(VERSION 3.16)
project(phasechord_sdk_examples LANGUAGES CXX)

if(NOT TARGET phasechord::sdk)
  find_package(phasechord_sdk REQUIRED)
endif()
foreach(name impedance gravity)
  add_executable(phasechord_example_${name} ${name}.cpp)
  target_link_libraries(phasechord_example_${name} PRIVATE phasechord::sdk)
  # 公开头文件的最低标准是 C++11，示例按此编译以便同时检查。
  set_target_properties(phasechord_example_${name} PROPERTIES
    CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON OUTPUT_NAME ${name})
  target_compile_options(phasechord_example_${name} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()
