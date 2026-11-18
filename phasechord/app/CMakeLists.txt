add_library(phasechord_axis STATIC axis_controller.cpp config.cpp config_transfer.cpp)
target_link_libraries(phasechord_axis PUBLIC phasechord_control)
target_include_directories(phasechord_axis PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
