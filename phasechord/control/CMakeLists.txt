add_library(phasechord_control STATIC position_estimator.cpp servo.cpp calibration.cpp)
target_include_directories(phasechord_control PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(phasechord_control PUBLIC cxx_std_17)
