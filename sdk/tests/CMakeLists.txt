add_library(phasechord_sdk_fake_can STATIC fake_socketcan.cpp)
target_link_libraries(phasechord_sdk_fake_can PUBLIC ${CMAKE_DL_LIBS})
target_include_directories(phasechord_sdk_fake_can PUBLIC .)

function(phasechord_sdk_test name)
  add_executable(phasechord_sdk_${name} ${name}.cpp)
  target_link_libraries(phasechord_sdk_${name} PRIVATE phasechord::sdk phasechord_sdk_fake_can)
  target_compile_options(phasechord_sdk_${name} PRIVATE -Wall -Wextra)
  set_target_properties(phasechord_sdk_${name} PROPERTIES OUTPUT_NAME ${name})
endfunction()

# 帧布局、数值换算和枚举值，与固件头文件比对。
phasechord_sdk_test(wire_test)
target_include_directories(phasechord_sdk_wire_test PRIVATE "${firmware_src}")
add_test(NAME sdk_wire COMMAND phasechord_sdk_wire_test)

# 实时路径的分配、加锁和系统调用次数。
phasechord_sdk_test(realtime_test)
add_test(NAME sdk_realtime COMMAND phasechord_sdk_realtime_test)

# 只输出测量值，不设通过门槛，因此不注册为测试。
phasechord_sdk_test(benchmark)
