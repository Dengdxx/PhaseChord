# 查询 SOURCE_DIR 的 Git 身份，写入构建目录拥有的 OUTPUT_FILE。
# 无 Git 元数据时报告 unknown；file(CONFIGURE) 仅在内容变化时更新时间戳。
set(revision "unknown")
if(GIT_EXECUTABLE)
  execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --verify HEAD
    WORKING_DIRECTORY "${SOURCE_DIR}" OUTPUT_VARIABLE git_revision
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE git_result)
  if(git_result EQUAL 0 AND git_revision MATCHES "^[0-9a-f]+$")
    string(LENGTH "${git_revision}" git_length)
    if(git_length GREATER_EQUAL 12)
      string(SUBSTRING "${git_revision}" 0 12 revision)
    endif()
  endif()
endif()
file(CONFIGURE OUTPUT "${OUTPUT_FILE}" CONTENT [=[
/** @file phasechord_build_revision.hpp
 *  @brief 构建生成的固件身份，仅供前台 info 使用。
 */
#pragma once
#define PHASECHORD_BUILD_REVISION "@revision@"
]=] @ONLY)
