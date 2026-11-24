cmake_minimum_required(VERSION 3.25)
project(phasechord_desktop LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/QtSdk.cmake)
set(qt_components Widgets SerialPort SerialBus OpenGLWidgets)
if(NOT Qwt_ROOT)
    list(APPEND qt_components PrintSupport Concurrent)
endif()
find_package(Qt6 ${phasechord_qt_version} EXACT CONFIG REQUIRED COMPONENTS ${qt_components})
qt_standard_project_setup()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options($<$<CXX_COMPILER_ID:MSVC>:/utf-8>)

set(Qwt_ROOT "" CACHE PATH "Qwt 6.3.0 installation built with this Qt 6.12.0 kit")
if(Qwt_ROOT)
    # Qwt 的 qmake 安装没有 CMake 包配置。每次按同一安装根查找，避免混用旧产物。
    unset(QWT_INCLUDE_DIR CACHE)
    unset(QWT_LIBRARY CACHE)
    unset(QWT_DLL CACHE)
    find_path(QWT_INCLUDE_DIR qwt_plot.h PATHS "${Qwt_ROOT}"
              PATH_SUFFIXES include include/qwt include/qwt-qt6
              NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH NO_CACHE REQUIRED)
    file(STRINGS "${QWT_INCLUDE_DIR}/qwt_global.h" qwt_version_define
         REGEX "^[ \t]*#[ \t]*define[ \t]+QWT_VERSION[ \t]+")
    if(NOT qwt_version_define MATCHES "^[ \t]*#[ \t]*define[ \t]+QWT_VERSION[ \t]+0x060300([ \t]|$)")
        message(FATAL_ERROR "Qwt 6.3.0 is required. Found '${qwt_version_define}' in ${QWT_INCLUDE_DIR}/qwt_global.h.")
    endif()
    find_library(QWT_LIBRARY NAMES qwt-qt6 qwt PATHS "${Qwt_ROOT}"
                 PATH_SUFFIXES lib lib64 "lib/${CMAKE_LIBRARY_ARCHITECTURE}"
                 NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH NO_CACHE REQUIRED)
    if(WIN32)
        find_file(QWT_DLL qwt.dll PATHS "${Qwt_ROOT}" PATH_SUFFIXES bin lib
                  NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH NO_CACHE REQUIRED)
    endif()
else()
    include(cmake/BuildQwt.cmake)
    phasechord_build_qwt("${CMAKE_BINARY_DIR}/_deps")
endif()
add_library(Qwt::Qwt UNKNOWN IMPORTED)
set_target_properties(Qwt::Qwt PROPERTIES IMPORTED_LOCATION "${QWT_LIBRARY}"
                      INTERFACE_INCLUDE_DIRECTORIES "${QWT_INCLUDE_DIR}")
if(NOT Qwt_ROOT)
    add_dependencies(Qwt::Qwt qwt)
endif()
if(WIN32)
    set_property(TARGET Qwt::Qwt PROPERTY INTERFACE_COMPILE_DEFINITIONS QWT_DLL)
endif()

add_library(wave_data STATIC wave_data.cpp wave_export.cpp wave_stream.cpp)
target_include_directories(wave_data PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(wave_data PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../phasechord")
target_link_libraries(wave_data PUBLIC Qt6::Core)

add_library(workbench_appearance STATIC appearance.cpp)
target_include_directories(workbench_appearance PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(workbench_appearance PUBLIC Qt6::Gui)

add_library(wave_plot STATIC wave_plot.cpp wave_analysis.cpp wave_xy_plot.cpp wave_render.cpp wave_range_editor.cpp)
target_include_directories(wave_plot PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(wave_plot PUBLIC workbench_appearance Qt6::Widgets Qwt::Qwt PRIVATE Qt6::OpenGLWidgets)

set(mcu_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/../phasechord")
add_library(bench_cli STATIC cli/cli.cpp cli/data.cpp cli/mechanics.cpp cli/config.cpp cli/experiment.cpp cli/stages.cpp cli/can_link.cpp commissioning.cpp)
target_include_directories(bench_cli PRIVATE "${mcu_source_dir}")
target_link_libraries(bench_cli PUBLIC wave_data Qt6::SerialPort Qt6::SerialBus)
qt_add_executable(phasechord
    main.cpp
    appearance_color_picker.cpp
    appearance_page.cpp
    commissioning_panel.cpp
    commissioning_panel.hpp
    hardware_guide_page.cpp
    serial_session.cpp
    serial_session.hpp
    wave_page.cpp
    window_controls.cpp
    workbench_frame.cpp
)
target_link_libraries(phasechord PRIVATE bench_cli wave_plot)
function(add_workbench_art target)
    qt_add_resources(${target} ${target}_art PREFIX "/" FILES
        art/workbench.qss art/workbench-custom.qss
        art/chevron.xpm art/chevron-light.xpm art/chevron-dark.xpm
        art/check.xpm art/check-light.xpm art/check-dark.xpm)
endfunction()
add_workbench_art(phasechord)
qt_add_resources(bench_cli ready_hints
    PREFIX "/"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/../host"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/../host/ready-hints.zh.json" "${CMAKE_CURRENT_SOURCE_DIR}/../host/bench-profile.example.json"
)
function(add_wave_demo target)
    qt_add_resources(${target} ${target}_demo
        PREFIX "/"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/demo"
        FILES demo/wave-demo.csv demo/wave-demo-candidate.csv)
endfunction()
add_wave_demo(phasechord)
function(add_hardware_guide_demo target)
    qt_add_resources(${target} ${target}_guide
        PREFIX "/hardware-guide"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/demo/hardware-guide"
        FILES demo/hardware-guide/guide.json demo/hardware-guide/components.json
              demo/hardware-guide/assets/pcb-front.png demo/hardware-guide/assets/pcb-back.png)
endfunction()
add_hardware_guide_demo(phasechord)
if(WIN32)
    target_sources(phasechord PRIVATE workbench.manifest)
    target_link_libraries(phasechord PRIVATE dwmapi)
    add_custom_command(TARGET phasechord POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${QWT_DLL}" "$<TARGET_FILE_DIR:phasechord>")
endif()

include(CTest)
if(BUILD_TESTING)
    foreach(part data export plot analysis xy_plot)
        add_executable(wave_${part}_test tests/wave_${part}_test.cpp)
        add_test(NAME wave_${part} COMMAND wave_${part}_test)
    endforeach()
    target_link_libraries(wave_data_test PRIVATE wave_data)
    target_link_libraries(wave_export_test PRIVATE wave_data)
    target_link_libraries(wave_plot_test PRIVATE wave_plot)
    target_link_libraries(wave_analysis_test PRIVATE wave_plot)
    target_link_libraries(wave_xy_plot_test PRIVATE wave_plot)
    add_executable(wave_page_test tests/wave_page_test.cpp wave_page.cpp)
    target_link_libraries(wave_page_test PRIVATE wave_data wave_plot)
    add_wave_demo(wave_page_test)
    add_test(NAME wave_page COMMAND wave_page_test)
    add_executable(appearance_test
        tests/appearance_test.cpp appearance_color_picker.cpp appearance_page.cpp)
    target_link_libraries(appearance_test PRIVATE wave_data wave_plot)
    add_workbench_art(appearance_test)
    add_wave_demo(appearance_test)
    add_test(NAME appearance COMMAND appearance_test)
    add_test(NAME workbench_cli COMMAND phasechord --cli list)
    add_executable(native_bench_test tests/native_bench_test.cpp)
    target_link_libraries(native_bench_test PRIVATE bench_cli)
    add_test(NAME native_bench COMMAND native_bench_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/config-v2.hex")
    add_test(NAME bench_stages COMMAND native_bench_test --stages)
    set_tests_properties(bench_stages PROPERTIES
        ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1"
        FAIL_REGULAR_EXPRESSION "QCommandLineParser: option not expecting values")
    add_executable(mechanics_test tests/mechanics_test.cpp)
    target_link_libraries(mechanics_test PRIVATE bench_cli)
    add_test(NAME identify_mechanics COMMAND mechanics_test "$<TARGET_FILE:phasechord>")
    add_executable(config_workflow_test tests/config_workflow_test.cpp "${mcu_source_dir}/app/config.cpp" "${mcu_source_dir}/app/config_transfer.cpp")
    target_include_directories(config_workflow_test PRIVATE "${mcu_source_dir}")
    target_link_libraries(config_workflow_test PRIVATE bench_cli)
    add_test(NAME config_workflow COMMAND config_workflow_test "$<TARGET_FILE:phasechord>")
    add_executable(cli_regression_test tests/cli_regression_test.cpp)
    target_link_libraries(cli_regression_test PRIVATE bench_cli)
    add_test(NAME cli_regressions COMMAND cli_regression_test)
    add_executable(commissioning_test tests/commissioning_test.cpp)
    target_link_libraries(commissioning_test PRIVATE bench_cli)
    add_test(NAME commissioning COMMAND commissioning_test)
    add_executable(hardware_guide_test tests/hardware_guide_test.cpp hardware_guide_page.cpp)
    target_include_directories(hardware_guide_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(hardware_guide_test PRIVATE Qt6::Widgets)
    add_hardware_guide_demo(hardware_guide_test)
    add_test(NAME hardware_guide COMMAND hardware_guide_test)
    set_tests_properties(workbench_cli PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=no-gui"
                         PASS_REGULAR_EXPRESSION "P6")
    add_test(NAME workbench_gui_wave COMMAND phasechord --gui wave --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/wave-entry.png")
    add_test(NAME workbench_gui_appearance COMMAND phasechord --gui appearance --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/appearance-entry.png")
    add_test(NAME workbench_gui_guide COMMAND phasechord --gui guide --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/guide-entry.png")
    set_tests_properties(wave_plot wave_analysis wave_xy_plot wave_page appearance hardware_guide
        workbench_gui_wave workbench_gui_appearance workbench_gui_guide PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        get_filename_component(qwt_bin "${QWT_DLL}" DIRECTORY)
        add_executable(wave_render_test tests/wave_render_test.cpp)
        target_link_libraries(wave_render_test PRIVATE wave_plot Qt6::OpenGLWidgets)
        add_test(NAME wave_render_fallback COMMAND wave_render_test)
        # Windows GUI 日志默认送往调试器，显式写 stderr 才能让 CTest 保留失败原因。
        set_tests_properties(wave_render_fallback PROPERTIES
            ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1;QT_QPA_PLATFORM=windows;QT_WIDGETS_RHI=1;QT_WIDGETS_RHI_BACKEND=d3d11"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${qwt_bin}"
            SKIP_RETURN_CODE 77
            # 覆盖基线子进程、回退绘制及 Windows 驱动启动，不能短于内层等待预算。
            TIMEOUT 35)
        add_test(NAME wave_render_startup_budget COMMAND wave_render_test --startup-budget)
        set_tests_properties(wave_render_startup_budget PROPERTIES
            ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${qwt_bin}"
            TIMEOUT 20)
        set_tests_properties(wave_data wave_export wave_plot wave_analysis wave_xy_plot wave_page appearance workbench_cli native_bench bench_stages identify_mechanics config_workflow cli_regressions commissioning hardware_guide
            workbench_gui_wave workbench_gui_appearance workbench_gui_guide PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${qwt_bin}")
    endif()
endif()
