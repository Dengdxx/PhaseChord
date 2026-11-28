/** @file toolchain_test.cpp
 *  @brief 为工具链选择测试提供可运行、不可运行和编译失败的原生编译器替身。
 */

#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
  if (argc != 2 || std::strcmp(argv[1], "--version") != 0) {
    std::fputs("simulated compilation failure\n", stderr);
    return 1;
  }
  if (std::strstr(argv[0], "unrunnable") != nullptr) {
    std::fputs("simulated unavailable compiler\n", stderr);
    return 86;
  }
  std::puts("toolchain selection test compiler");
  return 0;
}
