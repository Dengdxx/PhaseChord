/** @file status_readback.hpp
 *  @brief 工作台对固件 status 应答的保护状态判定。
 */
#pragma once

#include <QHash>
#include <QJsonObject>

namespace device {

/** 返回工作台识别的固件轴状态及对应的显示名称。 */
inline const QHash<QString, QString>& axisStateNames() {
  using namespace Qt::StringLiterals;
  static const QHash<QString, QString> names{
      {u"idle"_s, u"空闲"_s},         {u"current"_s, u"电流闭环"_s},
      {u"position"_s, u"位置闭环"_s}, {u"calibration"_s, u"标定中"_s},
      {u"fault"_s, u"故障"_s},        {u"pwm_test"_s, u"PWM 测试"_s},
      {u"stopping"_s, u"正在停止"_s}, {u"open_loop"_s, u"开环运行"_s},
      {u"impedance"_s, u"阻抗控制"_s}, {u"tone"_s, u"提示音"_s}};
  return names;
}

/** 识别布尔和数值两种固件标志。缺少字段时返回 false。 */
inline bool statusFlagSet(const QJsonValue& value) {
  return value.toBool() || value.toDouble() != 0;
}

/** 即使应答只含部分字段，已报告的轴故障或板级故障也要立即显示。 */
inline bool reportsFault(const QJsonObject& status) {
  return status["state"] == "fault" || statusFlagSet(status["fault"]) ||
         statusFlagSet(status["board_fault"]);
}

/** 判断本次应答是否足以重新确认保护状态。字段缺失或无效时保留已知故障。 */
inline bool hasConfirmedProtection(const QJsonObject& status) {
  const auto validFlag = [&](const QString& key) {
    const auto value = status.value(key);
    return value.isBool() || (value.isDouble() && value.toDouble() >= 0 &&
                              value.toDouble() == value.toInteger(-1));
  };
  return status["ok"] == true &&
         axisStateNames().contains(status["state"].toString()) &&
         validFlag(QStringLiteral("pwm")) &&
         validFlag(QStringLiteral("armed")) &&
         validFlag(QStringLiteral("fault")) &&
         validFlag(QStringLiteral("board_fault"));
}
}  // namespace device
