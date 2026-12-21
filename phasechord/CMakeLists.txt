cmake_minimum_required(VERSION 3.22)

# 此文件只在首次生成时创建，后续运行转换器不会覆盖用户修改。

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)


if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()

set(CMAKE_PROJECT_NAME phasechord)

# 导出编译命令，供 clangd 等工具建立索引。
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

project(${CMAKE_PROJECT_NAME})
message("Build type: " ${CMAKE_BUILD_TYPE})

enable_language(C CXX ASM)

add_executable(${CMAKE_PROJECT_NAME})

add_subdirectory(cmake/stm32cubemx)

target_link_directories(${CMAKE_PROJECT_NAME} PRIVATE
)

target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    src/board/g431_io.c
    src/board/measurement.c
    src/board/encoder_spi.c
    src/board/crash_record_g431.c
    src/config/config_flash.c
    src/motor/axis.cpp
    src/motor/axis_command.cpp
    src/communication/console.c
    src/communication/command.c
    src/communication/can.c
    src/communication/can_protocol.c
    src/communication/can_impedance.c
    src/communication/isotp.c
    src/communication/reply_buffer.c
)

add_subdirectory(src)

if(PHASECHORD_AUDIO)
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/communication/audio_stream_wire.c)
endif()

# Debug 和 Release 共用 PWM 提交截止窗口，采集、提交和轴控制均优先优化执行时间。
set_source_files_properties(src/board/g431_io.c src/board/measurement.c src/board/encoder_spi.c PROPERTIES
    COMPILE_OPTIONS "$<$<C_COMPILER_ID:Clang>:-O2>")
set(fast_loop_optimization "$<$<CXX_COMPILER_ID:Clang>:-O2>")
set_source_files_properties(src/motor/axis.cpp PROPERTIES COMPILE_OPTIONS "${fast_loop_optimization}")
set_source_files_properties(src/motor/axis_controller.cpp
    TARGET_DIRECTORY phasechord_axis PROPERTIES COMPILE_OPTIONS "${fast_loop_optimization}")
set_source_files_properties(src/motor/position_estimator.cpp
    TARGET_DIRECTORY phasechord_control PROPERTIES COMPILE_OPTIONS "${fast_loop_optimization}")
set_source_files_properties(src/motor/servo.cpp src/motor/calibration.cpp
    TARGET_DIRECTORY phasechord_control PROPERTIES
    COMPILE_OPTIONS "$<$<AND:$<CONFIG:Release>,$<CXX_COMPILER_ID:Clang>>:-O2>")

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/board
)

target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
)

# 使用 C++ 源文件时，移除错误的 libob.a 隐式链接依赖。
list(REMOVE_ITEM CMAKE_C_IMPLICIT_LINK_LIBRARIES ob)

target_link_libraries(${CMAKE_PROJECT_NAME}
    stm32cubemx
    phasechord_control
    phasechord_axis
)

set(firmware_linker_script "${CMAKE_CURRENT_SOURCE_DIR}/STM32G431xx_FLASH.ld")
target_link_options(${CMAKE_PROJECT_NAME} PRIVATE
    "-T${firmware_linker_script}"
    "LINKER:-Map=phasechord.map"
    "LINKER:--gc-sections"
    "LINKER:--print-memory-usage"
)
set_property(TARGET ${CMAKE_PROJECT_NAME} APPEND PROPERTY LINK_DEPENDS "${firmware_linker_script}")

add_custom_command(TARGET ${CMAKE_PROJECT_NAME} POST_BUILD
    COMMAND "${CMAKE_OBJCOPY}" -O binary "$<TARGET_FILE:${CMAKE_PROJECT_NAME}>"
        "$<TARGET_FILE_DIR:${CMAKE_PROJECT_NAME}>/phasechord.bin"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/phasechord.bin"
    VERBATIM
)
# 即使 ELF 无需重链，切换 preset 后也更新索引；编译失败时保留上一份可用配置。
add_custom_target(firmware_clangd ALL
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/build/clangd"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_BINARY_DIR}/compile_commands.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/build/clangd/compile_commands.json"
    DEPENDS ${CMAKE_PROJECT_NAME}
    VERBATIM
)
