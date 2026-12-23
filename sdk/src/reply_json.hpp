/** @file reply_json.hpp
 *  @brief 从固件的单行 JSON 回复中取顶层字段。
 */
#pragma once

#include <cstddef>
#include <optional>
#include <string_view>

namespace phasechord::sdk_core {

/** 返回顶层键 key 的原始值，字符串值不含引号，数组含方括号且不得嵌套；没有该键
 *  返回 nullopt。
 *  只支持固件会产生的形式：值中的字符串不含转义，键值之间没有空白。
 *  返回的视图指向 json。
 */
inline std::optional<std::string_view> replyField(std::string_view json,
                                                  std::string_view key) {
  int depth = 0;
  for (std::size_t i = 0; i < json.size(); ++i) {
    const char c = json[i];
    if (c == '{' || c == '[') {
      ++depth;
    } else if (c == '}' || c == ']') {
      --depth;
    } else if (c == '"') {
      const std::size_t close = json.find('"', i + 1);
      if (close == std::string_view::npos) {
        return std::nullopt;
      }
      const auto name = json.substr(i + 1, close - i - 1);
      i = close;
      if (depth != 1 || name != key || json.substr(close + 1, 1) != ":") {
        continue;
      }
      const auto value = json.substr(close + 2);
      const bool quoted = value.substr(0, 1) == "\"";
      const bool array = value.substr(0, 1) == "[";
      std::size_t end = quoted  ? value.find('"', 1)
                        : array ? value.find(']')
                                : value.find_first_of(",}");
      if (end == std::string_view::npos) {
        return std::nullopt;
      }
      end += array ? 1 : 0;
      return quoted ? value.substr(1, end - 1) : value.substr(0, end);
    }
  }
  return std::nullopt;
}

}  // namespace phasechord::sdk_core
