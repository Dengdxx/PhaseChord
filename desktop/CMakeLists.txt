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
    # 替换为 /O1 并配合 /GL + /LTCG + /OPT:REF,ICF 压缩静态分发体积。
    string(REPLACE "/O2" "/O1" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
    string(REPLACE "/Ob2" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
    add_compile_options(/Gw /Gy /GL)
    add_link_options(/OPT:REF /OPT:ICF /LTCG)
    set(CMAKE_STATIC_LINKER_FLAGS_RELEASE "${CMAKE_STATIC_LINKER_FLAGS_RELEASE} /LTCG")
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
find_package(Qt6 ${phasechord_qt_version} EXACT CONFIG REQUIRED COMPONENTS
    Gui Qml Quick QuickControls2 QuickControls2Basic QuickLayouts QuickShapes
    SerialPort SerialBus Network)
if(NOT WIN32)
    find_package(Qt6 ${phasechord_qt_version} EXACT CONFIG REQUIRED COMPONENTS GuiPrivate)
endif()
if(phasechord_static_qt)
    get_target_property(qt_core_type Qt6::Core TYPE)
    if(NOT qt_core_type STREQUAL "STATIC_LIBRARY")
        message(FATAL_ERROR "Set Qt6_DIR or CMAKE_PREFIX_PATH to Qt built with -static -static-runtime.")
    endif()
endif()
qt_standard_project_setup(REQUIRES 6.12)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options($<$<CXX_COMPILER_ID:MSVC>:/utf-8>)

add_library(wave_data STATIC src/wave/wave_data.cpp src/wave/wave_export.cpp)
target_include_directories(wave_data PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(wave_data PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../phasechord/src")
target_link_libraries(wave_data PUBLIC Qt6::Core)

add_library(guide_data STATIC src/hardware_guide/guide_catalog.cpp src/hardware_guide/guide_saved_configuration.cpp)
target_include_directories(guide_data PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(guide_data PUBLIC Qt6::Core)
qt_add_resources(guide_data guide_data_resources
    PREFIX "/guide-data"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets/hardware_guide"
    FILES assets/hardware_guide/guide.json assets/hardware_guide/components.json
          assets/hardware_guide/tasks.json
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

set(mcu_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/../phasechord/src")
add_library(mcu_config STATIC
    "${mcu_source_dir}/config/config.cpp"
    "${mcu_source_dir}/config/config_transfer.cpp")
target_include_directories(mcu_config PUBLIC "${mcu_source_dir}")
set_source_files_properties("${mcu_source_dir}/communication/isotp.c" PROPERTIES LANGUAGE CXX)
set_source_files_properties("${mcu_source_dir}/communication/audio_stream_wire.c" PROPERTIES LANGUAGE CXX)
add_library(bench_cli STATIC
    src/cli/cli.cpp src/cli/cli_commands.hpp src/cli/cli_commands.cpp
    src/cli/data.cpp src/cli/mechanics.cpp src/cli/calibration_quality.cpp
    src/cli/config.cpp src/cli/experiment.cpp src/cli/stages.cpp src/cli/can_link.cpp
    src/cli/load_identification.cpp
    src/audio/audio_processor.hpp src/audio/audio_processor.cpp
    src/device/can_transport.hpp src/device/can_transport.cpp
    src/device/can_isotp.hpp src/device/can_isotp.cpp
    src/device/gui_proxy.hpp src/device/gui_proxy.cpp
    src/device/simulated_ram_parameters.hpp src/device/simulated_ram_parameters.cpp
    src/device/simulated_board.hpp src/device/simulated_board.cpp
    "${mcu_source_dir}/communication/isotp.c"
    "${mcu_source_dir}/communication/audio_stream_wire.c"
    src/commissioning/commissioning.cpp
    src/commissioning/parameter_identification.cpp
    src/hardware_guide/task_execution.cpp)
target_include_directories(bench_cli PUBLIC "${mcu_source_dir}")
target_link_libraries(bench_cli PUBLIC guide_data wave_data Qt6::SerialPort Qt6::SerialBus Qt6::Network)
if(WIN32)
    target_link_libraries(bench_cli PRIVATE mfplat mfreadwrite mfuuid ole32 winmm)
elseif(NOT PHASECHORD_RELEASE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(PHASECHORD_LIBAV QUIET IMPORTED_TARGET libavformat libavcodec libavutil)
        if(PHASECHORD_LIBAV_FOUND)
            target_link_libraries(bench_cli PRIVATE PkgConfig::PHASECHORD_LIBAV)
            target_compile_definitions(bench_cli PRIVATE PHASECHORD_HAVE_LIBAV=1)
        endif()
    endif()
endif()
set_source_files_properties(assets/bench/ready-hints.zh.json PROPERTIES QT_RESOURCE_ALIAS "ready-hints.zh.json")
set_source_files_properties(examples/bench-profile.example.json PROPERTIES QT_RESOURCE_ALIAS "bench-profile.example.json")
qt_add_resources(bench_cli ready_hints
    PREFIX "/"
    FILES assets/bench/ready-hints.zh.json examples/bench-profile.example.json
)

add_library(device_session STATIC
    src/device/serial_session.hpp
    src/device/serial_session.cpp)
target_include_directories(device_session PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(device_session PUBLIC bench_cli)

set(workbench_qml_files
    qml/Main.qml
    qml/components/NavRail.qml
    qml/components/NoticeStrip.qml
    qml/components/PcAnalysisPlot.qml
    qml/components/PcBadge.qml
    qml/components/PcButton.qml
    qml/components/PcCard.qml
    qml/components/PcCheckBox.qml
    qml/components/PcComboBox.qml
    qml/components/PcDialog.qml
    qml/components/PcDivider.qml
    qml/components/PcKpiCard.qml
    qml/components/PcLink.qml
    qml/components/PcProgressBar.qml
    qml/components/PcRangeDialog.qml
    qml/components/PcSlider.qml
    qml/components/PcSpinField.qml
    qml/components/PcTextField.qml
    qml/components/PcWavePlot.qml
    qml/components/PcXyPlot.qml
    qml/components/ShellDialogs.qml
    qml/components/TopBar.qml
    qml/pages/AppearancePage.qml
    qml/pages/DevicePage.qml
    qml/pages/DeviceStatusDialog.qml
    qml/pages/GuideCalibrationView.qml
    qml/pages/GuideDetailView.qml
    qml/pages/GuideLibraryView.qml
    qml/pages/GuideSpinHeroImpedance.qml
    qml/pages/GuideSpinHeroOpenLoop.qml
    qml/pages/GuideSpinHeroOuter.qml
    qml/pages/GuideSpinScopeCard.qml
    qml/pages/GuideSpinView.qml
    qml/pages/HardwareGuidePage.qml
    qml/pages/MotorProfilePage.qml
    qml/pages/TonePage.qml
    qml/pages/WavePage.qml
)
foreach(qml_file IN LISTS workbench_qml_files)
    get_filename_component(qml_name "${qml_file}" NAME)
    set_source_files_properties("${qml_file}" PROPERTIES QT_RESOURCE_ALIAS "${qml_name}")
endforeach()

qt_add_qml_module(workbench_qml
    URI PhaseChord
    VERSION 1.0
    STATIC
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/PhaseChord"
    SOURCES
        src/appearance/appearance_model.hpp
        src/appearance/appearance_model.cpp
        src/appearance/color_wheel_item.hpp
        src/appearance/color_wheel_item.cpp
        src/tone/tone_controller.hpp
        src/tone/tone_controller.cpp
        src/tone/tone_view_model.hpp
        src/tone/tone_view_model.cpp
        src/motor_profile/motor_profile_view_model.hpp
        src/motor_profile/motor_profile_view_model.cpp
        src/wave/wave_series.hpp
        src/wave/wave_math.hpp
        src/wave/wave_math.cpp
        src/wave/gpu_plot_utils.hpp
        src/wave/gpu_plot_utils.cpp
        src/wave/gpu_wave_plot_item.hpp
        src/wave/gpu_wave_plot_item.cpp
        src/wave/gpu_xy_plot_item.hpp
        src/wave/gpu_xy_plot_item.cpp
        src/wave/gpu_analysis_item.hpp
        src/wave/gpu_analysis_item.cpp
        src/wave/wave_view_model.hpp
        src/wave/wave_view_model.cpp
        src/hardware_guide/guide_ref_curve.hpp
        src/hardware_guide/guide_ref_curve.cpp
        src/hardware_guide/guide_spin_simulator.hpp
        src/hardware_guide/guide_spin_simulator.cpp
        src/hardware_guide/guide_spin_session.hpp
        src/hardware_guide/guide_spin_session_impl.hpp
        src/hardware_guide/guide_spin_session.cpp
        src/hardware_guide/guide_spin_real_run.cpp
        src/hardware_guide/guide_pcb_item.hpp
        src/hardware_guide/guide_pcb_item.cpp
        src/hardware_guide/guide_table_curve_item.hpp
        src/hardware_guide/guide_table_curve_item.cpp
        src/hardware_guide/guide_library_view_model.hpp
        src/hardware_guide/guide_library_view_model.cpp
        src/hardware_guide/guide_calibration_view_model.hpp
        src/hardware_guide/guide_calibration_view_model.cpp
        src/hardware_guide/guide_spin_view_model.hpp
        src/hardware_guide/guide_spin_view_model_impl.hpp
        src/hardware_guide/guide_spin_view_model.cpp
        src/hardware_guide/guide_spin_view_model_params.cpp
        src/hardware_guide/guide_spin_view_model_scope.cpp
        src/hardware_guide/hardware_guide_view_model.hpp
        src/hardware_guide/hardware_guide_view_model.cpp
        src/shell/native_file_dialog.hpp
        src/shell/native_file_dialog.cpp
        src/shell/win_frameless_helper.hpp
        src/shell/win_frameless_helper.cpp
        src/shell/workbench_app.hpp
        src/shell/workbench_app_internal.hpp
        src/shell/workbench_app.cpp
        src/shell/workbench_app_connection.cpp
        src/shell/workbench_app_shell.cpp
        src/shell/workbench_app_status.cpp
    QML_FILES ${workbench_qml_files}
)
target_include_directories(workbench_qml PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(workbench_qml PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/appearance"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/device"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/hardware_guide"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/motor_profile"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/shell"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/tone"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/wave")
target_link_libraries(workbench_qml PUBLIC
    bench_cli device_session motor_profiles workbench_appearance
    Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::QuickControls2Basic
    Qt6::QuickLayouts Qt6::QuickShapes)
if(WIN32)
    target_link_libraries(workbench_qml PRIVATE dwmapi ole32)
else()
    target_link_libraries(workbench_qml PRIVATE Qt6::GuiPrivate)
endif()

# 在 QML 源目录内扫描静态插件，避免把源码树内 build 目录的 Qt 测试材料纳入扫描。
add_subdirectory(qml)

qt_add_executable(phasechord src/main.cpp)
set_target_properties(phasechord PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
target_link_libraries(phasechord PRIVATE workbench_qml workbench_qmlplugin
    phasechord_qml_plugins)

function(add_wave_demo target)
    qt_add_resources(${target} ${target}_demo
        PREFIX "/"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets/wave"
        FILES assets/wave/wave-demo.csv assets/wave/wave-demo-candidate.csv)
endfunction()
add_wave_demo(phasechord)

add_executable(pack_pcb_image tools/pack_pcb_image.cpp)
target_link_libraries(pack_pcb_image PRIVATE Qt6::Gui)
set(pcb_pack_command "$<TARGET_FILE:pack_pcb_image>")
if(WIN32 AND NOT phasechord_static_qt)
    set(pcb_pack_command "${CMAKE_COMMAND}" -E env
        --modify "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>" -- ${pcb_pack_command})
endif()
foreach(side IN ITEMS front back)
    set(png "${CMAKE_CURRENT_SOURCE_DIR}/assets/hardware_guide/pcb-${side}.png")
    set(pixels "${CMAKE_CURRENT_BINARY_DIR}/pcb-${side}.argb32rle")
    add_custom_command(OUTPUT "${pixels}"
        COMMAND ${pcb_pack_command} "${png}" "${pixels}"
        DEPENDS pack_pcb_image "${png}"
        VERBATIM)
    set_source_files_properties("${pixels}" PROPERTIES QT_RESOURCE_ALIAS "assets/pcb-${side}.png.argb32rle")
    list(APPEND pcb_pixels "${pixels}")
endforeach()
function(add_hardware_guide_demo target)
    qt_add_resources(${target} ${target}_guide
        PREFIX "/hardware-guide"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets/hardware_guide"
        FILES assets/hardware_guide/guide.json assets/hardware_guide/components.json
              ${pcb_pixels})
endfunction()
add_hardware_guide_demo(phasechord)

include(CTest)
add_executable(measure_live_frame EXCLUDE_FROM_ALL tools/measure_live_frame.cpp)
target_link_libraries(measure_live_frame PRIVATE workbench_qml workbench_qmlplugin)
if(phasechord_static_qt AND TARGET Qt6::QOffscreenIntegrationPlugin)
    qt_import_plugins(measure_live_frame INCLUDE Qt6::QOffscreenIntegrationPlugin)
endif()
if(WIN32)
    target_sources(phasechord PRIVATE assets/workbench.manifest)
    if(phasechord_static_qt)
        if(NOT TARGET Qt6::PeakCanBusPlugin)
            message(FATAL_ERROR "Desktop Release requires Qt built with the PeakCAN plugin.")
        endif()
        qt_import_plugins(phasechord
            NO_DEFAULT
            INCLUDE Qt6::QWindowsIntegrationPlugin Qt6::PeakCanBusPlugin)
    else()
        if(BUILD_TESTING)
            set(qt_test_plugins --include-plugins qoffscreen)
        endif()
        add_custom_command(TARGET phasechord POST_BUILD
            COMMAND Qt6::windeployqt --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml"
                    --no-translations --no-compiler-runtime ${qt_test_plugins}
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
                "$<TARGET_FILE:phasechord>" "${appimage}" "${qt_sdk}" "${PHASECHORD_PATCHELF}"
        DEPENDS phasechord "${packaging}/appimage.sh" "${packaging}/AppRun"
                "${packaging}/org.phasechord.Workbench.desktop" "${packaging}/org.phasechord.Workbench.svg"
        VERBATIM)
    add_custom_target(phasechord_appimage ALL DEPENDS "${appimage}")
endif()

if(BUILD_TESTING)
    add_executable(audio_processor_test tests/audio/audio_processor_test.cpp)
    target_link_libraries(audio_processor_test PRIVATE bench_cli)
    if(PHASECHORD_LIBAV_FOUND)
        target_compile_definitions(audio_processor_test PRIVATE PHASECHORD_HAVE_LIBAV=1)
    endif()
    add_test(NAME audio_processor COMMAND audio_processor_test)
    add_executable(tone_controller_test tests/tone/tone_controller_test.cpp
        src/tone/tone_controller.cpp)
    target_link_libraries(tone_controller_test PRIVATE bench_cli device_session)
    add_test(NAME tone_controller COMMAND tone_controller_test)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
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
    foreach(part data export)
        add_executable(wave_${part}_test tests/wave/wave_${part}_test.cpp)
        add_test(NAME wave_${part} COMMAND wave_${part}_test)
    endforeach()
    target_link_libraries(wave_data_test PRIVATE wave_data)
    target_link_libraries(wave_export_test PRIVATE wave_data)
    add_test(NAME workbench_cli COMMAND phasechord --cli list)
    add_executable(native_bench_test tests/cli/native_bench_test.cpp)
    target_link_libraries(native_bench_test PRIVATE bench_cli mcu_config)
    add_test(NAME native_bench COMMAND native_bench_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/fixtures/config-v2.hex")
    add_test(NAME bench_stages COMMAND native_bench_test --stages)
    foreach(trial zero-noise handturn pwm fault saturation controlled-stop position-hold position-move velocity mode-switch torque-ff compensation rate-step can-load can-watchdog)
        add_test(NAME bench_trial_${trial} COMMAND native_bench_test --single ${trial})
        if(WIN32)
            set_tests_properties(bench_trial_${trial} PROPERTIES ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endif()
    endforeach()
    foreach(event_trial pwm position-move)
        add_test(NAME bench_trace_events_${event_trial} COMMAND native_bench_test --events ${event_trial})
        if(WIN32)
            set_tests_properties(bench_trace_events_${event_trial} PROPERTIES ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endif()
    endforeach()
    set_tests_properties(bench_stages PROPERTIES
        ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1"
        FAIL_REGULAR_EXPRESSION "QCommandLineParser: option not expecting values")
    add_executable(mechanics_test tests/cli/mechanics_test.cpp)
    target_link_libraries(mechanics_test PRIVATE bench_cli)
    add_test(NAME identify_mechanics COMMAND mechanics_test "$<TARGET_FILE:phasechord>")
    add_executable(calibration_quality_test tests/cli/calibration_quality_test.cpp)
    target_link_libraries(calibration_quality_test PRIVATE bench_cli)
    add_test(NAME calibration_quality COMMAND calibration_quality_test)
    add_executable(config_workflow_test tests/cli/config_workflow_test.cpp)
    target_link_libraries(config_workflow_test PRIVATE bench_cli mcu_config)
    add_test(NAME config_workflow COMMAND config_workflow_test "$<TARGET_FILE:phasechord>" "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/fixtures/config-v2.hex")
    add_executable(cli_regression_test tests/cli/cli_regression_test.cpp)
    target_link_libraries(cli_regression_test PRIVATE bench_cli)
    add_test(NAME cli_regressions COMMAND cli_regression_test)
    # 固件轴控制器使用 GNU 属性，MSVC 无法编译。
    if(NOT MSVC)
        enable_language(C)
        set(axis_sources
            "${mcu_source_dir}/motor/axis_controller.cpp"
            "${mcu_source_dir}/motor/axis_controller_audio.cpp"
            "${mcu_source_dir}/motor/axis_controller_calibration.cpp"
            "${mcu_source_dir}/motor/axis_controller_request.cpp"
            "${mcu_source_dir}/motor/position_estimator.cpp"
            "${mcu_source_dir}/motor/servo.cpp"
            "${mcu_source_dir}/motor/calibration.cpp"
            "${mcu_source_dir}/motor/calibration_cogging.cpp"
            "${mcu_source_dir}/motor/calibration_refine.cpp"
            "${mcu_source_dir}/board/control_profile.c"
            "${mcu_source_dir}/communication/command.c")
        add_executable(load_identification_test
            tests/cli/load_identification_test.cpp ${axis_sources})
        # 与固件构建的默认选项一致。
        target_compile_definitions(load_identification_test PRIVATE
            PHASECHORD_AUDIO=1
            PHASECHORD_ENCODER_ASYNC=1
            PHASECHORD_PWM_LATCH_NEXT_PEAK=1
            PHASECHORD_CONTROL_PROFILE=0
            PHASECHORD_CONTROL_HISTORY=0
            PHASECHORD_DEFER_POSITION_OUTER=1
            PHASECHORD_CACHE_MODULATION=1
            PHASECHORD_CORDIC_PRECISION_CYCLES=6)
        target_link_libraries(load_identification_test PRIVATE bench_cli mcu_config)
        add_test(NAME load_identification COMMAND load_identification_test)
    endif()
    add_executable(can_isotp_test tests/device/can_isotp_test.cpp)
    target_link_libraries(can_isotp_test PRIVATE bench_cli device_session mcu_config)
    add_test(NAME can_isotp COMMAND can_isotp_test)
    add_executable(gui_proxy_test tests/device/gui_proxy_test.cpp)
    target_link_libraries(gui_proxy_test PRIVATE bench_cli device_session mcu_config)
    add_test(NAME gui_proxy COMMAND gui_proxy_test)
    add_executable(task_execution_test tests/hardware_guide/task_execution_test.cpp)
    target_link_libraries(task_execution_test PRIVATE bench_cli)
    add_test(NAME task_execution COMMAND task_execution_test)
    add_executable(commissioning_test tests/commissioning/commissioning_test.cpp)
    target_link_libraries(commissioning_test PRIVATE bench_cli mcu_config)
    add_test(NAME commissioning COMMAND commissioning_test)
    add_executable(parameter_identification_test tests/commissioning/parameter_identification_test.cpp)
    target_include_directories(parameter_identification_test PRIVATE "${mcu_source_dir}")
    target_link_libraries(parameter_identification_test PRIVATE bench_cli)
    add_test(NAME parameter_identification COMMAND parameter_identification_test)
    add_executable(guide_model_test tests/hardware_guide/guide_model_test.cpp)
    target_link_libraries(guide_model_test PRIVATE guide_data)
    add_test(NAME guide_model COMMAND guide_model_test)

    set_tests_properties(workbench_cli PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=no-gui"
                         PASS_REGULAR_EXPRESSION "P6")
    add_test(NAME workbench_gui_wave COMMAND phasechord --gui wave --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/wave-entry.png")
    add_test(NAME workbench_gui_appearance COMMAND phasechord --gui appearance --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/appearance-entry.png")
    add_test(NAME workbench_gui_tone COMMAND phasechord --gui tone --demo calibrated --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/tone-entry.png")
    add_test(NAME workbench_gui_guide COMMAND phasechord --gui guide --screenshot
             "${CMAKE_CURRENT_BINARY_DIR}/guide-entry.png")

    add_executable(wave_plot_test tests/wave/wave_plot_test.cpp)
    target_link_libraries(wave_plot_test PRIVATE workbench_qml workbench_qmlplugin)
    add_test(NAME wave_plot COMMAND wave_plot_test)

    add_executable(wave_analysis_test tests/wave/wave_analysis_test.cpp)
    target_link_libraries(wave_analysis_test PRIVATE workbench_qml workbench_qmlplugin)
    add_test(NAME wave_analysis COMMAND wave_analysis_test)

    add_executable(wave_xy_plot_test tests/wave/wave_xy_plot_test.cpp)
    target_link_libraries(wave_xy_plot_test PRIVATE workbench_qml workbench_qmlplugin)
    add_test(NAME wave_xy_plot COMMAND wave_xy_plot_test)

    add_executable(wave_page_test tests/wave/wave_page_test.cpp)
    target_link_libraries(wave_page_test PRIVATE workbench_qml workbench_qmlplugin)
    add_wave_demo(wave_page_test)
    add_test(NAME wave_page COMMAND wave_page_test)

    add_executable(appearance_test tests/appearance/appearance_test.cpp)
    target_link_libraries(appearance_test PRIVATE workbench_qml workbench_qmlplugin)
    add_wave_demo(appearance_test)
    add_test(NAME appearance COMMAND appearance_test)

    add_executable(tone_page_test tests/tone/tone_page_test.cpp)
    target_link_libraries(tone_page_test PRIVATE workbench_qml workbench_qmlplugin)
    add_test(NAME tone_page COMMAND tone_page_test)

    add_executable(motor_profile_page_test tests/motor_profile/motor_profile_page_test.cpp)
    target_link_libraries(motor_profile_page_test PRIVATE workbench_qml workbench_qmlplugin)
    add_test(NAME motor_profile_page COMMAND motor_profile_page_test)

    add_executable(hardware_guide_test tests/hardware_guide/hardware_guide_test.cpp)
    target_link_libraries(hardware_guide_test PRIVATE workbench_qml workbench_qmlplugin)
    add_hardware_guide_demo(hardware_guide_test)
    set_source_files_properties(assets/hardware_guide/pcb-front.png PROPERTIES QT_RESOURCE_ALIAS "assets/pcb-front.png")
    set_source_files_properties(assets/hardware_guide/pcb-back.png PROPERTIES QT_RESOURCE_ALIAS "assets/pcb-back.png")
    qt_add_resources(hardware_guide_test pcb_reference
        PREFIX "/hardware-guide"
        FILES assets/hardware_guide/pcb-front.png assets/hardware_guide/pcb-back.png)
    add_test(NAME hardware_guide COMMAND hardware_guide_test)

    add_executable(guide_spin_test tests/hardware_guide/guide_spin_test.cpp)
    target_link_libraries(guide_spin_test PRIVATE workbench_qml workbench_qmlplugin)
    add_hardware_guide_demo(guide_spin_test)
    add_test(NAME guide_spin_panel COMMAND guide_spin_test --suite panel)
    add_test(NAME guide_spin_protocol COMMAND guide_spin_test --suite protocol)
    add_test(NAME guide_spin_impedance COMMAND guide_spin_test --suite impedance)
    add_test(NAME guide_spin_ref_curve COMMAND guide_spin_test --suite ref-curve)
    add_test(NAME guide_spin_safety COMMAND guide_spin_test --suite safety)

    add_executable(hardware_guide_recovery_test
        tests/hardware_guide/hardware_guide_recovery_test.cpp)
    target_link_libraries(hardware_guide_recovery_test PRIVATE workbench_qml workbench_qmlplugin mcu_config)
    add_wave_demo(hardware_guide_recovery_test)
    add_hardware_guide_demo(hardware_guide_recovery_test)
    add_test(NAME hardware_guide_recovery COMMAND hardware_guide_recovery_test)
    add_test(NAME guide_calibration COMMAND hardware_guide_recovery_test calibration)
    add_test(NAME device_refresh COMMAND hardware_guide_recovery_test device-refresh)
    add_test(NAME workbench_proxy_estop COMMAND hardware_guide_recovery_test proxy)

    add_executable(workbench_layout_test tests/shell/workbench_layout_test.cpp)
    target_link_libraries(workbench_layout_test PRIVATE workbench_qml workbench_qmlplugin)
    add_wave_demo(workbench_layout_test)
    add_hardware_guide_demo(workbench_layout_test)
    add_test(NAME workbench_layout COMMAND workbench_layout_test)
    add_test(NAME workbench_layout_performance COMMAND workbench_layout_test --performance)

    add_executable(workbench_shell_test tests/shell/workbench_shell_test.cpp)
    target_link_libraries(workbench_shell_test PRIVATE workbench_qml workbench_qmlplugin)
    add_wave_demo(workbench_shell_test)
    add_hardware_guide_demo(workbench_shell_test)
    add_test(NAME workbench_shell COMMAND workbench_shell_test)

    add_executable(native_file_dialog_test tests/shell/native_file_dialog_test.cpp)
    target_link_libraries(native_file_dialog_test PRIVATE workbench_qml)
    add_test(NAME native_file_dialog COMMAND native_file_dialog_test)

    add_executable(win_frameless_helper_test tests/shell/win_frameless_helper_test.cpp)
    target_link_libraries(win_frameless_helper_test PRIVATE workbench_qml)
    add_test(NAME win_frameless_helper COMMAND win_frameless_helper_test)

    # 界面测试按实际时间等待界面更新，与其他测试争用 CPU 时会偶发失败，因此单独运行。
    set_tests_properties(
        wave_plot wave_analysis wave_xy_plot wave_page appearance tone_page motor_profile_page
        hardware_guide guide_spin_panel guide_spin_protocol guide_spin_impedance guide_spin_ref_curve guide_spin_safety hardware_guide_recovery guide_calibration device_refresh workbench_proxy_estop
        workbench_layout workbench_layout_performance workbench_shell win_frameless_helper
        workbench_gui_wave workbench_gui_appearance workbench_gui_tone workbench_gui_guide
        PROPERTIES RUN_SERIAL TRUE ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        if(NOT phasechord_static_qt)
            set(test_dll_paths "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
            set_tests_properties(
                audio_processor firmware_retest wave_data wave_export native_bench bench_stages
                identify_mechanics config_workflow cli_regressions can_isotp gui_proxy commissioning
                task_execution guide_model tone_controller native_file_dialog win_frameless_helper
                wave_plot wave_analysis wave_xy_plot wave_page appearance tone_page motor_profile_page
                hardware_guide guide_spin_panel guide_spin_protocol guide_spin_impedance guide_spin_ref_curve guide_spin_safety hardware_guide_recovery guide_calibration device_refresh workbench_proxy_estop
                workbench_layout workbench_layout_performance workbench_shell win_frameless_helper
                workbench_gui_wave workbench_gui_appearance workbench_gui_tone workbench_gui_guide
                PROPERTIES ENVIRONMENT_MODIFICATION "${test_dll_paths}")
        else()
            foreach(gui_target phasechord wave_plot_test wave_analysis_test wave_xy_plot_test
                    wave_page_test appearance_test tone_page_test motor_profile_page_test
                    hardware_guide_test guide_spin_test hardware_guide_recovery_test workbench_layout_test workbench_shell_test win_frameless_helper_test)
                qt_import_plugins(${gui_target} INCLUDE Qt6::QOffscreenIntegrationPlugin)
            endforeach()
        endif()
    endif()
endif()
