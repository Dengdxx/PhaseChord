add_library(kami_control STATIC position_estimator.cpp servo.cpp calibration.cpp)
target_include_directories(kami_control PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(kami_control PUBLIC cxx_std_17)
