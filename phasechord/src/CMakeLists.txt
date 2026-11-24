add_library(phasechord_control STATIC motor/position_estimator.cpp motor/servo.cpp motor/calibration.cpp)
target_include_directories(phasechord_control PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(phasechord_control PUBLIC cxx_std_17)

add_library(phasechord_axis STATIC motor/axis_controller.cpp config/config.cpp config/config_transfer.cpp)
target_link_libraries(phasechord_axis PUBLIC phasechord_control)
target_include_directories(phasechord_axis PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
