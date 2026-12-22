/** @file workbench_app_internal.hpp
 *  @brief 共享 WorkbenchApp 拆分实现使用的常量表与辅助函数。
 */

#pragma once

#include <QColor>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <array>
#include <cstddef>

#include "device/serial_session.hpp"

namespace shell_detail {

using namespace Qt::StringLiterals;

struct ReadinessColors {
  QColor ink;
  QColor dot;
};

inline const ReadinessColors& ColorsFor(int tone_index) {
  static const std::array<ReadinessColors, 3> colors{{
      {QColor("#66645c"), QColor("#f2f0e8")},
      {QColor("#3e5632"), QColor("#ecf1e6")},
      {QColor("#86572d"), QColor("#f7efe2")},
  }};
  return colors[static_cast<std::size_t>(std::clamp(tone_index, 0, 2))];
}

// 协议动作名和界面标签按同一下标配对，顺序决定就绪表的行号。
constexpr std::array<const char*, 7> kActions{
    "current", "position", "r", "l", "commutation", "encoder", "cogging"};
constexpr std::array<const char16_t*, 7> kActionNames{
    u"电流闭环", u"位置闭环",   u"相电阻标定",  u"相电感标定",
    u"换相标定", u"编码器修正", u"齿槽力矩标定"};
constexpr std::array<const char*, 7> kActionTasks{
    "current.step",
    "position.hold",
    "cal.r",
    "cal.l",
    "cal.commutation",
    "cal.encoder-basic",
    "algorithm.cogging-calibration"};
constexpr std::array<const char16_t*, 5> kFieldNames{
    u"PWM 输出", u"快环样本", u"编码器与位置", u"相电流 A / B / C",
    u"固件版本"};

// 按命令字判定是否为只读查询；其余均视为可能改写设备状态。
inline bool IsReadOnlyProxyCommand(const QString& command) {
  const auto words = command.simplified().split(u' ', Qt::SkipEmptyParts);
  if (words.isEmpty()) return false;
  const QString first = words.first().toLower();
  if (first == u"help"_s || first == u"status"_s || first == u"info"_s ||
      first == u"ping"_s || first == u"get"_s || first == u"ready"_s ||
      first == u"motion"_s || first == u"can_errors"_s || first == u"table"_s) {
    return true;
  }
  if (words.size() >= 2) {
    const QString second = words.at(1).toLower();
    if ((first == u"cal"_s && second == u"status"_s) ||
        (first == u"timing"_s && second == u"status"_s) ||
        (first == u"crash"_s && second == u"status"_s) ||
        (first == u"history"_s &&
         (second == u"status"_s || second == u"read"_s)) ||
        (first == u"telemetry"_s && second == u"status"_s) ||
        (first == u"cfg"_s &&
         (second == u"snapshot"_s || second == u"defaults"_s ||
          second == u"read"_s)) ||
        (first == u"trace"_s && second == u"get"_s)) {
      return true;
    }
  }
  return false;
}

inline int SourceToIndex(SerialSession::Source source) {
  switch (source) {
    case SerialSession::Source::Serial:
      return 0;
    case SerialSession::Source::Can:
      return 1;
    case SerialSession::Source::Calibrated:
      return 2;
  }
  return 0;
}

inline SerialSession::Source IndexToSource(int index) {
  if (index == 1) return SerialSession::Source::Can;
  if (index == 2) return SerialSession::Source::Calibrated;
  return SerialSession::Source::Serial;
}

}  // namespace shell_detail
