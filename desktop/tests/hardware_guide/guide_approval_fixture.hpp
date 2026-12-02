/** @file guide_approval_fixture.hpp
 *  @brief 外部测试夹具的执行范围；绝非实板阈值或批准模板。
 */
#pragma once

#include <QJsonObject>
#include <QStringList>

#include "hardware_guide/guide_session.hpp"
#include "hardware_guide/task_execution.hpp"

namespace guide_fixture {
inline QJsonObject range(const QString& unit, double minimum = -1e9,
                         double maximum = 1e9) {
  return {{"unit", unit}, {"minimum", minimum}, {"maximum", maximum}};
}
/** 构造仅供外部假设备测试的宽范围，隔离边界格式与被测功能。
 * 不得复制到生产批准；测试实际限制须在用例内独立收紧。
 */
inline QJsonObject limits(const guide::Context& context,
                          const QString& assembly) {
  const QMap<QString, QStringList> units{
      {"V", {"bus_voltage_v", "calibration_voltage_v", "deadtime_comp_v"}},
      {"A",
       {"current_limit_a", "trip_current_a", "calibration_current_a",
        "calibration_resistance_target_a", "deadtime_blend_a",
        "cogging_scale_a"}},
      {"1",
       {"pole_pairs", "direction", "calibration_resistance_max_beta_ratio",
        "commutation_calibrated", "encoder_correction_enabled",
        "cogging_enabled", "current_zero_valid_mask",
        "resistance_feedforward_enabled", "inductance_feedforward_enabled",
        "back_emf_feedforward_enabled"}},
      {"s", {"calibration_settle_s"}},
      {"turn/s",
       {"calibration_speed_turns_s", "velocity_limit_turns_s",
        "trajectory_velocity_turns_s"}},
      {"turn/s^2", {"trajectory_accel_turns_s2"}},
      {"A/s", {"iq_slew_a_s"}},
      {"N*m", {"torque_limit_nm", "position_integral_limit_nm"}},
      {"N*m/A", {"torque_constant_nm_per_a"}},
      {"N*m/turn", {"position_kp"}},
      {"N*m/(turn*s)", {"position_ki"}},
      {"N*m/(turn/s)", {"position_kd"}},
      {"Hz", {"pwm_hz", "current_bandwidth_hz"}},
      {"ohm", {"phase_resistance_ohm"}},
      {"H", {"phase_inductance_h"}},
      {"rad", {"electrical_offset_rad"}},
      {"turn", {"encoder_correction_scale_turns"}},
      {"count",
       {"gain_a", "gain_b", "gain_c", "offset_a", "offset_b", "offset_c",
        "adc_min_counts", "adc_max_counts"}}};
  QJsonObject parameters;
  for (auto it = units.begin(); it != units.end(); ++it)
    for (const auto& key : it.value())
      if (context.parameters.contains(key))
        parameters[key] = range(key.startsWith("gain_") ? "A/count" : it.key());
  return {
      {"board_uid", context.uid},
      {"firmware", context.firmware},
      {"assembly", assembly},
      {"mechanical", QJsonArray{context.mechanical}},
      {"trials",
       QJsonArray{
           "zero-noise",    "pwm",           "fault",      "cal",
           "cal-cancel",    "iq-step",       "saturation", "controlled-stop",
           "position-hold", "position-move", "velocity",   "mode-switch",
           "torque-ff",     "compensation",  "rate-step",  "can-load",
           "can-watchdog",  "parameters",    "recover",    "save"}},
      {"calibrations",
       QJsonArray{"r", "l", "commutation", "encoder", "cogging"}},
      {"max_duration_s", range("s", 0, 1800)},
      {"supply", QJsonObject{{"measured_bus_voltage_v", range("V", 0, 1000)},
                             {"current_limit_a", range("A", 0, 1000)},
                             {"bus_voltage_error_v", range("V", 0, .01)}}},
      {"parameters", parameters},
      {"commands",
       QJsonObject{{"iq_a", range("A")},
                   {"move_turns", range("turn")},
                   {"velocity_turns_s", range("turn/s")},
                   {"torque_ff_nm", range("N*m")},
                   {"duty", range("1", 0, 1)},
                   {"pwm_duration_ms", range("ms", 0, 100000)},
                   {"injection_duration_ms", range("ms", 0, 100000)}}}};
}
/** 给假设备上下文补齐明确标记的测试批准；不改变被测参数。
 * 供电记录只模拟输入，不表示软件读到了真实母线。
 */
inline void approveExecution(guide::Context& context) {
  context.supply["measured_bus_voltage_v"] =
      context.parameters.value("bus_voltage_v").toDouble(24);
  context.supply["current_limit_a"] = 6;
  const auto assembly =
      context.assembly.isEmpty()
          ? QString()
          : QString::fromUtf8(QJsonValue(context.assembly)
                                  .toJson(QJsonValue::JsonFormat::Compact));
  const auto boundary = limits(context, assembly);
  auto approval = context.approvals.value("power.entry").toObject();
  if (approval.isEmpty())
    approval = {{"approved", true},
                {"source", "external-test-fixture"},
                {"version", "test-only"},
                {"evidence", QJsonArray{"fixture"}}};
  approval["execution_limits"] = boundary;
  context.approvals["power.entry"] = approval;
}
/** 给直接执行器请求补测试数据，保持人工装配标签不变。 */
inline void approveExecution(guide::ExecutionRequest& request) {
  guide::Context context;
  context.uid = request.board_uid;
  context.firmware = request.firmware;
  context.parameters = request.parameters;
  context.supply = request.supply.isEmpty()
                       ? QJsonObject{{"measured_bus_voltage_v",
                                      request.parameters.value("bus_voltage_v")
                                          .toDouble(24)},
                                     {"current_limit_a", 6}}
                       : request.supply;
  context.mechanical = request.mechanical.isEmpty()
                           ? QJsonObject{{"fixture", "external-test-only"}}
                           : request.mechanical;
  request.supply = context.supply;
  request.mechanical = context.mechanical;
  request.approval_conditions.append(
      QJsonObject{{"id", "execution-fixture"},
                  {"approved", true},
                  {"source", "external-test-fixture"},
                  {"version", "test-only"},
                  {"evidence", QJsonArray{"fixture"}},
                  {"execution_limits", limits(context, request.assembly)}});
}
}  // namespace guide_fixture
