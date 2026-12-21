option(PHASECHORD_PWM_LATCH_NEXT_PEAK "在采样后的下一峰值装载 PWM" ON)
option(PHASECHORD_ENCODER_ASYNC "在采样空档异步预取下一拍编码器反馈" ON)
option(PHASECHORD_CONTROL_PROFILE "记录诊断构建的快环分段 DWT 统计" OFF)
option(PHASECHORD_CONTROL_HISTORY
       "在诊断构建中记录短时控制历史并在首故障冻结" OFF)
option(PHASECHORD_DEFER_POSITION_OUTER "成功提交 PWM 后推进下一拍位置外环" ON)
option(PHASECHORD_CACHE_MODULATION "按实际母线输入缓存调制系数" ON)
option(PHASECHORD_AUDIO "启用电机单音、提示音与实时音频流发声功能" ON)
set(PHASECHORD_CORDIC_PRECISION_CYCLES "6" CACHE STRING "CORDIC 精度周期，实验支持 5 或 6")
set_property(CACHE PHASECHORD_CORDIC_PRECISION_CYCLES PROPERTY STRINGS 5 6)
if(NOT PHASECHORD_CORDIC_PRECISION_CYCLES MATCHES "^[56]$")
  message(FATAL_ERROR "PHASECHORD_CORDIC_PRECISION_CYCLES 只支持 5 或 6")
endif()

add_library(phasechord_control STATIC
  motor/position_estimator.cpp
  motor/servo.cpp
  motor/calibration.cpp
  motor/calibration_refine.cpp
  motor/calibration_cogging.cpp
  board/control_profile.c
  board/control_history.c
  board/crash_record.c)
target_include_directories(phasechord_control PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(phasechord_control PUBLIC cxx_std_17)
target_compile_definitions(phasechord_control PUBLIC
  "PHASECHORD_ENCODER_ASYNC=$<BOOL:${PHASECHORD_ENCODER_ASYNC}>"
  "PHASECHORD_PWM_LATCH_NEXT_PEAK=$<BOOL:${PHASECHORD_PWM_LATCH_NEXT_PEAK}>"
  "PHASECHORD_CONTROL_PROFILE=$<BOOL:${PHASECHORD_CONTROL_PROFILE}>"
  "PHASECHORD_CONTROL_HISTORY=$<BOOL:${PHASECHORD_CONTROL_HISTORY}>"
  "PHASECHORD_DEFER_POSITION_OUTER=$<BOOL:${PHASECHORD_DEFER_POSITION_OUTER}>"
  "PHASECHORD_CACHE_MODULATION=$<BOOL:${PHASECHORD_CACHE_MODULATION}>"
  "PHASECHORD_AUDIO=$<BOOL:${PHASECHORD_AUDIO}>"
  "PHASECHORD_CORDIC_PRECISION_CYCLES=${PHASECHORD_CORDIC_PRECISION_CYCLES}")

add_library(phasechord_axis STATIC
  motor/axis_controller.cpp
  motor/axis_controller_audio.cpp
  motor/axis_controller_calibration.cpp
  motor/axis_controller_request.cpp
  motor/axis_observation.cpp
  config/config.cpp
  config/config_transfer.cpp)
target_link_libraries(phasechord_axis PUBLIC phasechord_control)
target_include_directories(phasechord_axis PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# Release 的采样调度、电角预测和电流 PI 须在 LTO 后融合进 SRAM 采样钩子。
target_compile_definitions(phasechord_control PRIVATE "$<$<CONFIG:Release>:PHASECHORD_RELEASE_FAST_LOOP=1>")
target_compile_definitions(phasechord_axis PRIVATE "$<$<CONFIG:Release>:PHASECHORD_RELEASE_FAST_LOOP=1>")

# 每次构建查询身份，仅在变化时更新私有头，避免缓存旧身份或无谓重编译。
find_package(Git QUIET)
set(phasechord_revision_header "${CMAKE_CURRENT_BINARY_DIR}/generated/phasechord_build_revision.hpp")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
add_custom_target(phasechord_build_revision
  COMMAND "${CMAKE_COMMAND}"
    "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_FILE=${phasechord_revision_header}"
    "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/../cmake/build_revision.cmake"
  BYPRODUCTS "${phasechord_revision_header}"
  VERBATIM)
add_dependencies(phasechord_axis phasechord_build_revision)
target_include_directories(phasechord_axis PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(phasechord_build_type "${CMAKE_BUILD_TYPE}")
if(NOT phasechord_build_type)
  set(phasechord_build_type "unknown")
endif()
option(PHASECHORD_DIAGNOSTIC_BUILD "标识加入本地诊断探针的定位固件，不用于常规 Release 上板" OFF)
if(PHASECHORD_DIAGNOSTIC_BUILD OR PHASECHORD_CONTROL_PROFILE OR
   PHASECHORD_CONTROL_HISTORY)
  string(APPEND phasechord_build_type "-diagnostic")
endif()
set_source_files_properties(motor/axis_observation.cpp PROPERTIES COMPILE_DEFINITIONS
  "PHASECHORD_BUILD_TYPE=\"${phasechord_build_type}\"")
