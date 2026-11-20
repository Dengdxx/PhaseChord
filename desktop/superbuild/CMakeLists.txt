cmake_minimum_required(VERSION 3.25)
project(phasechord_desktop_superbuild LANGUAGES CXX)

include(../cmake/QtSdk.cmake)
find_package(Qt6 ${phasechord_qt_version} EXACT CONFIG REQUIRED COMPONENTS Widgets PrintSupport Concurrent SerialPort SerialBus)

get_filename_component(default_desktop_build "${CMAKE_CURRENT_SOURCE_DIR}/../../build/desktop" ABSOLUTE)
set(PhaseChordDesktop_BINARY_DIR "${default_desktop_build}" CACHE PATH "PhaseChord desktop build directory")
get_filename_component(desktop_build "${PhaseChordDesktop_BINARY_DIR}" ABSOLUTE BASE_DIR "${CMAKE_BINARY_DIR}")
if(desktop_build STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "The superbuild and desktop application require separate build directories.")
endif()

include(../cmake/BuildQwt.cmake)
phasechord_build_qwt("${CMAKE_BINARY_DIR}")

ExternalProject_Add(workbench
    DEPENDS qwt
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.."
    BINARY_DIR "${desktop_build}"
    CONFIGURE_COMMAND "${CMAKE_COMMAND}" --fresh -S <SOURCE_DIR> -B <BINARY_DIR> -G Ninja
        "-DCMAKE_BUILD_TYPE:STRING=Release"
        "-DCMAKE_CXX_COMPILER:FILEPATH=${CMAKE_CXX_COMPILER}"
        "-DQt6_DIR:PATH=${Qt6_DIR}"
        "-DQwt_ROOT:PATH=${qwt_install}"
    BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR>
    BUILD_ALWAYS TRUE
    INSTALL_COMMAND ""
)
