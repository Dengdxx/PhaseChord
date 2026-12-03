cmake_minimum_required(VERSION 3.25)
include(cmake/MsvcEnvironment.cmake)
option(PHASECHORD_RELEASE "构建用于分发的工作台" OFF)
if(PHASECHORD_RELEASE AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux"
   AND NOT DEFINED CMAKE_CXX_COMPILER AND NOT CMAKE_TOOLCHAIN_FILE)
    find_program(CMAKE_CXX_COMPILER NAMES clang++-23 REQUIRED)
endif()
project(phasechord_desktop LANGUAGES CXX)
phasechord_configure_msvc_environment()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(PHASECHORD_RELEASE AND NOT (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    message(FATAL_ERROR "Desktop Release currently supports Windows and Linux only.")
endif()
if(PHASECHORD_RELEASE AND WIN32)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR "Desktop Release requires the x64 MSVC toolchain.")
    endif()
    set(phasechord_static_qt ON)
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
elseif(PHASECHORD_RELEASE AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    message(FATAL_ERROR "The Linux AppImage currently supports x86-64 only.")
elseif(PHASECHORD_RELEASE)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_CXX_COMPILER_VERSION MATCHES "^23\\.")
        message(FATAL_ERROR "Linux Desktop Release requires LLVM 23; reconfigure with --fresh after changing compilers.")
    endif()
    find_program(phasechord_lld NAMES ld.lld-23 REQUIRED)
    find_program(phasechord_llvm_ar NAMES llvm-ar-23 REQUIRED)
    find_program(phasechord_llvm_ranlib NAMES llvm-ranlib-23 REQUIRED)
    set(CMAKE_AR "${phasechord_llvm_ar}")
    set(CMAKE_RANLIB "${phasechord_llvm_ranlib}")
    # CMake 的 Clang IPO 默认使用 Thin LTO；发布版明确使用 Full LTO。
    add_compile_options(-flto=full)
    add_link_options(-flto=full "--ld-path=${phasechord_lld}")
endif()

include(cmake/QtSdk.cmake)
set(qt_components Widgets SerialPort SerialBus OpenGLWidgets Network)
if(NOT Qwt_ROOT OR phasechord_static_qt)
    list(APPEND qt_components PrintSupport Concurrent)
endif()
find_package(Qt6 ${phasechord_qt_version} EXACT CONFIG REQUIRED COMPONENTS ${qt_components})
if(phasechord_static_qt)
    get_target_property(qt_core_type Qt6::Core TYPE)
    if(NOT qt_core_type STREQUAL "STATIC_LIBRARY")
        message(FATAL_ERROR "Set Qt6_DIR or CMAKE_PREFIX_PATH to Qt built with -static -static-runtime.")
    endif()
endif()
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
    set(qwt_names qwt-qt6 qwt)
    if(WIN32 AND CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(qwt_names qwtd)
    endif()
    find_library(QWT_LIBRARY NAMES ${qwt_names} PATHS "${Qwt_ROOT}"
                 PATH_SUFFIXES lib lib64 "lib/${CMAKE_LIBRARY_ARCHITECTURE}"
                 NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH NO_CACHE REQUIRED)
    set(QWT_LICENSE "${Qwt_ROOT}/COPYING")
    if(WIN32 AND NOT phasechord_static_qt)
        list(POP_BACK qwt_names qwt_name)
        find_file(QWT_DLL "${qwt_name}.dll" PATHS "${Qwt_ROOT}" PATH_SUFFIXES bin lib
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
if(phasechord_static_qt)
    set_property(TARGET Qwt::Qwt PROPERTY INTERFACE_LINK_LIBRARIES "Qt6::PrintSupport;Qt6::Concurrent")
elseif(WIN32)
    set_property(TARGET Qwt::Qwt PROPERTY INTERFACE_COMPILE_DEFINITIONS QWT_DLL)
endif()

add_library(wave_data STATIC src/wave/wave_data.cpp src/wave/wave_export.cpp src/wave/wave_stream.cpp)
target_include_directories(wave_data PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(wave_data PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../phasechord/src")
target_link_libraries(wave_data PUBLIC Qt6::Core)

add_library(guide_data STATIC src/hardware_guide/guide_catalog.cpp src/hardware_guide/guide_session.cpp src/hardware_guide/guide_saved_configuration.cpp src/hardware_guide/guide_execution_limits.cpp)
target_include_directories(guide_data PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(guide_data PUBLIC Qt6::Core)
qt_add_resources(guide_data guide_data_resources
    PREFIX "/guide-data"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets/hardware_guide"
    FILES assets/hardware_guide/guide.json assets/hardware_guide/components.json
          assets/hardware_guide/tasks.json assets/hardware_guide/approval.example.json
          assets/hardware_guide/navigation.json)

add_library(motor_profiles STATIC src/motor_profile/motor_profile.cpp)
target_include_directories(motor_profiles PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(motor_profiles PUBLIC Qt6::Core)
qt_add_resources(motor_profiles motor_profile_examples
    PREFIX "/motor-profiles"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets/motor_profiles"
    FILES assets/motor_profiles/2804-a0.json)

add_library(workbench_appearance STATIC src/appearance/appearance.cpp)
target_include_directories(workbench_appearance PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(workbench_appearance PUBLIC Qt6::Gui)

add_library(motor_profile_ui STATIC src/motor_profile/motor_profile_page.cpp)
target_link_libraries(motor_profile_ui PUBLIC motor_profiles workbench_appearance workbench_scale Qt6::Widgets)

add_library(wave_plot STATIC src/wave/wave_plot.cpp src/wave/wave_analysis.cpp src/wave/wave_xy_plot.cpp src/wave/wave_render.cpp src/wave/wave_range_editor.cpp)
target_include_directories(wave_plot PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(wave_plot PUBLIC workbench_appearance Qt6::Widgets Qwt::Qwt PRIVATE Qt6::OpenGLWidgets)

add_library(workbench_scale STATIC src/shell/proportional_ui.cpp src/shell/proportional_ui.hpp)
target_include_directories(workbench_scale PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(workbench_scale PUBLIC Qt6::Widgets)

set(mcu_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/../phasechord/src")
set_source_files_properties("${mcu_source_dir}/communication/isotp.c" PROPERTIES LANGUAGE CXX)
add_library(bench_cli STATIC
    src/cli/cli.cpp src/cli/guide_commands.cpp src/cli/data.cpp src/cli/mechanics.cpp
    src/cli/config.cpp src/cli/experiment.cpp src/cli/stages.cpp src/cli/can_link.cpp
    src/device/can_transport.hpp src/device/can_transport.cpp
    src/device/can_isotp.hpp src/device/can_isotp.cpp
    src/device/gui_proxy.hpp src/device/gui_proxy.cpp
    "${mcu_source_dir}/communication/isotp.c"
    src/commissioning/commissioning.cpp src/hardware_guide/task_execution.cpp src/hardware_guide/guide_workflow.cpp)
target_include_directories(bench_cli PUBLIC "${mcu_source_dir}")
target_link_libraries(bench_cli PUBLIC guide_data wave_data Qt6::SerialPort Qt6::SerialBus Qt6::Network)
add_library(workbench_guide STATIC
    src/hardware_guide/hardware_guide_page.cpp
    src/hardware_guide/guide_daily_panel.cpp
    src/hardware_guide/guide_calibration_panel.cpp
    src/hardware_guide/guide_library_panel.cpp
    src/hardware_guide/guide_spin_panel.cpp
    src/hardware_guide/guide_spin_panel.hpp
    src/hardware_guide/guide_spin_session.cpp
    src/hardware_guide/guide_spin_session.hpp)
target_link_libraries(workbench_guide PUBLIC bench_cli workbench_appearance wave_plot workbench_scale Qt6::Widgets)
qt_add_executable(phasechord
    src/main.cpp
    src/appearance/appearance_color_picker.cpp
    src/appearance/appearance_page.cpp
    src/device/serial_session.cpp
    src/device/serial_session.hpp
    src/wave/wave_page.cpp
    src/shell/window_controls.cpp
    src/shell/workbench_frame.cpp
)
target_link_libraries(phasechord PRIVATE workbench_guide wave_plot motor_profile_ui)
function(add_workbench_art target)
    qt_add_resources(${target} ${target}_art
        PREFIX "/art"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets/appearance"
        FILES assets/appearance/workbench.qss assets/appearance/workbench-custom.qss
              assets/appearance/chevron.xpm assets/appearance/chevron-light.xpm assets/appearance/chevron-dark.xpm
              assets/appearance/chevron-up.xpm assets/appearance/chevron-up-light.xpm assets/appearance/chevron-up-dark.xpm
              assets/appearance/check.xpm assets/appearance/check-light.xpm assets/appearance/check-dark.xpm)
endfunction()
add_workbench_art(phasechord)
set_source_files_properties(assets/bench/ready-hints.zh.json PROPERTIES QT_RESOURCE_ALIAS "ready-hints.zh.json")
set_source_files_properties(examples/bench-profile.example.json PROPERTIES QT_RESOURCE_ALIAS "bench-profile.example.json")
qt_add_resources(bench_cli ready_hints
    PREFIX "/"
    FILES assets/bench/ready-hints.zh.json examples/bench-profile.example.json
)
function(add_wave_demo target)
    qt_add_resources(${target} ${target}_demo
        PREFIX "/"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets/wave"
        FILES assets/wave/wave-demo.csv assets/wave/wave-demo-candidate.csv)
endfunction()
add_wave_demo(phasechord)
function(add_hardware_guide_demo target)
    set_source_files_properties(assets/hardware_guide/pcb-front.png PROPERTIES QT_RESOURCE_ALIAS "assets/pcb-front.png")
    set_source_files_properties(assets/hardware_guide/pcb-back.png PROPERTIES QT_RESOURCE_ALIAS "assets/pcb-back.png")
    qt_add_resources(${target} ${target}_guide
        PREFIX "/hardware-guide"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets/hardware_guide"
        FILES assets/hardware_guide/guide.json assets/hardware_guide/components.json
              assets/hardware_guide/pcb-front.png assets/hardware_guide/pcb-back.png)
endfunction()
add_hardware_guide_demo(phasechord)
include(CTest)
if(WIN32)
    target_sources(phasechord PRIVATE assets/workbench.manifest)
    target_link_libraries(phasechord PRIVATE dwmapi)
    if(phasechord_static_qt)
        if(NOT TARGET Qt6::PeakCanBusPlugin)
            message(FATAL_ERROR "Desktop Release requires Qt built with the PeakCAN plugin.")
        endif()
        qt_import_plugins(phasechord INCLUDE Qt6::QWindowsIntegrationPlugin Qt6::PeakCanBusPlugin)
    else()
        if(BUILD_TESTING)
            set(qt_test_plugins --include-plugins qoffscreen)
        endif()
        add_custom_command(TARGET phasechord POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${QWT_DLL}" "$<TARGET_FILE_DIR:phasechord>"
            COMMAND Qt6::windeployqt --no-translations --no-compiler-runtime ${qt_test_plugins}
                    "$<TARGET_FILE:phasechord>"
            VERBATIM)
    endif()
endif()

if(PHASECHORD_RELEASE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(PHASECHORD_BASH bash REQUIRED)
    find_program(PHASECHORD_PATCHELF patchelf REQUIRED)
    get_filename_component(qt_sdk "${Qt6_DIR}/../../.." ABSOLUTE)
    set(packaging "${CMAKE_CURRENT_SOURCE_DIR}/packaging")
    set(appimage "${CMAKE_CURRENT_BINARY_DIR}/phasechord-linux-x86_64.AppImage")
    add_custom_command(OUTPUT "${appimage}"
        COMMAND "${PHASECHORD_BASH}" "${packaging}/appimage.sh"
                "$<TARGET_FILE:phasechord>" "${appimage}" "${qt_sdk}" "${QWT_LICENSE}" "${PHASECHORD_PATCHELF}"
        DEPENDS phasechord "${packaging}/appimage.sh" "${packaging}/AppRun"
                "${packaging}/org.phasechord.Workbench.desktop" "${packaging}/org.phasechord.Workbench.svg"
        VERBATIM)
    add_custom_target(phasechord_appimage ALL DEPENDS "${appimage}")
endif()

if(BUILD_TESTING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(motor_profile_page_test tests/motor_profile/motor_profile_page_test.cpp)
    target_link_libraries(motor_profile_page_test PRIVATE motor_profile_ui)
    add_workbench_art(motor_profile_page_test)
    add_test(NAME motor_profile_page COMMAND motor_profile_page_test)
    set_tests_properties(motor_profile_page PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        set_tests_properties(motor_profile_page PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_executable(motor_profile_test tests/motor_profile/motor_profile_test.cpp)
    target_link_libraries(motor_profile_test PRIVATE motor_profiles)
    add_test(NAME motor_profile COMMAND motor_profile_test)
    if(WIN32)
        set_tests_properties(motor_profile PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_test(NAME desktop_incremental_build
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/incremental_build_test.py"
                --compiler "${CMAKE_CXX_COMPILER}")
    add_test(NAME firmware_retest
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/retest_test.py")
    set_tests_properties(firmware_retest PROPERTIES
        ENVIRONMENT "PHASECHORD_CLI=$<TARGET_FILE:phasechord>;QT_QPA_PLATFORM=offscreen")
    foreach(part data export plot analysis xy_plot)
        add_executable(wave_${part}_test tests/wave/wave_${part}_test.cpp)
        add_test(NAME wave_${part} COMMAND wave_${part}_test)
    endforeach()
    target_link_libraries(wave_data_test PRIVATE wave_data)
    target_link_libraries(wave_export_test PRIVATE wave_data)
    target_link_libraries(wave_plot_test PRIVATE wave_plot)
    target_link_libraries(wave_analysis_test PRIVATE wave_plot)
    target_link_libraries(wave_xy_plot_test PRIVATE wave_plot)
    add_executable(wave_page_test tests/wave/wave_page_test.cpp src/wave/wave_page.cpp)
    target_link_libraries(wave_page_test PRIVATE wave_data wave_plot)
    add_wave_demo(wave_page_test)
    add_test(NAME wave_page COMMAND wave_page_test)
    add_executable(appearance_test
        tests/appearance/appearance_test.cpp src/appearance/appearance_color_picker.cpp src/appearance/appearance_page.cpp)
    target_link_libraries(appearance_test PRIVATE wave_data wave_plot workbench_scale)
    add_workbench_art(appearance_test)
    add_wave_demo(appearance_test)
    add_test(NAME appearance COMMAND appearance_test)
    add_test(NAME workbench_cli COMMAND phasechord --cli list)
    add_executable(native_bench_test tests/cli/native_bench_test.cpp)
    target_link_libraries(native_bench_test PRIVATE bench_cli)
    add_test(NAME native_bench COMMAND native_bench_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/fixtures/config-v2.hex")
    add_test(NAME bench_stages COMMAND native_bench_test --stages)
    foreach(trial zero-noise handturn pwm fault saturation controlled-stop position-hold position-move velocity mode-switch torque-ff compensation rate-step can-load can-watchdog)
        add_test(NAME bench_trial_${trial} COMMAND native_bench_test --single ${trial})
        if(WIN32)
            get_filename_component(trial_qwt_bin "${QWT_DLL}" DIRECTORY)
            set_tests_properties(bench_trial_${trial} PROPERTIES ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${trial_qwt_bin}")
        endif()
    endforeach()
    foreach(event_trial pwm position-move)
        add_test(NAME bench_trace_events_${event_trial} COMMAND native_bench_test --events ${event_trial})
        if(WIN32)
            set_tests_properties(bench_trace_events_${event_trial} PROPERTIES ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${trial_qwt_bin}")
        endif()
    endforeach()
    add_test(NAME bench_external_trace_evidence COMMAND native_bench_test --external-trace)
    add_test(NAME bench_velocity_reference COMMAND native_bench_test --velocity-evidence)
    if(WIN32)
        set_tests_properties(bench_external_trace_evidence bench_velocity_reference PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${trial_qwt_bin}")
    endif()
    set_tests_properties(bench_stages PROPERTIES
        ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1"
        FAIL_REGULAR_EXPRESSION "QCommandLineParser: option not expecting values")
    add_executable(mechanics_test tests/cli/mechanics_test.cpp)
    target_link_libraries(mechanics_test PRIVATE bench_cli)
    add_test(NAME identify_mechanics COMMAND mechanics_test "$<TARGET_FILE:phasechord>")
    add_executable(config_workflow_test tests/cli/config_workflow_test.cpp "${mcu_source_dir}/config/config.cpp" "${mcu_source_dir}/config/config_transfer.cpp")
    target_include_directories(config_workflow_test PRIVATE "${mcu_source_dir}")
    target_link_libraries(config_workflow_test PRIVATE bench_cli)
    add_test(NAME config_workflow COMMAND config_workflow_test "$<TARGET_FILE:phasechord>")
    add_executable(cli_regression_test tests/cli/cli_regression_test.cpp)
    target_link_libraries(cli_regression_test PRIVATE bench_cli)
    add_test(NAME cli_regressions COMMAND cli_regression_test)
    add_executable(can_isotp_test
        tests/device/can_isotp_test.cpp
        src/device/serial_session.cpp
        src/device/serial_session.hpp
        "${mcu_source_dir}/config/config.cpp"
        "${mcu_source_dir}/config/config_transfer.cpp")
    target_include_directories(can_isotp_test PRIVATE "${mcu_source_dir}")
    target_link_libraries(can_isotp_test PRIVATE bench_cli)
    add_test(NAME can_isotp COMMAND can_isotp_test)
    add_executable(gui_proxy_test
        tests/device/gui_proxy_test.cpp
        src/device/serial_session.cpp
        src/device/serial_session.hpp
        "${mcu_source_dir}/config/config.cpp"
        "${mcu_source_dir}/config/config_transfer.cpp")
    target_include_directories(gui_proxy_test PRIVATE "${mcu_source_dir}")
    target_link_libraries(gui_proxy_test PRIVATE bench_cli)
    add_test(NAME gui_proxy COMMAND gui_proxy_test)
    add_executable(guide_workflow_test tests/hardware_guide/guide_workflow_test.cpp "${mcu_source_dir}/config/config.cpp" "${mcu_source_dir}/config/config_transfer.cpp")
    target_include_directories(guide_workflow_test PRIVATE "${mcu_source_dir}")
    target_link_libraries(guide_workflow_test PRIVATE bench_cli)
    add_test(NAME guide_workflow COMMAND guide_workflow_test)
    foreach(guide_case parameters raw-checks fault-stop save trajectory cal-cancel comparison-duration budget inspection status-evidence firmware limits readonly)
        add_test(NAME guide_workflow_${guide_case} COMMAND guide_workflow_test --${guide_case})
    endforeach()
    add_executable(guide_commands_test tests/cli/guide_commands_test.cpp "${mcu_source_dir}/config/config.cpp" "${mcu_source_dir}/config/config_transfer.cpp")
    target_include_directories(guide_commands_test PRIVATE "${mcu_source_dir}")
    target_link_libraries(guide_commands_test PRIVATE bench_cli)
    add_test(NAME guide_commands COMMAND guide_commands_test)
    add_test(NAME guide_commands_save COMMAND guide_commands_test --save)
    add_test(NAME guide_commands_recovery COMMAND guide_commands_test --recovery)
    add_executable(task_execution_test tests/hardware_guide/task_execution_test.cpp)
    target_link_libraries(task_execution_test PRIVATE bench_cli)
    add_test(NAME task_execution COMMAND task_execution_test)
    add_executable(commissioning_test tests/commissioning/commissioning_test.cpp)
    target_link_libraries(commissioning_test PRIVATE bench_cli)
    add_test(NAME commissioning COMMAND commissioning_test)
    add_executable(guide_model_test tests/hardware_guide/guide_model_test.cpp)
    target_link_libraries(guide_model_test PRIVATE guide_data)
    add_test(NAME guide_model COMMAND guide_model_test)
    add_test(NAME guide_model_approval COMMAND guide_model_test --approval)
    add_test(NAME guide_model_recovery COMMAND guide_model_test --recovery)
    add_test(NAME guide_model_swap COMMAND guide_model_test --swap)
    add_test(NAME guide_model_protection COMMAND guide_model_test --protection)
    add_test(NAME guide_model_acceptance COMMAND guide_model_test --acceptance)
    add_executable(hardware_guide_test tests/hardware_guide/hardware_guide_test.cpp)
    target_include_directories(hardware_guide_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(hardware_guide_test PRIVATE workbench_guide)
    add_hardware_guide_demo(hardware_guide_test)
    add_test(NAME hardware_guide COMMAND hardware_guide_test)
    add_executable(hardware_guide_flow_test tests/hardware_guide/hardware_guide_flow_test.cpp)
    target_include_directories(hardware_guide_flow_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(hardware_guide_flow_test PRIVATE workbench_guide)
    add_hardware_guide_demo(hardware_guide_flow_test)
    add_test(NAME hardware_guide_flow COMMAND hardware_guide_flow_test)
    add_executable(guide_daily_panel_test tests/hardware_guide/guide_daily_panel_test.cpp)
    target_link_libraries(guide_daily_panel_test PRIVATE workbench_guide)
    add_hardware_guide_demo(guide_daily_panel_test)
    add_test(NAME guide_daily_panel COMMAND guide_daily_panel_test)
    set_tests_properties(guide_daily_panel PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(guide_spin_test tests/hardware_guide/guide_spin_test.cpp)
    target_include_directories(guide_spin_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(guide_spin_test PRIVATE workbench_guide)
    add_hardware_guide_demo(guide_spin_test)
    add_test(NAME guide_spin COMMAND guide_spin_test)
    set_tests_properties(guide_spin PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(proportional_ui_test tests/shell/proportional_ui_test.cpp)
    target_link_libraries(proportional_ui_test PRIVATE workbench_scale)
    add_test(NAME proportional_ui COMMAND proportional_ui_test)
    set_tests_properties(proportional_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(spin_control_render_test tests/shell/spin_control_render_test.cpp)
    target_link_libraries(spin_control_render_test PRIVATE workbench_scale workbench_appearance Qt6::Widgets)
    add_workbench_art(spin_control_render_test)
    add_test(NAME spin_control_render COMMAND spin_control_render_test)
    set_tests_properties(spin_control_render PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(hardware_guide_confirmation_test tests/hardware_guide/hardware_guide_confirmation_test.cpp "${mcu_source_dir}/config/config.cpp" "${mcu_source_dir}/config/config_transfer.cpp")
    target_include_directories(hardware_guide_confirmation_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${mcu_source_dir}")
    target_link_libraries(hardware_guide_confirmation_test PRIVATE workbench_guide)
    add_hardware_guide_demo(hardware_guide_confirmation_test)
    add_test(NAME hardware_guide_confirmation COMMAND hardware_guide_confirmation_test)
    get_target_property(recovery_workbench_sources phasechord SOURCES)
    list(FILTER recovery_workbench_sources INCLUDE REGEX "^src/")
    list(REMOVE_ITEM recovery_workbench_sources src/main.cpp)
    add_executable(hardware_guide_recovery_test tests/hardware_guide/hardware_guide_recovery_test.cpp ${recovery_workbench_sources})
    target_link_libraries(hardware_guide_recovery_test PRIVATE workbench_guide wave_plot motor_profile_ui)
    if(WIN32)
        target_link_libraries(hardware_guide_recovery_test PRIVATE dwmapi)
    endif()
    add_workbench_art(hardware_guide_recovery_test)
    add_wave_demo(hardware_guide_recovery_test)
    add_hardware_guide_demo(hardware_guide_recovery_test)
    add_test(NAME hardware_guide_recovery COMMAND hardware_guide_recovery_test)
    add_test(NAME guide_calibration COMMAND hardware_guide_recovery_test calibration)
    set_tests_properties(hardware_guide_recovery guide_calibration PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(workbench_layout_test tests/shell/workbench_layout_test.cpp ${recovery_workbench_sources})
    target_link_libraries(workbench_layout_test PRIVATE workbench_guide wave_plot motor_profile_ui)
    if(WIN32)
        target_link_libraries(workbench_layout_test PRIVATE dwmapi)
    endif()
    add_workbench_art(workbench_layout_test)
    add_wave_demo(workbench_layout_test)
    add_hardware_guide_demo(workbench_layout_test)
    add_test(NAME workbench_layout COMMAND workbench_layout_test)
    add_test(NAME workbench_layout_performance COMMAND workbench_layout_test --performance)
    set_tests_properties(workbench_layout workbench_layout_performance PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    set_tests_properties(workbench_cli PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=no-gui"
                         PASS_REGULAR_EXPRESSION "P6")
    add_test(NAME workbench_gui_wave COMMAND phasechord --gui wave --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/wave-entry.png")
    add_test(NAME workbench_gui_appearance COMMAND phasechord --gui appearance --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/appearance-entry.png")
    add_test(NAME workbench_gui_guide COMMAND phasechord --gui guide --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/guide-entry.png")
    set_tests_properties(wave_plot wave_analysis wave_xy_plot wave_page appearance hardware_guide hardware_guide_flow hardware_guide_confirmation
        workbench_gui_wave workbench_gui_appearance workbench_gui_guide PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        if(NOT phasechord_static_qt)
            get_filename_component(qwt_bin "${QWT_DLL}" DIRECTORY)
            set(test_dll_paths "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${qwt_bin}")
        endif()
        set_tests_properties(firmware_retest PROPERTIES ENVIRONMENT_MODIFICATION "${test_dll_paths}")
        add_executable(wave_render_test tests/wave/wave_render_test.cpp)
        target_link_libraries(wave_render_test PRIVATE wave_plot Qt6::OpenGLWidgets)
        add_test(NAME wave_render_fallback COMMAND wave_render_test)
        # Windows GUI 日志默认送往调试器，显式写 stderr 才能让 CTest 保留失败原因。
        set_tests_properties(wave_render_fallback PROPERTIES
            ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1;QT_QPA_PLATFORM=windows;QT_WIDGETS_RHI=1;QT_WIDGETS_RHI_BACKEND=d3d11"
            ENVIRONMENT_MODIFICATION "${test_dll_paths}"
            SKIP_RETURN_CODE 77
            # 覆盖基线子进程、回退绘制及 Windows 驱动启动，不能短于内层等待预算。
            TIMEOUT 35)
        add_test(NAME wave_render_startup_budget COMMAND wave_render_test --startup-budget)
        set_tests_properties(wave_render_startup_budget PROPERTIES
            ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1"
            ENVIRONMENT_MODIFICATION "${test_dll_paths}"
            TIMEOUT 20)
        set_tests_properties(guide_daily_panel guide_spin proportional_ui spin_control_render wave_data wave_export wave_plot wave_analysis wave_xy_plot wave_page appearance workbench_cli native_bench bench_stages identify_mechanics config_workflow cli_regressions can_isotp gui_proxy commissioning task_execution guide_commands guide_commands_save guide_commands_recovery guide_workflow guide_workflow_parameters guide_workflow_raw-checks guide_workflow_fault-stop guide_workflow_save guide_workflow_trajectory guide_workflow_cal-cancel guide_workflow_comparison-duration guide_workflow_budget guide_workflow_inspection guide_workflow_status-evidence guide_workflow_firmware guide_workflow_limits guide_workflow_readonly hardware_guide hardware_guide_flow hardware_guide_confirmation hardware_guide_recovery guide_model guide_model_approval guide_model_recovery guide_model_swap guide_model_protection guide_model_acceptance
            guide_calibration workbench_gui_wave workbench_gui_appearance workbench_gui_guide workbench_layout workbench_layout_performance PROPERTIES
            ENVIRONMENT_MODIFICATION "${test_dll_paths}")
    endif()
endif()
