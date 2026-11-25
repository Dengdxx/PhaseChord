add_library(phasechord_control STATIC motor/position_estimator.cpp motor/servo.cpp motor/calibration.cpp)
target_include_directories(phasechord_control PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(phasechord_control PUBLIC cxx_std_17)

add_library(phasechord_axis STATIC motor/axis_controller.cpp motor/axis_observation.cpp config/config.cpp config/config_transfer.cpp)
target_link_libraries(phasechord_axis PUBLIC phasechord_control)
target_include_directories(phasechord_axis PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# 构建身份只用于前台 info；无 Git 元数据的源码包明确报告 unknown。
set(phasechord_build_revision "unknown")
find_package(Git QUIET)
if(Git_FOUND)
  execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --verify HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE phasechord_git_revision OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET RESULT_VARIABLE phasechord_git_result)
  if(phasechord_git_result EQUAL 0 AND phasechord_git_revision MATCHES "^[0-9a-f]+$")
    string(LENGTH "${phasechord_git_revision}" phasechord_git_length)
    if(phasechord_git_length GREATER_EQUAL 12)
      string(SUBSTRING "${phasechord_git_revision}" 0 12 phasechord_build_revision)
    endif()
  endif()
endif()
set(phasechord_build_type "${CMAKE_BUILD_TYPE}")
if(NOT phasechord_build_type)
  set(phasechord_build_type "unknown")
endif()
set_source_files_properties(motor/axis_observation.cpp PROPERTIES COMPILE_DEFINITIONS
  "PHASECHORD_BUILD_REVISION=\"${phasechord_build_revision}\";PHASECHORD_BUILD_TYPE=\"${phasechord_build_type}\"")
