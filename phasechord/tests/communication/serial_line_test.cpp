/** @file serial_line_test.cpp
 *  @brief 串口行解析器测试：分段到达、一次多行、超长行、回执间穿插推流帧。
 */

#include "communication/serial_line.hpp"

#include <cassert>
#include <string>
#include <utility>
#include <vector>

using phasechord::SerialLineKind;
using phasechord::SerialLineParser;

namespace {

using Lines = std::vector<std::pair<SerialLineKind, std::string>>;

Lines Feed(SerialLineParser& parser, std::string_view bytes) {
  Lines lines;
  for (const char byte : bytes) {
    if (const auto line = parser.push(byte)) {
      lines.emplace_back(line->kind, line->text);
    }
  }
  return lines;
}

}  // namespace

int main() {
  SerialLineParser parser;
  // 分段到达：换行之前不产生任何结果。
  assert(Feed(parser, "{\"ok\"").empty());
  assert(Feed(parser, ":true}\r").empty());
  assert(
      (Feed(parser, "\n") == Lines{{SerialLineKind::kReply, "{\"ok\":true}"}}));

  // 一次多行，推流帧和水位帧穿插在回执之间；空行按回执上报。
  assert((Feed(parser, "{\"a\":1}\n$abc\n@def\r\n\n{\"b\":2}\n$tail") ==
          Lines{{SerialLineKind::kReply, "{\"a\":1}"},
                {SerialLineKind::kStream, "$abc"},
                {SerialLineKind::kAudioFeedback, "@def"},
                {SerialLineKind::kReply, ""},
                {SerialLineKind::kReply, "{\"b\":2}"}}));
  parser.reset();
  assert((Feed(parser, "x\n") == Lines{{SerialLineKind::kReply, "x"}}));

  // 恰好达到上限的行仍然有效。
  const std::string full(SerialLineParser::kCapacity, 'a');
  assert((Feed(parser, full + "\n") == Lines{{SerialLineKind::kReply, full}}));

  // 超长行只报一次，余下内容丢弃到换行为止，下一行不受影响。
  assert(
      (Feed(parser, full + "bcd") == Lines{{SerialLineKind::kOverflow, ""}}));
  assert(
      (Feed(parser, "efg\nnext\n") == Lines{{SerialLineKind::kReply, "next"}}));

  // reset() 同时结束丢弃状态。
  Feed(parser, full + "b");
  parser.reset();
  assert((Feed(parser, "y\n") == Lines{{SerialLineKind::kReply, "y"}}));
  return 0;
}
