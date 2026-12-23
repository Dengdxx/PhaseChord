add_library(phasechord_sdk_fake_can STATIC fake_socketcan.cpp)
target_link_libraries(phasechord_sdk_fake_can PUBLIC ${CMAKE_DL_LIBS})
target_include_directories(phasechord_sdk_fake_can PUBLIC .)

# 假板直接编译固件源码。can.c 与轴控制使用不同的寄存器替身，分成两个目标。
set(firmware_tests "${CMAKE_CURRENT_SOURCE_DIR}/../../phasechord/tests")
set(firmware_cmsis "${CMAKE_CURRENT_SOURCE_DIR}/../../phasechord/Drivers/CMSIS")
add_subdirectory("${firmware_src}" firmware EXCLUDE_FROM_ALL)
set_target_properties(phasechord_axis phasechord_control PROPERTIES CXX_STANDARD 17)
add_library(phasechord_sdk_fake_board_can STATIC
  fake_board_can.c
  "${firmware_src}/communication/can.c"
  "${firmware_src}/communication/can_impedance.c"
  "${firmware_src}/communication/can_protocol.c"
  "${firmware_src}/communication/isotp.c"
  "${firmware_src}/communication/reply_buffer.c")
target_include_directories(phasechord_sdk_fake_board_can PRIVATE
  "${firmware_tests}/stubs" "${firmware_src}")
# console.c 用另一套寄存器替身，同样单独编译。reply_buffer.c 已在 CAN 目标里。
add_library(phasechord_sdk_fake_board_console STATIC
  fake_board_console.c
  "${firmware_src}/communication/console.c")
target_include_directories(phasechord_sdk_fake_board_console PRIVATE
  "${firmware_tests}/stubs" "${firmware_src}"
  "${firmware_cmsis}/Device/ST/STM32G4xx/Include" "${firmware_cmsis}/Include")
add_executable(phasechord_sdk_fake_board
  fake_board.cpp
  "${firmware_src}/communication/audio_stream_wire.c"
  "${firmware_src}/communication/command.c")
target_include_directories(phasechord_sdk_fake_board PRIVATE
  stubs "${firmware_tests}/communication/request_stubs" "${firmware_tests}/board/stubs"
  "${firmware_cmsis}/Device/ST/STM32G4xx/Include" "${firmware_cmsis}/Include")
target_link_libraries(phasechord_sdk_fake_board PRIVATE
  phasechord_sdk_fake_board_console phasechord_sdk_fake_board_can
  phasechord_axis m)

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

# 与运行真实固件代码的假板对接。
phasechord_sdk_test(board_test)
foreach(case connect parameters impedance position current start_failed busy
        watchdog emergency_stop silent_board reboot lossy_link stop_timeout
        destructor)
  add_test(NAME sdk_board_${case} COMMAND phasechord_sdk_board_test
    "$<TARGET_FILE:phasechord_sdk_fake_board>" ${case})
  set_tests_properties(sdk_board_${case} PROPERTIES TIMEOUT 30)
endforeach()

# 经伪终端与假板对接。
phasechord_sdk_test(serial_test)
find_package(Threads REQUIRED)
target_link_libraries(phasechord_sdk_serial_test PRIVATE Threads::Threads)
foreach(case connect impedance position current watchdog emergency_stop unplug
        lost_reply command_timeout busy destructor)
  add_test(NAME sdk_serial_${case} COMMAND phasechord_sdk_serial_test
    "$<TARGET_FILE:phasechord_sdk_fake_board>" ${case})
  set_tests_properties(sdk_serial_${case} PROPERTIES TIMEOUT 30)
endforeach()
