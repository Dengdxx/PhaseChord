cmake_minimum_required(VERSION 3.22)
project(phasechord_host_tests LANGUAGES C CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
enable_testing()
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  find_program(phasechord_fast_loop_cc NAMES starm-clang clang)
  find_program(phasechord_fast_loop_objdump NAMES starm-objdump llvm-objdump arm-none-eabi-objdump)
  set(phasechord_fast_loop_arguments)
  if(phasechord_fast_loop_cc AND phasechord_fast_loop_objdump)
    list(APPEND phasechord_fast_loop_arguments
      --cc "${phasechord_fast_loop_cc}" --objdump "${phasechord_fast_loop_objdump}")
  endif()
  add_test(NAME fast_loop_artifacts COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/fast_loop_test.py" ${phasechord_fast_loop_arguments})
endif()
find_program(phasechord_pwsh NAMES pwsh)
if(phasechord_pwsh)
  add_test(NAME openocd_tools COMMAND "${phasechord_pwsh}" -NoProfile -File
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/ocd_test.ps1")
endif()
add_subdirectory(../src src)
foreach(name position_estimator position_filter servo calibration servo_runtime tone tone_sequence reference_curve audio_budget)
  add_executable(${name}_test motor/${name}_test.cpp)
  target_link_libraries(${name}_test PRIVATE phasechord_control)
  add_test(NAME ${name} COMMAND ${name}_test)
endforeach()
foreach(test config/config config/config_transfer motor/axis_controller motor/axis_pwm_ready communication/axis_observation motor/servo_plant)
  get_filename_component(name ${test} NAME)
  add_executable(${name}_test ${test}_test.cpp)
  target_link_libraries(${name}_test PRIVATE phasechord_axis)
  add_test(NAME ${name} COMMAND ${name}_test)
endforeach()
# 不链接 phasechord_axis/phasechord_control，避免继承 PUBLIC PHASECHORD_AUDIO=1。
add_executable(axis_no_audio_test
  motor/axis_no_audio_test.cpp
  ../src/motor/axis_controller.cpp
  ../src/motor/axis_controller_audio.cpp
  ../src/motor/axis_controller_calibration.cpp
  ../src/motor/axis_controller_request.cpp
  ../src/motor/axis_observation.cpp
  ../src/motor/position_estimator.cpp
  ../src/motor/servo.cpp
  ../src/motor/calibration.cpp
  ../src/motor/calibration_cogging.cpp
  ../src/motor/calibration_refine.cpp
  ../src/board/control_profile.c
  ../src/config/config.cpp
  ../src/config/config_transfer.cpp)
add_dependencies(axis_no_audio_test phasechord_build_revision)
target_include_directories(axis_no_audio_test PRIVATE
  ../src "${CMAKE_CURRENT_BINARY_DIR}/src/generated")
target_compile_definitions(axis_no_audio_test PRIVATE
  PHASECHORD_AUDIO=0
  PHASECHORD_ENCODER_ASYNC=1
  PHASECHORD_PWM_LATCH_NEXT_PEAK=1
  PHASECHORD_CONTROL_PROFILE=0
  PHASECHORD_CONTROL_HISTORY=0
  PHASECHORD_DEFER_POSITION_OUTER=1
  PHASECHORD_CACHE_MODULATION=1
  PHASECHORD_CORDIC_PRECISION_CYCLES=6
  PHASECHORD_BUILD_TYPE="HostNoAudio")
add_test(NAME axis_no_audio COMMAND axis_no_audio_test)
if(GIT_EXECUTABLE)
  add_test(NAME build_revision COMMAND "${CMAKE_COMMAND}"
    "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/.."
    "-DTEST_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/build-revision-fixture"
    "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
    "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
    "-DEXE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/communication/build_revision_fixture.cmake")
endif()
add_executable(command_test communication/command_test.c ../src/communication/command.c)
target_include_directories(command_test PRIVATE ../src)
add_test(NAME command COMMAND command_test)
add_executable(console_test communication/console_test.c ../src/communication/console.c ../src/communication/audio_stream_wire.c ../src/communication/reply_buffer.c)
target_include_directories(console_test PRIVATE stubs ../src
  ../Drivers/CMSIS/Device/ST/STM32G4xx/Include ../Drivers/CMSIS/Include)
add_test(NAME console COMMAND console_test)
add_executable(console_no_audio_test communication/console_no_audio_test.c ../src/communication/console.c ../src/communication/reply_buffer.c)
target_include_directories(console_no_audio_test PRIVATE stubs ../src
  ../Drivers/CMSIS/Device/ST/STM32G4xx/Include ../Drivers/CMSIS/Include)
target_compile_definitions(console_no_audio_test PRIVATE PHASECHORD_AUDIO=0)
add_test(NAME console_no_audio COMMAND console_no_audio_test)
add_executable(audio_stream_test motor/audio_stream_test.cpp ../src/communication/audio_stream_wire.c)
target_include_directories(audio_stream_test PRIVATE ../src)
add_test(NAME audio_stream COMMAND audio_stream_test)
add_executable(stream_wire_test communication/stream_wire_test.c)
target_include_directories(stream_wire_test PRIVATE ../src)
add_test(NAME stream_wire COMMAND stream_wire_test)
add_executable(isotp_test communication/isotp_test.c ../src/communication/isotp.c)
target_include_directories(isotp_test PRIVATE ../src)
add_test(NAME isotp COMMAND isotp_test)
add_executable(measurement_test board/measurement_test.c ../src/board/measurement.c)
target_include_directories(measurement_test PRIVATE ../src)
add_test(NAME measurement COMMAND measurement_test)
add_executable(crash_record_test board/crash_record_test.c ../src/board/crash_record.c)
target_include_directories(crash_record_test PRIVATE ../src)
add_test(NAME crash_record COMMAND crash_record_test)
add_executable(config_flash_test config/config_flash_test.c ../src/config/config_flash.c)
target_include_directories(config_flash_test PRIVATE config/flash_stubs ../src)
add_test(NAME config_flash COMMAND config_flash_test)
foreach(profile_mode enabled disabled)
  add_executable(control_profile_${profile_mode}_test board/control_profile_test.c ../src/board/control_profile.c)
  target_include_directories(control_profile_${profile_mode}_test PRIVATE ../src)
  if(profile_mode STREQUAL "enabled")
    target_compile_definitions(control_profile_${profile_mode}_test PRIVATE PHASECHORD_CONTROL_PROFILE=1)
  else()
    target_compile_definitions(control_profile_${profile_mode}_test PRIVATE PHASECHORD_CONTROL_PROFILE=0)
  endif()
  if(MSVC)
    target_compile_options(control_profile_${profile_mode}_test PRIVATE /UNDEBUG)
  else()
    target_compile_options(control_profile_${profile_mode}_test PRIVATE -UNDEBUG -Wall -Wextra)
  endif()
  add_test(NAME control_profile_${profile_mode} COMMAND control_profile_${profile_mode}_test)
endforeach()
foreach(history_mode enabled disabled)
  add_executable(control_history_${history_mode}_test board/control_history_test.c ../src/board/control_history.c)
  target_include_directories(control_history_${history_mode}_test PRIVATE ../src)
  if(history_mode STREQUAL "enabled")
    target_compile_definitions(control_history_${history_mode}_test PRIVATE PHASECHORD_CONTROL_HISTORY=1)
  else()
    target_compile_definitions(control_history_${history_mode}_test PRIVATE PHASECHORD_CONTROL_HISTORY=0)
  endif()
  if(MSVC)
    target_compile_options(control_history_${history_mode}_test PRIVATE /UNDEBUG)
  else()
    target_compile_options(control_history_${history_mode}_test PRIVATE -UNDEBUG -Wall -Wextra)
  endif()
  add_test(NAME control_history_${history_mode} COMMAND control_history_${history_mode}_test)
endforeach()
add_executable(pwm_timing_test board/pwm_timing_test.c)
target_include_directories(pwm_timing_test PRIVATE ../src)
target_compile_definitions(pwm_timing_test PRIVATE
  "PHASECHORD_PWM_LATCH_NEXT_PEAK=$<BOOL:${PHASECHORD_PWM_LATCH_NEXT_PEAK}>")
add_test(NAME pwm_timing COMMAND pwm_timing_test)
add_executable(encoder_pipeline_test board/encoder_pipeline_test.c)
target_include_directories(encoder_pipeline_test PRIVATE ../src)
add_test(NAME encoder_pipeline COMMAND encoder_pipeline_test)
add_executable(encoder_schedule_test board/encoder_schedule_test.c
  ../src/board/g431_io.c ../src/board/measurement.c)
target_include_directories(encoder_schedule_test PRIVATE board/stubs ../src
  ../Drivers/CMSIS/Device/ST/STM32G4xx/Include ../Drivers/CMSIS/Include)
target_compile_definitions(encoder_schedule_test PRIVATE
  "PHASECHORD_PWM_LATCH_NEXT_PEAK=$<BOOL:${PHASECHORD_PWM_LATCH_NEXT_PEAK}>")
add_test(NAME encoder_schedule COMMAND encoder_schedule_test)
add_executable(axis_stream_test communication/axis_stream_test.cpp
  ../src/board/g431_io.c ../src/board/measurement.c)
target_include_directories(axis_stream_test PRIVATE communication/stubs board/stubs ../src
  ../Drivers/CMSIS/Device/ST/STM32G4xx/Include ../Drivers/CMSIS/Include)
target_compile_definitions(axis_stream_test PRIVATE PHASECHORD_SNAPSHOT_TEST=1
  "PHASECHORD_ENCODER_ASYNC=$<BOOL:${PHASECHORD_ENCODER_ASYNC}>"
  "PHASECHORD_PWM_LATCH_NEXT_PEAK=$<BOOL:${PHASECHORD_PWM_LATCH_NEXT_PEAK}>")
add_test(NAME axis_stream COMMAND axis_stream_test)
add_executable(axis_request_test communication/axis_request_test.cpp
  ../src/communication/command.c ../src/communication/can_impedance.c
  ../src/communication/audio_stream_wire.c)
target_include_directories(axis_request_test PRIVATE communication/request_stubs board/stubs
  ../src ../Drivers/CMSIS/Device/ST/STM32G4xx/Include ../Drivers/CMSIS/Include)
target_compile_definitions(axis_request_test PRIVATE PHASECHORD_REQUEST_SNAPSHOT_TEST=1)
target_link_libraries(axis_request_test PRIVATE phasechord_axis)
foreach(entry dispatch can serial)
  add_test(NAME axis_request_${entry}_timestamp COMMAND axis_request_test ${entry} timestamp)
endforeach()
foreach(entry can serial)
  foreach(invalid encoder current)
    add_test(NAME axis_request_${entry}_${invalid} COMMAND axis_request_test ${entry} ${invalid})
  endforeach()
endforeach()
add_test(NAME axis_request_serial_mechanics COMMAND axis_request_test serial mechanics)
add_test(NAME axis_request_serial_stream COMMAND axis_request_test serial stream)
add_test(NAME axis_request_serial_can_errors COMMAND axis_request_test serial can_errors)
add_executable(encoder_spi_test board/encoder_spi_test.c
  ../src/board/encoder_spi.c ../src/board/measurement.c)
target_include_directories(encoder_spi_test PRIVATE board/stubs ../src
  ../Drivers/CMSIS/Device/ST/STM32G4xx/Include ../Drivers/CMSIS/Include)
add_test(NAME encoder_spi COMMAND encoder_spi_test)
add_executable(can_protocol_test communication/can_protocol_test.c ../src/communication/can_protocol.c)
target_include_directories(can_protocol_test PRIVATE ../src)
add_test(NAME can_protocol COMMAND can_protocol_test)
add_executable(can_impedance_test communication/can_impedance_test.c ../src/communication/can_impedance.c)
target_include_directories(can_impedance_test PRIVATE ../src)
add_test(NAME can_impedance COMMAND can_impedance_test)
add_executable(can_transport_test communication/can_transport_test.c ../src/communication/can.c ../src/communication/can_protocol.c ../src/communication/can_impedance.c ../src/communication/isotp.c ../src/communication/reply_buffer.c)
target_include_directories(can_transport_test PRIVATE stubs ../src)
add_test(NAME can_transport COMMAND can_transport_test)
add_executable(serial_line_test communication/serial_line_test.cpp)
target_include_directories(serial_line_test PRIVATE ../src)
add_test(NAME serial_line COMMAND serial_line_test)
add_executable(toolchain_test toolchains/toolchain_test.cpp)
add_test(NAME toolchain_selection COMMAND ${CMAKE_COMMAND}
  "-DPROBE_EXECUTABLE=$<TARGET_FILE:toolchain_test>"
  "-DTEST_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/toolchain-tests"
  "-DTOOLCHAINS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../cmake/toolchains"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/toolchains/toolchain_cases.cmake")
# 基于 assert 的测试在所有构建配置中都必须执行断言。
foreach(name position_estimator position_filter servo calibration servo_runtime tone tone_sequence audio_stream reference_curve config config_flash config_transfer axis_controller axis_no_audio axis_pwm_ready axis_observation servo_plant command console console_no_audio stream_wire isotp measurement crash_record pwm_timing encoder_pipeline encoder_schedule axis_stream axis_request encoder_spi can_protocol can_impedance can_transport serial_line toolchain)
  if(MSVC)
    target_compile_options(${name}_test PRIVATE /UNDEBUG)
  else()
    target_compile_options(${name}_test PRIVATE -UNDEBUG -Wall -Wextra)
  endif()
endforeach()
if(UNIX)
  target_link_libraries(phasechord_control PUBLIC m)
  target_link_libraries(axis_no_audio_test PRIVATE m)
  target_link_libraries(command_test PRIVATE m)
  target_link_libraries(measurement_test PRIVATE m)
  target_link_libraries(encoder_schedule_test PRIVATE m)
  target_link_libraries(axis_stream_test PRIVATE m)
  target_link_libraries(encoder_spi_test PRIVATE m)
  target_link_libraries(can_impedance_test PRIVATE m)
  target_link_libraries(can_transport_test PRIVATE m)
endif()
