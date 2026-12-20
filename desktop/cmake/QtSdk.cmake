set(phasechord_qt_version 6.12.0)
set(phasechord_qt_static_profile "v2-size-opt-ltcg-basic-png-peakcan")

# 校验并解包官方 SDK 归档，保留已校验的下载文件供解包重试。
# 传输超时最多重试两次；其他失败立即终止配置，不发布 SDK 完成标记。
function(phasechord_extract_qt_archive component archive_name sha256 destination)
    set(archive "${qt_sdk_dir}/downloads/${archive_name}")
    message(STATUS "Preparing Qt SDK archive: ${archive_name}")
    set(archive_sha "")
    if(EXISTS "${archive}")
        file(SHA256 "${archive}" archive_sha)
    endif()
    if(NOT archive_sha STREQUAL "${sha256}")
        foreach(attempt RANGE 1 3)
            # EXPECTED_HASH 会把传输失败记录为配置错误，重试成功也无法消除；成功后再校验。
            file(DOWNLOAD "${qt_repository}/${component}/${archive_name}" "${archive}"
                STATUS download_status TLS_VERIFY ON
                TIMEOUT 300 INACTIVITY_TIMEOUT 30 SHOW_PROGRESS)
            list(GET download_status 0 download_code)
            if(download_code EQUAL 0)
                break()
            endif()
            list(GET download_status 1 download_message)
            if(NOT download_code EQUAL 28 OR attempt EQUAL 3)
                message(FATAL_ERROR "Qt SDK download failed: ${archive_name}: ${download_message}")
            endif()
            message(STATUS "Qt SDK download timed out; retrying ${archive_name} (${attempt}/2)")
        endforeach()
        file(SHA256 "${archive}" archive_sha)
        if(NOT archive_sha STREQUAL "${sha256}")
            message(FATAL_ERROR "Qt SDK archive SHA256 mismatch: ${archive_name}: expected ${sha256}, got ${archive_sha}")
        endif()
    endif()
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${destination}")
endfunction()

# 从 Qt 超级仓库锁定的子模块版本构建静态 SDK，复用已有的源码和编译产物。
function(phasechord_build_static_qt sdk_dir)
    file(MAKE_DIRECTORY "${sdk_dir}/src" "${sdk_dir}/build")
    file(LOCK "${sdk_dir}" DIRECTORY GUARD FUNCTION)
    set(profile_file "${sdk_dir}/install/.phasechord-profile")
    set(installed_profile "")
    if(EXISTS "${profile_file}")
        file(READ "${profile_file}" installed_profile)
        string(STRIP "${installed_profile}" installed_profile)
    endif()
    # CMake 在安装成功后生成清单。中断安装、缺少 Qt6Quick 或配置版本戳变化时，下一次配置重建 SDK。
    if(EXISTS "${sdk_dir}/build/install_manifest.txt"
       AND EXISTS "${sdk_dir}/install/lib/cmake/Qt6/Qt6Config.cmake"
       AND EXISTS "${sdk_dir}/install/lib/cmake/Qt6Quick/Qt6QuickConfig.cmake"
       AND installed_profile STREQUAL "${phasechord_qt_static_profile}")
        return()
    endif()

    message(STATUS "Preparing static Qt ${phasechord_qt_version} SDK (${phasechord_qt_static_profile}). The first build may take a while.")
    find_package(Git REQUIRED)
    set(qt_git "${GIT_EXECUTABLE}" -C "${sdk_dir}/src")
    set(qt_repository "https://github.com/qt/qt5.git")
    set(qt_revision ef25002ed292b132d1ed3246bfcee1d24a9cd966)

    set(sources_ready FALSE)
    if(EXISTS "${sdk_dir}/src/.git")
        execute_process(COMMAND ${qt_git} rev-parse HEAD
            RESULT_VARIABLE head_rc OUTPUT_VARIABLE current_head
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(head_rc EQUAL 0 AND current_head STREQUAL "${qt_revision}")
            set(sources_ready TRUE)
            foreach(mod qtbase qtshadertools qtdeclarative qtserialport qtserialbus)
                if(NOT EXISTS "${sdk_dir}/src/${mod}/CMakeLists.txt")
                    set(sources_ready FALSE)
                endif()
            endforeach()
        endif()
    endif()
    if(NOT sources_ready)
        execute_process(COMMAND ${qt_git} init --quiet COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND ${qt_git} fetch --depth=1 "${qt_repository}" "${qt_revision}"
            COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND ${qt_git} checkout --quiet --detach FETCH_HEAD COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND ${qt_git} -c "remote.origin.url=${qt_repository}" submodule update
            --init --depth=1 --jobs 4 -- qtbase qtshadertools qtdeclarative qtserialport qtserialbus COMMAND_ERROR_IS_FATAL ANY)
    endif()

    set(pending_file "${sdk_dir}/build/.phasechord-profile-pending")
    set(pending_profile "")
    if(EXISTS "${pending_file}")
        file(READ "${pending_file}" pending_profile)
        string(STRIP "${pending_profile}" pending_profile)
    endif()
    if(NOT installed_profile STREQUAL "${phasechord_qt_static_profile}"
       AND NOT pending_profile STREQUAL "${phasechord_qt_static_profile}")
        file(REMOVE_RECURSE "${sdk_dir}/build" "${sdk_dir}/install")
        file(MAKE_DIRECTORY "${sdk_dir}/build")
        file(WRITE "${pending_file}" "${phasechord_qt_static_profile}\n")
    elseif(EXISTS "${sdk_dir}/build/CMakeCache.txt"
           AND NOT EXISTS "${sdk_dir}/install/lib/cmake/Qt6Quick/Qt6QuickConfig.cmake")
        file(REMOVE "${sdk_dir}/build/CMakeCache.txt")
    endif()

    execute_process(COMMAND ${phasechord_msvc_command} "${CMAKE_COMMAND}" -E env --
        "${sdk_dir}/src/configure.bat" -prefix "${sdk_dir}/install"
        -release -static -static-runtime -optimize-size -ltcg
        -opensource -confirm-license -nomake examples -nomake tests
        -no-dbus -no-openssl
        -no-feature-sql -no-feature-widgets
        -no-feature-gif -no-feature-ico -no-feature-jpeg -no-feature-movie -no-feature-pdf
        -no-feature-textmarkdownreader -no-feature-textmarkdownwriter -no-feature-textodfwriter
        -no-feature-vulkan
        -no-feature-schannel -no-feature-ssl -no-feature-dtls -no-feature-ocsp
        -no-feature-socks5 -no-feature-dnslookup -no-feature-topleveldomain
        -no-feature-qml-debug -no-feature-qml-labs -no-feature-qml-worker-script
        -no-feature-qml-xml-http-request -no-feature-qml-xmllistmodel
        -no-feature-quick-dialogs -no-feature-quick-particles
        -no-feature-quick-animatedimage -no-feature-quick-flipable -no-feature-quick-pathview
        -no-feature-quick-tableview -no-feature-quick-treeview
        -no-feature-quicktemplates2-calendar
        -no-feature-quickcontrols2-fusion -no-feature-quickcontrols2-imagine
        -no-feature-quickcontrols2-material -no-feature-quickcontrols2-universal
        -no-feature-quickcontrols2-fluentwinui3 -no-feature-quickcontrols2-windows
        -submodules qtbase,qtshadertools,qtdeclarative,qtserialport,qtserialbus -- "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}" "-DCMAKE_JOB_POOLS=link=1" "-DCMAKE_JOB_POOL_LINK=link"
        WORKING_DIRECTORY "${sdk_dir}/build" ENCODING UTF-8 COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND ${phasechord_msvc_command} "${CMAKE_COMMAND}"
        --build "${sdk_dir}/build" --parallel 6 ENCODING UTF-8 COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND ${phasechord_msvc_command} "${CMAKE_COMMAND}"
        --install "${sdk_dir}/build" ENCODING UTF-8 COMMAND_ERROR_IS_FATAL ANY)
    file(WRITE "${profile_file}" "${phasechord_qt_static_profile}\n")
endfunction()

# 先确定 Qt 的安装根，再由调用方按需加载组件。
if(phasechord_static_qt)
    set(qt_sdk_dir "${PROJECT_SOURCE_DIR}/build/qt-static")
    find_package(Qt6 ${phasechord_qt_version} EXACT CONFIG QUIET
        HINTS ${CMAKE_PREFIX_PATH} ENV CMAKE_PREFIX_PATH NO_DEFAULT_PATH)
    if(Qt6_FOUND)
        get_filename_component(qt_found_cmake_root "${Qt6_DIR}/.." ABSOLUTE)
        get_filename_component(qt_static_cmake_root "${qt_sdk_dir}/install/lib/cmake" ABSOLUTE)
        set(installed_profile "")
        if(EXISTS "${qt_sdk_dir}/install/.phasechord-profile")
            file(READ "${qt_sdk_dir}/install/.phasechord-profile" installed_profile)
            string(STRIP "${installed_profile}" installed_profile)
        endif()
        if(NOT qt_found_cmake_root STREQUAL qt_static_cmake_root
           OR (EXISTS "${qt_found_cmake_root}/Qt6Quick/Qt6QuickConfig.cmake"
               AND installed_profile STREQUAL "${phasechord_qt_static_profile}"))
            return()
        endif()
    endif()
    phasechord_build_static_qt("${qt_sdk_dir}")
    set(Qt6_DIR "${qt_sdk_dir}/install/lib/cmake/Qt6" CACHE PATH "Directory containing Qt6Config.cmake" FORCE)
    return()
endif()
find_package(Qt6 ${phasechord_qt_version} EXACT CONFIG QUIET)
if(CMAKE_CROSSCOMPILING)
    return()
endif()
if(Qt6_FOUND)
    get_filename_component(qt_found_cmake_root "${Qt6_DIR}/.." ABSOLUTE)
    string(FIND "${qt_found_cmake_root}" "${CMAKE_BINARY_DIR}/_deps/" qt_in_deps)
    if(NOT qt_in_deps EQUAL 0 OR EXISTS "${qt_found_cmake_root}/Qt6Quick/Qt6QuickConfig.cmake")
        return()
    endif()
endif()

string(REPLACE "." "" qt_version_id "${phasechord_qt_version}")
if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
   AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    set(qt_platform "windows_x86/desktop/qt6_${qt_version_id}/qt6_${qt_version_id}_msvc2022_64")
    set(qt_kit win64_msvc2022_64)
    set(qt_archive_suffix "Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64")
    set(qtbase_sha 219d1b86def3be418e31d704572bc4acc91b2ec373c65595c9fb12b42bf098dc)
    set(qtdeclarative_sha 258146e9972fadbc1162cda31c7d7ed7e627f5022b2a848f2edb84d9c2ce27db)
    set(qtserialport_sha 849663cea350db94fd1801cb0dcb5ff452a0386001b1c204b6ff2f7a1719cdc6)
    set(qtserialbus_sha e10805af956b831b45855c472ef7e950e0ba0adc0864e29bc4b5a33427d071c9)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    set(qt_platform "linux_x64/desktop/qt6_${qt_version_id}/qt6_${qt_version_id}")
    set(qt_kit linux_gcc_64)
    set(qt_archive_suffix "Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64")
    set(qtbase_sha 943023b929d0c08eafe7341700b5ed7601284410b7afd6093f950be291d1d7cd)
    set(qtdeclarative_sha 0c719e17ea9fbd37aa615595149dca2578985656433f27bf2846cffe4b687d3e)
    set(qtserialport_sha e2bfe95a989699831d09143e830276707c1fd4e64af78ad05ab8cdf59f32e6b1)
    set(qtserialbus_sha f684010cc025cdcb22c8303af1e4bf279c8893b5c849bb5411089580fbfa16dc)
else()
    return()
endif()

set(qt_repository "https://download.qt.io/online/qtsdkrepository/${qt_platform}")
set(qt_sdk_dir "${CMAKE_BINARY_DIR}/_deps/qt-${phasechord_qt_version}/${qt_kit}")
set(qt_prefix "${qt_sdk_dir}/sdk")
if(NOT EXISTS "${qt_sdk_dir}/extracted-qml" OR NOT EXISTS "${qt_prefix}/lib/cmake/Qt6Quick/Qt6QuickConfig.cmake")
    file(MAKE_DIRECTORY "${qt_sdk_dir}/downloads")
    set(qt_release "${phasechord_qt_version}-0-202609280346")
    set(qt_base_component "qt.qt6.${qt_version_id}.${qt_kit}")
    foreach(module qtbase qtdeclarative qtserialport qtserialbus)
        set(component "${qt_base_component}")
        if(NOT module STREQUAL "qtbase" AND NOT module STREQUAL "qtdeclarative")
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
    file(TOUCH "${qt_sdk_dir}/extracted-qml")
endif()
set(Qt6_DIR "${qt_prefix}/lib/cmake/Qt6" CACHE PATH "Directory containing Qt6Config.cmake" FORCE)
