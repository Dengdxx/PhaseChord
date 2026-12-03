/** @file guide_execution_limits.cpp
 *  @brief 批准范围的单位、工况与实际激励核对；不提供硬件默认阈值。
 */
#include "guide_execution_limits.hpp"

#include <QMap>
#include <QStringList>
#include <cmath>

#include "guide_session.hpp"
#include "task_execution.hpp"

namespace guide {
namespace {
bool approved(const QJsonObject& a) {
  return a["approved"] == true && !a["source"].toString().trimmed().isEmpty() &&
         a["source"] != "simulation" &&
         !a["version"].toString().trimmed().isEmpty() &&
         !a["evidence"].toArray().isEmpty();
}
QStringList strings(const QJsonValue& value) {
  QStringList result;
  for (const auto& v : value.toArray()) result.append(v.toString());
  return result;
}
QString parameterUnit(const QString& key) {
  // 新增可写参数须声明单位；未知参数不能借用无单位范围写入。
  static const QMap<QString, QStringList> groups{
      {"V", {"bus_voltage_v", "calibration_voltage_v", "deadtime_comp_v"}},
      {"A",
       {"current_limit_a", "trip_current_a", "calibration_current_a",
        "calibration_resistance_target_a", "deadtime_blend_a",
        "cogging_scale_a"}},
      {"Hz", {"pwm_hz", "pll_filter_hz", "current_bandwidth_hz"}},
      {"ns", {"deadtime_ns", "deadline_margin_ns"}},
      {"us", {"angle_delay_us"}},
      {"ms", {"command_timeout_ms", "following_timeout_ms"}},
      {"s", {"calibration_settle_s"}},
      {"rad", {"electrical_offset_rad"}},
      {"ohm", {"phase_resistance_ohm"}},
      {"H", {"phase_inductance_h"}},
      {"N*m/A", {"torque_constant_nm_per_a"}},
      {"N*m",
       {"position_integral_limit_nm", "velocity_integral_limit_nm",
        "torque_limit_nm", "friction_positive_nm", "friction_negative_nm"}},
      {"N*m/turn", {"position_kp"}},
      {"N*m/(turn*s)", {"position_ki"}},
      {"N*m/(turn/s)", {"position_kd"}},
      {"turn",
       {"encoder_correction_scale_turns", "following_position_turns",
        "soft_min_turns", "soft_max_turns"}},
      {"turn/s",
       {"velocity_limit_turns_s", "calibration_speed_turns_s",
        "trajectory_velocity_turns_s", "following_velocity_turns_s",
        "soft_velocity_turns_s", "friction_blend_turns_s"}},
      {"turn/s^2", {"trajectory_accel_turns_s2"}},
      {"A/s", {"stop_ramp_a_s", "iq_slew_a_s"}},
      {"count",
       {"offset_a", "offset_b", "offset_c", "adc_min_counts",
        "adc_max_counts"}},
      {"A/count", {"gain_a", "gain_b", "gain_c"}},
      {"kg*m^2", {"inertia_kg_m2"}},
      {"1",
       {"sample_fraction", "min_duty", "pole_pairs", "direction",
        "commutation_calibrated", "current_zero_valid_mask",
        "encoder_correction_enabled", "cogging_enabled", "can_node_id",
        "calibration_resistance_max_beta_ratio",
        "resistance_feedforward_enabled", "inductance_feedforward_enabled",
        "back_emf_feedforward_enabled"}}};
  for (auto it = groups.begin(); it != groups.end(); ++it)
    if (it.value().contains(key)) return it.key();
  return {};
}
}  // namespace

QJsonArray executionApprovals(const Task& task, const Context& context) {
  QStringList keys = strings(task.prepare["approval"]);
  for (const auto& measurement : task.measurements) {
    const auto criterion = task.criteria[measurement.criterion].toObject();
    keys << criterion["approval_key"].toString()
         << criterion["software_approval_key"].toString();
  }
  keys.removeDuplicates();
  QJsonArray result;
  for (const auto& key : keys) {
    auto a = context.approvals[key].toObject();
    if (a["approved"] == true && !a["source"].toString().trimmed().isEmpty() &&
        !a["version"].toString().trimmed().isEmpty() &&
        !a["evidence"].toArray().isEmpty()) {
      a["id"] = key;
      result.append(a);
    }
  }
  return result;
}

bool executionNeedsApproval(const ExecutionRequest& request) {
  auto settings = request.profile["trial"].toObject();
  for (auto it = request.options.begin(); it != request.options.end(); ++it)
    settings[it.key()] = it.value();
  return !QStringList{"identify", "handturn", "parameters", "recover"}.contains(
             request.trial) ||
         !settings["values"].toObject().isEmpty();
}

QString executionApprovalError(const ExecutionRequest& request,
                               const QJsonObject& parameters,
                               const QString& command) {
  if (!executionNeedsApproval(request) &&
      QStringList{"identify", "handturn"}.contains(request.trial))
    return {};
  QList<QJsonObject> limits;
  for (const auto& value : request.approval_conditions) {
    const auto a = value.toObject();
    if (!a.contains("execution_limits")) continue;
    if (!approved(a) || !a["execution_limits"].isObject())
      return "执行批准来源或边界无效";
    limits.append(a["execution_limits"].toObject());
  }
  if (limits.isEmpty()) return "缺带单位的执行批准边界";
  bool board = false, firmware = false, assembly = false, mechanical = false,
       trial = false;
  for (const auto& limit : limits) {
    if (limit.contains("board_uid")) {
      board = true;
      if (request.board_uid.isEmpty() ||
          limit["board_uid"] != request.board_uid)
        return "板卡与执行批准不符";
    }
    if (limit.contains("firmware")) {
      firmware = true;
      if (request.firmware.isEmpty() || limit["firmware"] != request.firmware)
        return "固件与执行批准不符";
    }
    if (limit.contains("assembly")) {
      assembly = true;
      if (!limit["assembly"].isString() || request.assembly.isEmpty() ||
          limit["assembly"] != request.assembly)
        return "装配与执行批准不符";
    }
    if (limit.contains("mechanical")) {
      mechanical = true;
      if (!limit["mechanical"].isArray() || request.mechanical.isEmpty())
        return "机械工况与执行批准不符";
      bool matches = false;
      for (const auto& condition : limit["mechanical"].toArray()) {
        if (!condition.isObject() || condition.toObject().isEmpty())
          return "批准机械工况无效";
        matches = matches || condition.toObject() == request.mechanical;
      }
      if (!matches) return "机械工况与执行批准不符";
    }
    if (limit.contains("trials")) {
      trial = true;
      if (!limit["trials"].isArray() ||
          !strings(limit["trials"]).contains(request.trial))
        return "当前单项不在执行批准范围内";
    }
  }
  if (!board || !firmware || !assembly || !mechanical || !trial)
    return "执行批准缺板卡、固件、装配、机械工况或单项范围";
  auto quantity = [&](const QString& section, const QString& key,
                      const QString& unit,
                      const QJsonValue& value =
                          QJsonValue(QJsonValue::Undefined)) -> QString {
    if (unit.isEmpty()) return "未声明可写参数单位：" + key;
    bool found = false;
    for (const auto& limit : limits) {
      const auto group = section.isEmpty() ? limit : limit[section].toObject();
      if (!group.contains(key)) continue;
      found = true;
      const auto range = group[key].toObject();
      const auto low = range["minimum"], high = range["maximum"];
      if (range["unit"] != unit || !low.isDouble() || !high.isDouble() ||
          !std::isfinite(low.toDouble()) || !std::isfinite(high.toDouble()) ||
          low.toDouble() > high.toDouble())
        return "批准范围缺单位/上下限或无效：" + key;
      const bool encoded = section == "parameters" ||
                           (section == "commands" && key != "pwm_duration_ms" &&
                            key != "injection_duration_ms");
      const double minimum =
          encoded ? double(float(low.toDouble())) : low.toDouble();
      const double maximum =
          encoded ? double(float(high.toDouble())) : high.toDouble();
      const double actual =
          encoded ? double(float(value.toDouble())) : value.toDouble();
      // 数字参数按协议 float32 比较；仪表读数不加隐式容差。
      if (!std::isfinite(minimum) || !std::isfinite(maximum))
        return "批准范围不能由协议表示：" + key;
      if (!value.isUndefined() &&
          (!value.isDouble() || !std::isfinite(actual) || actual < minimum ||
           actual > maximum))
        return "实际值超出批准范围或缺实测/读回：" + key;
    }
    return found ? QString() : "缺批准范围：" + key;
  };
  QString error = quantity({}, "max_duration_s", "s", request.max_duration_s);
  if (!error.isEmpty()) return error;
  for (const auto& key : {"measured_bus_voltage_v", "current_limit_a"}) {
    error = quantity("supply", key,
                     key == QString("measured_bus_voltage_v") ? "V" : "A",
                     request.supply.value(key));
    if (!request.supply.contains(key))
      return "缺本次外部供电记录：" + QString(key);
    if (!error.isEmpty()) return error;
  }
  auto settings = request.profile["trial"].toObject();
  for (auto it = request.options.begin(); it != request.options.end(); ++it)
    settings[it.key()] = it.value();
  if (request.trial == "fault" || command.startsWith("inject ")) {
    const auto duration = settings.contains("injection_duration_ms")
                              ? settings.value("injection_duration_ms")
                              : QJsonValue(1500);
    if (!duration.isDouble()) return "故障注入时长须为数值";
    // inject 协议不带时长；PWM 窗口使用注入设置截断后的整数毫秒。
    error = quantity("commands", "injection_duration_ms", "ms",
                     std::trunc(duration.toDouble()));
    if (!error.isEmpty()) return error;
  }
  const auto values = settings["values"].toObject();
  const bool editing =
      request.trial == "parameters" || request.trial == "recover";
  const bool position =
      QStringList{"position-hold", "position-move", "velocity",
                  "mode-switch",   "torque-ff",     "compensation"}
          .contains(request.trial);
  QStringList keys = editing
                         ? values.keys()
                         : QStringList{"bus_voltage_v",
                                       "current_limit_a",
                                       "trip_current_a",
                                       "pole_pairs",
                                       "calibration_voltage_v",
                                       "calibration_current_a",
                                       "calibration_resistance_target_a",
                                       "calibration_resistance_max_beta_ratio",
                                       "calibration_settle_s",
                                       "calibration_speed_turns_s"};
  if (position)
    keys << "torque_constant_nm_per_a" << "torque_limit_nm"
         << "velocity_limit_turns_s" << "position_kp";
  for (const auto& limit : limits)
    keys.append(limit["parameters"].toObject().keys());
  keys.removeDuplicates();
  for (const auto& key : keys) {
    const bool structural = editing && values.isEmpty() && command.isEmpty();
    const auto value = structural ? QJsonValue(QJsonValue::Undefined)
                       : editing && values.contains(key)
                           ? values.value(key)
                           : parameters.value(key);
    if (!structural && value.isUndefined()) return "缺本次参数读回：" + key;
    error = quantity("parameters", key, parameterUnit(key), value);
    if (!error.isEmpty()) return error;
  }
  const auto bus = values.contains("bus_voltage_v")
                       ? values["bus_voltage_v"]
                       : parameters.value("bus_voltage_v");
  const auto measured = request.supply.value("measured_bus_voltage_v");
  error = quantity(
      "supply", "bus_voltage_error_v", "V",
      editing && !values.contains("bus_voltage_v")
          ? QJsonValue(QJsonValue::Undefined)
          : QJsonValue(std::abs(bus.toDouble() - measured.toDouble())));
  if (!error.isEmpty()) return error;
  QStringList commands;
  if (QStringList{"iq-step", "saturation", "controlled-stop", "can-load",
                  "can-watchdog", "mode-switch"}
          .contains(request.trial))
    commands << "iq_a";
  if (request.trial == "position-move") commands << "move_turns";
  if (request.trial == "velocity" || request.trial == "compensation")
    commands << "velocity_turns_s";
  if (request.trial == "torque-ff") commands << "torque_ff_nm";
  if (request.trial == "pwm" || request.trial == "fault")
    commands << "duty" << "pwm_duration_ms";
  if (request.trial == "fault") commands << "injection_duration_ms";
  const QMap<QString, QString> commandUnits{{"iq_a", "A"},
                                            {"move_turns", "turn"},
                                            {"velocity_turns_s", "turn/s"},
                                            {"torque_ff_nm", "N*m"},
                                            {"duty", "1"},
                                            {"pwm_duration_ms", "ms"},
                                            {"injection_duration_ms", "ms"}};
  for (const auto& key : commands) {
    error = quantity("commands", key, commandUnits[key]);
    if (!error.isEmpty()) return error;
  }
  if (request.trial == "cal" || request.trial == "cal-cancel" ||
      command.startsWith("cal ")) {
    const auto kind = command.startsWith("cal ") ? command.section(' ', 1, 1)
                      : request.trial == "cal-cancel"
                          ? QString("r")
                          : settings["kind"].toString();
    bool found = false;
    for (const auto& limit : limits)
      if (limit.contains("calibrations")) {
        found = true;
        if (!strings(limit["calibrations"]).contains(kind))
          return "校准种类不在执行批准范围内";
      }
    if (!found) return "缺校准种类的执行批准";
  }
  const QMap<QString, QString> options{
      {"amps", "iq_a"},
      {"step_a", "iq_a"},
      {"saturation_a", "iq_a"},
      {"move_turns", "move_turns"},
      {"speed_turns_s", "velocity_turns_s"},
      {"comparison_speed_turns_s", "velocity_turns_s"},
      {"torque_ff_nm", "torque_ff_nm"}};
  for (auto it = options.begin(); it != options.end(); ++it)
    if (commands.contains(it.value()) && settings.contains(it.key())) {
      error = quantity("commands", it.value(), commandUnits[it.value()],
                       settings[it.key()]);
      if (!error.isEmpty()) return error;
    }
  const auto verb = command.section(' ', 0, 0);
  const QMap<QString, QString> commandNames{{"iq", "iq_a"},
                                            {"move", "move_turns"},
                                            {"velocity", "velocity_turns_s"},
                                            {"torque_ff", "torque_ff_nm"}};
  if (commandNames.contains(verb)) {
    const auto key = commandNames[verb];
    return quantity("commands", key, commandUnits[key],
                    command.section(' ', 1, 1).toDouble());
  }
  if (verb == "set") {
    const auto key = command.section(' ', 1, 1);
    return quantity("parameters", key, parameterUnit(key),
                    command.section(' ', 2, 2).toDouble());
  }
  if (verb == "pwm") {
    for (int i = 1; i <= 3; ++i) {
      error = quantity("commands", "duty", "1",
                       command.section(' ', i, i).toDouble());
      if (!error.isEmpty()) return error;
    }
    return quantity("commands", "pwm_duration_ms", "ms",
                    command.section(' ', 4, 4).toDouble());
  }

  return {};
}
}  // namespace guide
