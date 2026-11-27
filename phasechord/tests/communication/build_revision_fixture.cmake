# 用独立 Git 仓库复现只构建、不重新配置时的身份更新。
# TEST_BINARY_DIR 为测试专用目录，每次运行会清空；失败保留夹具供诊断。
file(REMOVE_RECURSE "${TEST_BINARY_DIR}")
set(repo "${TEST_BINARY_DIR}/repo")
set(build "${TEST_BINARY_DIR}/build")
file(MAKE_DIRECTORY "${repo}")
file(COPY "${SOURCE_DIR}/src" "${SOURCE_DIR}/cmake" DESTINATION "${repo}")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/build_revision_test.cpp" DESTINATION "${repo}")
file(WRITE "${repo}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.22)
project(build_revision_fixture LANGUAGES CXX)
add_subdirectory(src)
add_executable(build_revision_probe build_revision_test.cpp)
target_link_libraries(build_revision_probe PRIVATE phasechord_axis)
if(UNIX)
  target_link_libraries(build_revision_probe PRIVATE m)
endif()
]=])
function(run)
  execute_process(COMMAND ${ARGV} WORKING_DIRECTORY "${repo}"
    RESULT_VARIABLE code OUTPUT_VARIABLE output ERROR_VARIABLE error)
  if(NOT code EQUAL 0)
    message(FATAL_ERROR "${ARGV} failed (${code}):
${output}
${error}")
  endif()
endfunction()
function(check_identity)
  execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
    WORKING_DIRECTORY "${repo}" OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE)
  string(SUBSTRING "${revision}" 0 12 expected)
  run("${build}/build_revision_probe${EXE_SUFFIX}" "${expected}")
endfunction()
run("${GIT_EXECUTABLE}" init)
run("${GIT_EXECUTABLE}" config user.name "PhaseChord tests")
run("${GIT_EXECUTABLE}" config user.email "tests@phasechord.invalid")
run("${GIT_EXECUTABLE}" config commit.gpgsign false)
run("${GIT_EXECUTABLE}" add .)
run("${GIT_EXECUTABLE}" commit -m "test(build): 建立版本夹具" -m "固定首个构建身份以验证后续增量更新。")
run("${CMAKE_COMMAND}" -S "${repo}" -B "${build}" -G Ninja
  "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}" -DCMAKE_BUILD_TYPE=Debug)
run("${CMAKE_COMMAND}" --build "${build}" --target build_revision_probe)
check_identity()
file(WRITE "${repo}/revision-marker.txt" "second revision
")
run("${GIT_EXECUTABLE}" add revision-marker.txt)
run("${GIT_EXECUTABLE}" commit -m "test(build): 改变仓库身份" -m "不修改 CMake 配置，检查普通增量构建更新身份。")
run("${CMAKE_COMMAND}" --build "${build}" --target build_revision_probe)
check_identity()
# 打包引用后创建新的松散引用，不能依赖某一种 Git 元数据布局。
run("${GIT_EXECUTABLE}" pack-refs --all)
file(APPEND "${repo}/revision-marker.txt" "third revision
")
run("${GIT_EXECUTABLE}" add revision-marker.txt)
run("${GIT_EXECUTABLE}" commit -m "test(build): 验证打包引用" -m "覆盖从打包引用创建新松散引用后的身份更新。")
run("${CMAKE_COMMAND}" --build "${build}" --target build_revision_probe)
check_identity()
