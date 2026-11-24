set(phasechord_qt_version 6.12.0)

# 校验官方 SDK 归档。保留下载文件，以便解包中断后重试。
function(phasechord_extract_qt_archive component archive_name sha256 destination)
    set(archive "${qt_sdk_dir}/downloads/${archive_name}")
    message(STATUS "Preparing Qt SDK archive: ${archive_name}")
    file(DOWNLOAD "${qt_repository}/${component}/${archive_name}" "${archive}"
        EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON
        TIMEOUT 300 INACTIVITY_TIMEOUT 30 SHOW_PROGRESS)
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${destination}")
endfunction()

# 先确定 Qt 的安装根，再由调用方按需加载组件。
find_package(Qt6 ${phasechord_qt_version} EXACT CONFIG QUIET)
if(Qt6_FOUND OR CMAKE_CROSSCOMPILING)
    return()
endif()
if(phasechord_static_qt)
    message(FATAL_ERROR "Build the static Qt SDK with desktop/packaging/build-static-qt.ps1 and pass its install directory via CMAKE_PREFIX_PATH.")
endif()

string(REPLACE "." "" qt_version_id "${phasechord_qt_version}")
if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
   AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    set(qt_platform "windows_x86/desktop/qt6_${qt_version_id}/qt6_${qt_version_id}_msvc2022_64")
    set(qt_kit win64_msvc2022_64)
    set(qt_archive_suffix "Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64")
    set(qtbase_sha 219d1b86def3be418e31d704572bc4acc91b2ec373c65595c9fb12b42bf098dc)
    set(qtserialport_sha 849663cea350db94fd1801cb0dcb5ff452a0386001b1c204b6ff2f7a1719cdc6)
    set(qtserialbus_sha e10805af956b831b45855c472ef7e950e0ba0adc0864e29bc4b5a33427d071c9)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    set(qt_platform "linux_x64/desktop/qt6_${qt_version_id}/qt6_${qt_version_id}")
    set(qt_kit linux_gcc_64)
    set(qt_archive_suffix "Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64")
    set(qtbase_sha 943023b929d0c08eafe7341700b5ed7601284410b7afd6093f950be291d1d7cd)
    set(qtserialport_sha e2bfe95a989699831d09143e830276707c1fd4e64af78ad05ab8cdf59f32e6b1)
    set(qtserialbus_sha f684010cc025cdcb22c8303af1e4bf279c8893b5c849bb5411089580fbfa16dc)
else()
    return()
endif()

set(qt_repository "https://download.qt.io/online/qtsdkrepository/${qt_platform}")
set(qt_sdk_dir "${CMAKE_BINARY_DIR}/_deps/qt-${phasechord_qt_version}/${qt_kit}")
set(qt_prefix "${qt_sdk_dir}/sdk")
if(NOT EXISTS "${qt_sdk_dir}/extracted")
    file(MAKE_DIRECTORY "${qt_sdk_dir}/downloads")
    set(qt_release "${phasechord_qt_version}-0-202609280346")
    set(qt_base_component "qt.qt6.${qt_version_id}.${qt_kit}")
    foreach(module qtbase qtserialport qtserialbus)
        set(component "${qt_base_component}")
        if(NOT module STREQUAL "qtbase")
            set(component "qt.qt6.${qt_version_id}.addons.${module}.${qt_kit}")
        endif()
        phasechord_extract_qt_archive("${component}"
            "${qt_release}${module}-${qt_archive_suffix}.7z"
            "${${module}_sha}" "${qt_prefix}")
    endforeach()
    if(qt_kit STREQUAL "linux_gcc_64")
        phasechord_extract_qt_archive("${qt_base_component}"
            "${qt_release}icu-linux-Rhel8.6-x86_64.7z"
            1fdbcd67b1760f3a3f031c64637a9f19992aed2f35aa615e12a468f8c655d4da "${qt_prefix}/lib")
    endif()
    file(TOUCH "${qt_sdk_dir}/extracted")
endif()
set(Qt6_DIR "${qt_prefix}/lib/cmake/Qt6" CACHE PATH "Directory containing Qt6Config.cmake" FORCE)
