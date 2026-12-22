/** @file check.hpp
 *  @brief 测试共用的断言，在所有构建类型下都生效。
 */
#pragma once

#include <cstdio>
#include <cstdlib>

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, \
                   #condition);                                             \
      std::exit(1);                                                         \
    }                                                                       \
  } while (false)
