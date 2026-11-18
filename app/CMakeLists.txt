add_library(kami_axis STATIC axis_controller.cpp config.cpp config_transfer.cpp)
target_link_libraries(kami_axis PUBLIC kami_control)
target_include_directories(kami_axis PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
