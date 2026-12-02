/** @file build_revision_test.cpp
 *  @brief 通过 info 回复核对增量构建后的固件身份。
 */

#include <cstdio>
#include <string>

#include "motor/axis_observation.hpp"

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  char reply[1536];
  if (!phasechord::FormatAxisInfoReply({}, reply, sizeof(reply))) return 1;
  const auto expected = std::string("\"build_revision\":\"") + argv[1] + "\"";
  if (std::string(reply).find(expected) != std::string::npos) return 0;
  std::fprintf(stderr, "Expected revision %s; actual info: %s", argv[1], reply);
  return 1;
}
