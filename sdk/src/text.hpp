/** @file text.hpp
 *  @brief 用定长缓冲拼接命令和错误文本。
 */
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <string_view>

namespace phasechord::sdk_core {

// 不用 std::format，它会把 locale 等运行库一并静态链入成品。浮点数取能原样读回
// 的最短写法。超出容量的部分被截掉，得到的命令仍长于固件上限，不会被执行。
class Text {
 public:
  template <class... Parts>
  explicit Text(const Parts&... parts) noexcept {
    (append(parts), ...);
  }
  operator std::string_view() const noexcept { return {text_.data(), size_}; }

 private:
  void append(std::string_view part) noexcept {
    const auto count = std::min(part.size(), text_.size() - size_);
    std::ranges::copy(part.substr(0, count), text_.data() + size_);
    size_ += count;
  }
  void append(float value) noexcept {
    std::array<char, 32> digits;
    const auto end =
        std::to_chars(digits.data(), digits.data() + digits.size(), value).ptr;
    append(std::string_view(digits.data(), end));
  }

  std::array<char, 256> text_;
  std::size_t size_ = 0;
};

}  // namespace phasechord::sdk_core
