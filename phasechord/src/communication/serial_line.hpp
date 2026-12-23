/** @file serial_line.hpp
 *  @brief 主机侧串口行解析器：把字节流切成行并分类，不接触端口。工作台与 SDK
 *  共用；固件端的接收分帧见 console.c。
 */

#ifndef PHASECHORD_SERIAL_LINE_HPP
#define PHASECHORD_SERIAL_LINE_HPP

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

#include "communication/audio_stream_wire.h"
#include "communication/stream_wire.h"

namespace phasechord {

enum class SerialLineKind {
  kReply,          // 其余各行，正常情况下是命令的 JSON 回执
  kStream,         // `$` 推流帧
  kAudioFeedback,  // `@` 音频水位帧
  kOverflow        // 超过长度上限的行，内容丢弃
};

struct SerialLine {
  SerialLineKind kind;
  std::string_view text;  // 不含行尾的 CR/LF
};

class SerialLineParser {
 public:
  // 换行符之前的字节数上限。
  static constexpr std::size_t kCapacity = 4096;

  /** 输入一个字节，凑齐一行时返回该行。
   *
   *  返回的 text 指向解析器内部缓冲，下次调用 push() 后失效。
   *  行超过 kCapacity 时立即返回一次 kOverflow，随后丢弃到下一个换行。
   */
  std::optional<SerialLine> push(char byte) noexcept {
    if (byte == '\n') {
      std::size_t size = size_;
      size_ = 0;
      if (discarding_) {
        discarding_ = false;
        return std::nullopt;
      }
      if (size > 0 && line_[size - 1] == '\r') --size;
      const std::string_view text{line_.data(), size};
      return SerialLine{classify(text), text};
    }
    if (discarding_) return std::nullopt;
    if (size_ == kCapacity) {
      discarding_ = true;
      return SerialLine{SerialLineKind::kOverflow, {}};
    }
    line_[size_++] = byte;
    return std::nullopt;
  }

  /** 丢弃尚未成行的字节。 */
  void reset() noexcept {
    size_ = 0;
    discarding_ = false;
  }

 private:
  static SerialLineKind classify(std::string_view text) noexcept {
    if (!text.empty()) {
      if (text.front() == STREAM_FRAME_PREFIX) return SerialLineKind::kStream;
      if (text.front() == AUDIO_FEEDBACK_PREFIX) {
        return SerialLineKind::kAudioFeedback;
      }
    }
    return SerialLineKind::kReply;
  }

  std::array<char, kCapacity> line_;
  std::size_t size_ = 0;
  bool discarding_ = false;
};

}  // namespace phasechord

#endif
