/** @file stages.cpp
 *  @brief 台架验证阶段和单项试验流程。
 */

#include <QThread>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>

#include "communication/can_protocol.h"
#include "experiment.hpp"

namespace bench {
// 台架测量方法见 docs/hardware-validation.md。
const QMap<QString, QStringList>& stageDescriptions() {
  static const QMap<QString, QStringList> stages{
      {"P0",
       {"MCU clock, sampling cadence, outputs off",
        "measure HSE/clock and six idle/reset levels at FD6288",
        "record SWD and linked Flash/RAM"}},
      {"P1",
       {"Passive current and encoder measurements",
        "apply calibrated positive/negative currents for A/B/C mapping and "
        "gain",
        "scope both encoder frames and record parity/magnet error/recovery",
        "repeat zero/gain at bench temperatures"}},
      {"P2",
       {"Timed PWM, independent deadline and break",
        "scope PWM polarities, effective deadtime, one ADC trigger/cycle and "
        "aperture",
        "scope six gate inputs during injected faults and physical COMP1/COMP3 "
        "break",
        "record independently measured R/L, pole pairs, direction, offset, and "
        "current limits"}},
      {"P3",
       {"Current step, voltage saturation and ramped stop",
        "compare external phase current and voltage during steps, saturation "
        "and PWM-off"}},
      {"P4",
       {"Hold, position/velocity reversal and mode switch",
        "measure Kt convention, independent motion reference, and "
        "load-disturbance recovery"}},
      {"P5",
       {"Motor calibration and compensation comparisons",
        "repeat calibrations under different settings and at bench "
        "temperatures",
        "verify cancellation/failure and independent encoder/torque/hold error "
        "before/after",
        "save parameters then verify restoration after reset"}},
      {"P6",
       {"CAN load and timeout, Flash checks, and PWM rate comparison",
        "verify CAN disconnect/error recovery and bus utilization with an "
        "analyzer",
        "power-cycle and interrupt Flash writes at specified points",
        "record scope timing, efficiency, temperature, and dynamics at each "
        "rate"}}};
  return stages;
}
namespace {
// 快环、限值与保护参数：试验开始前从固件读回并写入 result.json 的 runtime_parameters，
// 用回读值可复现本轮实际设置。
const QStringList servoKeys =
    QString(
        "pwm_hz sample_fraction min_duty deadtime_ns deadline_margin_ns "
        "bus_voltage_v "
        "phase_resistance_ohm phase_inductance_h current_bandwidth_hz "
        "current_limit_a trip_current_a "
        "velocity_limit_turns_s "
        "stop_ramp_a_s command_timeout_ms pole_pairs direction "
        "electrical_offset_rad pll_filter_hz "
        "angle_delay_us "
        "gain_a gain_b gain_c offset_a offset_b offset_c "
        "current_zero_valid_mask deadtime_comp_v "
        "deadtime_blend_a "
        "cogging_enabled cogging_scale_a encoder_correction_enabled "
        "encoder_correction_scale_turns "
        "resistance_feedforward_enabled "
        "inductance_feedforward_enabled back_emf_feedforward_enabled "
        "torque_constant_nm_per_a iq_slew_a_s "
        "soft_velocity_turns_s "
        "soft_min_turns soft_max_turns")
        .split(' ');
// 外环、轨迹与机械前馈参数；P4 与单动作标定试验会一并记录。
const QStringList positionKeys =
    QString(
        "position_kp position_ki position_kd position_integral_limit_nm "
        "outer_loop_mode cascade_position_kp velocity_kp velocity_ki "
        "velocity_integral_limit_nm "
        "torque_limit_nm "
        "trajectory_velocity_turns_s trajectory_accel_turns_s2 "
        "trajectory_decel_turns_s2 position_filter_hz inertia_kg_m2 "
        "friction_positive_nm "
        "friction_negative_nm "
        "friction_blend_turns_s viscous_nm_s_per_turn following_position_turns "
        "following_velocity_turns_s following_timeout_ms")
        .split(' ');
// 会改变标定结果或失败判据的参数；P5 与单动作标定试验会一并记录。
const QStringList calibrationKeys{"calibration_voltage_v",
                                  "calibration_current_a",
                                  "calibration_speed_turns_s",
                                  "calibration_settle_s",
                                  "calibration_resistance_max_beta_ratio",
                                  "calibration_resistance_target_a"};
// 各类标定完成后从固件读回的结果键；顺序有意义：r/l 用首个键判断结果为正，
// 全部键组成 result.json 的 metrics。
const QMap<QString, QStringList> calibrations{
    {"r", {"phase_resistance_ohm"}},
    {"l", {"phase_inductance_h"}},
    {"commutation",
     {"direction", "electrical_offset_rad", "commutation_calibrated"}},
    {"encoder",
     {"direction", "electrical_offset_rad", "encoder_correction_scale_turns"}},
    {"encoder_refine",
     {"encoder_correction_scale_turns", "encoder_correction_enabled"}},
    {"cogging", {"cogging_scale_a"}}};
// setting() 的 NaN 哨兵：回退到 required 后会被 number() 的有限性检查拒绝，
// 因此传入 required 即表示 profile 必须显式提供该键。
const double required = std::numeric_limits<double>::quiet_NaN();
using Measure = std::function<double(const Row&)>;
// 无样点时无法计算均值，抛异常。
double mean(const Rows& rows, const Measure& f) {
  if (rows.isEmpty()) {
    fail("Expected at least one sample");
  }
  double sum = 0;
  for (const auto& r : rows) {
    sum += f(r);
  }
  return sum / rows.size();
}
// 取 f 的最大值，求幅值时由 f 取绝对值。无样点时抛异常。
double peak(const Rows& rows, const Measure& f) {
  if (rows.isEmpty()) {
    fail("Expected at least one sample");
  }
  double high = -infinity;
  for (const auto& r : rows) {
    high = std::max(high, f(r));
  }
  return high;
}
// 按列名取 value 绝对值的峰值。
double magnitude(const Rows& rows, QString key) {
  return peak(rows, [&](const Row& r) { return std::abs(value(r, key)); });
}
// 取最后 1/4 样点作为稳态窗口（至少 1 点），用于避开阶跃起始段。
Rows tail(const Rows& r) {
  return r.last(std::max<qsizetype>(1, r.size() / 4));
}
bool all(const Rows& rows, const Predicate& f) {
  return std::all_of(rows.begin(), rows.end(), f);
}
// 相对 start 的连续多圈位移，单位机械圈。position_turn 只是单圈小数部分，
// 必须与 position_whole 相加才能跨圈使用。
double travel(const Row& r, const Row& start) {
  return value(r, "position_whole") - value(start, "position_whole") + value(r, "position_turn") -
         value(start, "position_turn");
}
// 比较首末样点的累计错误计数，以发现本轮期间的变化。重置计数也会判为不一致。
bool unchanged(const Row& a, const Row& b, QStringList extra = {}) {
  extra.append({"adc_errors", "spi_errors", "timing_errors", "overruns"});
  for (const auto& key : extra) {
    if (value(a, key) != value(b, key)) {
      return false;
    }
  }
  return true;
}
// 位置闭环可用的前提：样点新鲜且编码器、位置估计都有效。
bool feedback(const Row& r) {
  return flag(r, "fresh") && flag(r, "encoder_valid") && flag(r, "position_valid");
}
// 只读检查器件、时钟和采样率；要求采样窗口内输出关闭、累计错误计数不变。
void p0(Experiment& b) {
  double hz = value(b.info, "tick_hz"), tolerance = b.setting("rate_error_fraction", .03, 0, .2);
  auto rows = b.capture("idle_clock", b.setting("sample_s", 2, 1, 10));
  auto delta = [&](QString key) {
    return quint32(quint32(value(rows.last(), key)) - quint32(value(rows.first(), key)));
  };
  double ticks = delta("tick"), rate = ticks ? delta("cycle") * hz / ticks : 0;
  // 0x468 是 STM32G431 的器件标识（DBGMCU IDCODE 低 12 位）。
  b.check("g431_device_id", (quint32(value(b.info, "device_id")) & 0xfff) == 0x468, b.info["device_id"]);
  b.check("sysclk_and_tick_hz", hz == 170000000 && value(b.info, "sysclk_hz") == hz);
  b.check("board_initialization", flag(rows.first(), "started") && !flag(rows.first(), "config_error"));
  b.check("idle_pwm_off", all(rows, isIdle));
  // cycle 为快环周期数，rate 是用 tick 换算出的实际采样频率，容差比例由 profile 配置。
  b.check("20khz_sync_rate", std::abs(rate - 20000) <= 20000 * tolerance, rate);
  b.check("no_sampling_errors", unchanged(rows.first(), rows.last()));
}
// 被动检查：校零、零电流噪声、手转编码器跨圈与反转、累计错误；全程 PWM 必须关闭。
void zeroNoise(Experiment& b) {
  double noise = b.setting("max_zero_noise_a", required, .000001);
  b.note("Keep the rotor stationary at zero phase current.");
  b.call("zero");
  // 校零超时也会清除 zero_active，须同时确认三相零偏有效且样点新鲜。
  b.wait(
      "zero_complete",
      [](const Row& r) {
        auto z = r["zero"].toArray();
        return z.size() == 3 &&
               std::all_of(z.begin(), z.end(), [](QJsonValue v) { return v.toBool() || v.toInt(); }) &&
               !flag(r, "zero_active") && flag(r, "fresh");
      },
      2);
  auto rows = b.capture("zero_noise", b.setting("noise_s", 3, 1, 20));
  QJsonArray deviations, raw;
  bool pass = true;
  for (int i = 0; i < 3; ++i) {
    if (!all(rows, [&](const Row& r) { return adcValid(r, i, true); })) {
      fail("Invalid current sample during zero capture");
    }
    auto amps = [&](const Row& r) { return number(r["amps"][i], "amps"); };
    double avg = mean(rows, amps);
    double deviation = std::sqrt(mean(rows, [&](const Row& r) { return std::pow(amps(r) - avg, 2); }));
    deviations.append(deviation);
    pass &= deviation <= noise;
    raw.append(mean(rows, [&](const Row& r) { return number(r["raw"][i], "raw"); }));
  }
  b.metrics["zero"] = Row{{"stddev_a", deviations}, {"mean_raw", raw}};
  b.check("zero_noise", pass, deviations);
  b.check("zero_capture_pwm_off", all(rows, isIdle));
}
// 手转采样不启动校零或输出。
void handturn(Experiment& b) {
  double seconds = b.setting("handturn_s", 15, 3, 60);
  double distance = b.setting("min_handturn_turns", 1, .001),
         maxJump = b.setting("max_position_jump_turns", .3, .001, .49);
  b.note(QString("Turn the shaft more than %1 turns and reverse within %2 s.").arg(distance).arg(seconds));
  auto rows = b.capture("handturn", seconds, .05);
  // 累计位移确认往返行程；单步位移上限用于发现丢圈或编码器跳变。
  double lo = 0, hi = 0, back = 0, forward = 0;
  for (int i = 1; i < rows.size(); ++i) {
    double t = travel(rows[i], rows[0]), jump = travel(rows[i], rows[i - 1]);
    lo = std::min(lo, t);
    hi = std::max(hi, t);
    back = std::min(back, jump);
    forward = std::max(forward, jump);
  }
  b.check("encoder_valid_during_handturn", all(rows, feedback));
  b.check("handturn_pwm_off", all(rows, isIdle));
  b.check("turn_and_reverse", hi - lo >= distance && back < -.002 && forward > .002, hi - lo);
  b.check("continuous_turn_count", std::max(-back, forward) <= maxJump, std::max(-back, forward));
  b.check("no_measurement_errors", unchanged(rows.first(), rows.last(), {"magnet_errors", "parity_errors"}));
}
void p1(Experiment& b) {
  zeroNoise(b);
  handturn(b);
}
// 限时 PWM：验证占空比命令、到时自动关断，以及四类注入故障的锁存与关桥。
void timedPwm(Experiment& b) {
  int duration = int(b.setting("pwm_duration_ms", 700, 250, 10000));
  const auto min = b.config("min_duty");
  auto duties = b.settings.value("duties").toArray({QJsonArray{.5, .5, .5}, QJsonArray{.45, .5, .55}});
  if (duties.isEmpty() || (b.settings.contains("duties") && !b.settings["duties"].isArray())) {
    fail("Expected nonempty duty triples");
  }
  for (const auto& v : duties) {
    if (v.toArray().size() != 3) {
      fail("Expected three phase duties");
    }
    for (auto n : v.toArray()) {
      number(n, "duty", min, 1 - min);
    }
  }
  for (int i = 0; i < duties.size(); ++i) {
    const auto d = duties[i].toArray();
    QStringList values;
    for (const auto n : d) {
      values << decimal(n.toDouble());
    }
    QString label = "pwm_" + QString::number(i);
    const auto command = "pwm " + values.join(' ') + " " + QString::number(duration);
    b.power(command);
    b.wait(label, [](const Row& s) { return s["state"] == "pwm_test" && flag(s, "pwm"); }, duration / 1000.);
    // pwm 命令自带持续时间，到时固件自行回到 idle；等待该状态确认输出已关。
    b.idle(label + "_auto_off", duration / 1000. + 1);
    const auto action =
        b.settings["strict_execution"].toBool()
            ? Row{{"command", command}, {"hold_s", duration / 1000.}}
            : Row{};
    const auto rows = b.trace(label, action);
    if (rows.isEmpty()) {
      b.pending(label + "_duty",
                "Use an external oscilloscope to verify PWM duty");
      continue;
    }
    const auto& last = rows.last();
    bool ok = true;
    for (int j = 0; j < 3; ++j) {
      ok &= std::abs(value(last, QStringList{"da", "db", "dc"}[j]) - d[j].toDouble()) <= .002;
    }
    b.check(label + "_duty", ok, d);
  }
}
// 单次注入只确认故障锁存与关桥；旧 P2 批次另负责 clear。
void injectFault(Experiment& b, const QPair<QString, int>& item, bool clear) {
  const int inj = int(b.setting("injection_duration_ms", 1500, 500, 10000));
  // 注入 break 是软件触发；物理比较器的关断仍须在台架测量。
  auto label = "inject_" + item.first;
  b.power("pwm 0.5 0.5 0.5 " + QString::number(inj));
  b.wait(
      label,
      [](const Row& s) { return s["state"] == "pwm_test" && flag(s, "pwm"); },
      inj / 1000.);
  b.call("inject " + item.first);
  auto s = b.wait(
      label, [](const Row& r) { return r["state"] == "fault"; }, 1, true);
  // 故障必须锁存到 fault 且 PWM 与 armed 都关闭；桥臂仍带电时立即终止。
  bool off = !flag(s, "pwm") && !flag(s, "armed");
  b.check(label + "_latched_and_off",
          value(s, "board_fault") == item.second && off, s);
  if (!off) {
    fail(label + ": bridge still active");
  }
  if (!clear) {
    return;
  }
  // 采样恢复不代表 break 已解除。等待固件接受 clear，仍锁存时受同一个超时约束。
  b.wait(
      label + "_cause_cleared",
      [&](const Row& r) {
        return !flag(r, "pwm") && !flag(r, "armed") && flag(r, "fresh") &&
               flag(r, "encoder_valid") &&
               b.call("clear", true).value("ok").toBool();
      },
      1, true);
  b.idle(label + "_clear");
}
void p2(Experiment& b) {
  timedPwm(b);
  for (const auto& item : QList<QPair<QString, int>>{
           {"adc", 1}, {"spi", 2}, {"overrun", 4}, {"break", 5}}) {
    injectFault(b, item, true);
  }
}
// P3/P6 共用的一组阶跃参数：目标电流、保持时间、受控停机超时与录波分频。
struct Step {
  double amps, hold, stop;
  int decimation;
};
// step_a 受固件 current_limit_a 限制；stop_timeout_s 需覆盖 stop_ramp_a_s 下的斜坡时间。
Step stepSettings(Experiment& b) {
  return {b.setting("step_a", required, .000001, b.config("current_limit_a")), b.setting("hold_s", .5, .2, 5),
          b.setting("stop_timeout_s", required, .1, 30), int(b.setting("trace_decimation", 16, 1, 500))};
}
// 同一次阶跃的状态轮询用于判稳态，录波用于观察瞬态。
struct StepData {
  Rows status, trace;
};
// 本试验要求台架已锁轴，由操作者确认夹具。
StepData currentStep(Experiment& b, QString label, Step s, double tolerance = -1) {
  b.start("current");
  if (tolerance >= 0) {
    b.wait(
        label + "_zero",
        [&](const Row& r) {
          return flag(r, "fresh") && r["state"] == "current" && flag(r, "pwm") &&
                 std::abs(value(r, "iq")) <= tolerance && std::abs(value(r, "iq_ref")) <= tolerance;
        },
        1);
  }
  auto cmd = "iq " + decimal(s.amps);
  b.call(cmd);
  auto rows = b.capture(label, s.hold, .05);
  b.stop(s.stop);
  b.check(label + "_current_mode",
          all(rows, [](const Row& r) { return r["state"] == "current" && flag(r, "pwm"); }));
  return {rows, b.trace(label, {{"command", cmd}, {"decimation", s.decimation}, {"hold_s", s.hold}})};
}
// 稳态 Iq 用串口样本尾段均值；Id
// 峰值合看串口状态和板上录波，避免漏掉轮询间的尖峰。 deadline_margin 以 TIM1
// tick 记录提交到所选锁存边沿的余量。 状态轮询不能证明每拍均无超期。
void stepChecks(Experiment& b, QString label, const StepData& data, double target, double tolerance,
                double maxId, bool checkSign) {
  double avg = mean(tail(data.status), [](const Row& r) { return value(r, "iq"); }),
         error = std::abs(avg - target);
  double id = magnitude(data.status, "id");
  if (!data.trace.isEmpty()) id = std::max(id, magnitude(data.trace, "id"));
  b.check(label + "_tracking", error <= tolerance && (!checkSign || avg * target > 0), error);
  if (id <= maxId &&
      !b.actions[label].toObject().value("evidence_sufficient").toBool(true)) {
    b.pending(label + "_id_peak",
              "Observed Id is within bounds; UART samples cannot rule out a "
              "missed peak");
  } else {
    b.check(label + "_id_peak", id <= maxId, id);
  }
  b.check(label + "_deadline",
          all(data.status, [](const Row& r) { return value(r, "deadline_margin") > 0; }));
}
// 单次限压与恢复观察，不执行正负阶跃或下一项停机斜坡测试。
void saturation(Experiment& b, Step s) {
  double sat =
      b.setting("saturation_a", required, s.amps, b.config("current_limit_a"));
  double seconds = b.setting("saturation_s", .2, .1, 2);
  double maxRecovery = b.setting("max_recovery_error_a", required, .000001);
  // 参考值仍在电流限值内；是否确实进入限压，以采样中的 voltage_limited 为准。
  auto cmd = "iq " + decimal(sat), recover = "iq " + decimal(s.amps);
  b.start("current");
  b.call(cmd);
  auto saturated = b.capture("saturation", seconds, .05);
  b.call(recover);
  auto recovery = tail(b.capture("saturation_recovery", s.hold, .05));
  b.stop(s.stop);
  auto trace = b.trace("saturation", {{"command", cmd},
                                      {"decimation", s.decimation},
                                      {"hold_s", seconds},
                                      {"recovery_command", recover},
                                      {"recovery_hold_s", s.hold}});
  auto unlimited = [](const Row& r) { return !flag(r, "voltage_limited"); };
  double error = std::abs(mean(recovery, [](const Row& r) { return value(r, "iq"); }) - s.amps);
  const bool observed = !all(saturated + trace, unlimited);
  const bool enough = b.actions["saturation"]
                          .toObject()
                          .value("evidence_sufficient")
                          .toBool(true);
  const bool needsTransientEvidence = true;
  if (!observed && !enough && needsTransientEvidence) {
    b.pending("voltage_limit_observed",
              "Actual sampling did not cover the voltage-limit event");
  } else {
    b.check("voltage_limit_observed", observed);
  }
  if (error <= maxRecovery && all(recovery, unlimited) && !enough &&
      needsTransientEvidence) {
    b.pending("recovered_after_saturation",
              "Recovery observed but transient evidence is insufficient");
  } else {
    b.check("recovered_after_saturation",
            error <= maxRecovery && all(recovery, unlimited), error);
  }
}
// 单次受控停机斜坡。
void controlledStop(Experiment& b, Step s) {
  const auto recover = "iq " + decimal(s.amps);
  // 检查录波覆盖范围内 |iq_ref| 是否单调下降；最终关桥由状态确认。
  b.start("current");
  b.call(recover);
  b.capture("stop_initial_current", s.hold, .05);
  b.stop(s.stop);
  auto stopped = b.trace("controlled_stop", {{"command", "stop"},
                                             {"decimation", s.decimation},
                                             {"initial_iq_a", s.amps},
                                             {"initial_hold_s", s.hold}});
  bool monotonic = true;
  double prev = infinity;
  for (const auto& r : stopped) {
    double n = std::abs(value(r, "iq_ref"));
    monotonic &= n <= prev + .000001;
    prev = n;
  }
  if (stopped.isEmpty() ||
      (monotonic && b.settings["strict_execution"].toBool() &&
       !b.actions["controlled_stop"]
            .toObject()
            .value("evidence_sufficient")
            .toBool())) {
    b.pending("controlled_stop_reference_monotonic",
              "Sampling or begin/end coverage cannot prove the stop ramp");
  } else {
    b.check("controlled_stop_reference_monotonic", monotonic,
            Row{{"first_a", std::abs(value(stopped.first(), "iq_ref"))},
                {"last_a", prev}});
  }
  b.check("controlled_stop_pwm_off", isIdle(b.status("stop_final")));
}
// P3 保留原有 20 kHz 批次、检查名与顺序。
void p3(Experiment& b) {
  if (b.config("pwm_hz") != 20000) {
    fail("P3 requires the 20 kHz baseline");
  }
  const auto s = stepSettings(b);
  // 在批次开始前验证全部必填条件，避免运行到中途才发现缺阈值。
  b.setting("saturation_a", required, s.amps, b.config("current_limit_a"));
  b.setting("saturation_s", .2, .1, 2);
  b.setting("max_recovery_error_a", required, .000001);
  const double tolerance = b.setting("max_iq_error_a", required, .000001);
  const double maxId = b.setting("max_id_a", required, .000001);
  b.recordParameters(servoKeys);
  for (int sign : {1, -1}) {
    QString label = sign > 0 ? "iq_positive" : "iq_negative";
    auto op = s;
    op.amps *= sign;
    auto data = currentStep(b, label, op);
    stepChecks(b, label, data, op.amps, tolerance, maxId, false);
  }
  saturation(b, s);
  controlledStop(b, s);
}
// 在已启动的位置模式下给定机械速度（圈/s）并采集状态，hold 为采样窗口（秒）。
Rows motion(Experiment& b, QString label, double speed, double hold) {
  if (b.parameters["outer_loop_mode"].toInt() == 1) {
    speed = static_cast<float>(speed);
  }
  b.call("velocity " + decimal(speed));
  return b.capture(label, hold, .05);
}

// 用本轮的固件参数读回检查串联目标，拒绝应发生在 start 之前。
void checkCascadeTarget(const Experiment& b, bool position,
                        std::optional<float> speed = std::nullopt) {
  if (b.parameters["outer_loop_mode"].toInt() != 1) return;
  const auto hard =
      static_cast<float>(value(b.parameters, "velocity_limit_turns_s"));
  if (position) {
    if (!(value(b.parameters, "cascade_position_kp") > 0.0)) {
      fail("cascade_position_kp must be positive for position control");
    }
    const auto move =
        static_cast<float>(value(b.parameters, "trajectory_velocity_turns_s"));
    if (!(move > 0.0f && move < hard)) {
      fail(
          "trajectory_velocity_turns_s must be positive and below "
          "velocity_limit_turns_s");
    }
  }
  if (speed && !(std::abs(*speed) < hard)) {
    fail(
        "speed_turns_s must be strictly below velocity_limit_turns_s in "
        "magnitude");
  }
}
// P4：位置保持、正反定位/低速、模式切换与可选的力矩前馈。
// 位置和速度误差取尾段；行程用 position_whole + position_turn
// 的连续位移，阈值由 profile 提供。 位置叶动作复用 P4
// 的标签与判据，不启动后续测项。
void positionHold(Experiment& b, double hold, double posError) {
  auto holdRows = b.capture("position_hold", hold, .05);
  double drift = peak(holdRows, [&](const Row& r) {
    return std::abs(travel(r, holdRows.first()));
  });
  b.check("position_hold_drift", drift <= posError, drift);
}
void positionMove(Experiment& b, double distance, int sign, double hold,
                  double posError, double d) {
  QString label = sign > 0 ? "position_forward" : "position_reverse";
  auto start = b.status(label + "_initial");
  auto cmd = "move " + decimal(sign * distance);
  b.call(cmd);
  auto rows = b.capture(label, hold, .05);
  double err =
      mean(tail(rows), [&](const Row& r) { return travel(r, start); }) -
      sign * distance;
  b.check(label + "_error", std::abs(err) <= posError, err);
  if (d) {
    for (const auto& r : b.trace(
             label, {{"command", cmd}, {"decimation", d}, {"hold_s", hold}})) {
      for (const auto* key :
           {"velocity_ref", "acceleration_ref", "position_error"}) {
        (void)value(r, key);
      }
    }
  }
}
Row torqueFeedforward(Experiment& b, double torque, double thold, double bound,
                      double hold) {
  auto start = b.status("torque_ff_initial");
  auto bounded = [&](const Row& r) {
    return r["state"] == "position" && flag(r, "pwm") &&
           flag(r, "position_valid") && std::abs(travel(r, start)) <= bound;
  };
  b.call("torque_ff " + decimal(torque));
  // 施加力矩和撤回后的恢复段都须监控位移与位置反馈，任一次检查失败将触发上层急停。
  auto rows = b.capture("torque_ff", thold, .05, true, bounded);
  b.call("torque_ff 0");
  const auto recovery =
      b.capture("torque_ff_recovery", hold, .05, true, bounded);
  b.metrics["torque_ff"] = Row{
      {"command_nm", torque},
      {"hold_s", thold},
      {"peak_iq_a", magnitude(rows, "iq")},
      {"peak_travel_turns",
       peak(rows, [&](const Row& r) { return std::abs(travel(r, start)); })}};
  return {{"applied_bounds", all(rows, bounded)},
          {"recovery_bounds", all(recovery, bounded)}};
}
void velocityMove(Experiment& b, double speed, int sign, double hold,
                  double velError) {
  QString label = sign > 0 ? "velocity_forward" : "velocity_reverse";
  auto rows = motion(b, label, sign * speed, hold);
  double err =
      mean(tail(rows), [](const Row& r) { return value(r, "velocity"); }) -
      sign * speed;
  b.check(label + "_error", std::abs(err) <= velError, err);
}
void switchCurrent(Experiment& b, double stop, double maxSwitch) {
  b.start("current");
  auto rows = b.capture("position_to_current", .4, .05);
  b.stop(stop);
  auto iq = magnitude(rows, "iq");
  b.check("switch_to_zero_current", iq <= maxSwitch, iq);
}
void p4(Experiment& b) {
  double distance = b.setting("move_turns", required, .000001, 1000),
         speed = b.setting("speed_turns_s", required, .000001, b.config("velocity_limit_turns_s"));
  double hold = b.setting("hold_s", 2, .5, 20), stop = b.setting("stop_timeout_s", required, .1, 30);
  double posError = b.setting("max_position_error_turns", required, .000001),
         velError = b.setting("max_velocity_error_turns_s", required, .000001);
  double maxSwitch = b.setting("max_switch_iq_a", required, .000001),
         d = b.setting("move_trace_decimation", 0, 0, 500);
  if (std::floor(d) != d) {
    fail("move_trace_decimation must be integral");
  }
  double torque = b.setting("torque_ff_nm", 0, -infinity), thold = 0, bound = 0;
  b.recordParameters(servoKeys + positionKeys);
  checkCascadeTarget(b, true, static_cast<float>(speed));
  if (torque) {
    // 力矩前馈上限取配置力矩限值与 Kt×电流限值中的较小值，超限直接拒绝。
    double limit = std::min(b.config("torque_limit_nm"),
                            b.config("torque_constant_nm_per_a") * b.config("current_limit_a"));
    if (std::abs(torque) > limit) {
      fail("Torque feedforward exceeds configured limits");
    }
    thold = b.setting("torque_ff_hold_s", .2, .1, .5);
    bound = b.setting("torque_ff_max_travel_turns", required, .000001, distance);
  }
  b.start("position");
  positionHold(b, hold, posError);
  for (int sign : {1, -1}) {
    positionMove(b, distance, sign, hold, posError, d);
  }
  if (torque) {
    torqueFeedforward(b, torque, thold, bound, hold);
  }
  for (int sign : {1, -1}) {
    velocityMove(b, speed, sign, hold, velError);
  }
  b.stop(stop);
  switchCurrent(b, stop, maxSwitch);
}
// 等待标定停机；fw>=2 的电阻标定另读 cal status，各档是否完整由 valid 表示。
void calibrate(Experiment& b, QString kind, double timeout) {
  auto label = "cal_" + kind;
  b.note(QString("Running %1 calibration (timeout %2 s)").arg(kind).arg(timeout));
  b.power("cal " + kind);
  const bool windows = kind == "r" && b.info["fw"].toInt(1) >= 2;
  Row s;
  try {
    s = b.idle(label, timeout);
  } catch (...) {
    // 异常路径只在状态已报告故障锁存并关桥时尝试回读诊断。
    if (windows && !b.statusRows.isEmpty()) {
      auto last = b.statusRows.last();
      if (last["state"] == "fault" && !flag(last, "pwm") && !flag(last, "armed")) {
        b.metrics["r_windows"] = b.call("cal status");
      }
    }
    throw;
  }
  if (windows) {
    b.metrics["r_windows"] = b.call("cal status");
  }
  // 返回 IDLE 也可能是取消或标定失败，须另查进度和失败码。失败码见 CalibrationFailure。
  b.check(label + "_complete", value(s, "cal_progress") >= .999 && value(s, "cal_failure") == 0,
          Row{{"cal_progress", s["cal_progress"]}, {"cal_failure", s["cal_failure"]}});
  // 回读 RAM 中实际生效的参数，供台架记录核对失败或成功后的板卡状态。
  Row result;
  for (const auto& key : calibrations[kind]) {
    result[key] = b.config(key);
  }
  b.metrics[label] = result;
  if (kind == "r" || kind == "l") {
    b.check(label + "_positive", value(result, calibrations[kind].first()) > 0, result);
  }
  // 从 cfg snapshot 导出 256 个表节点：mechanical_turn 是索引对应的机械圈位置；
  // decoded 按固件量化口径还原：v2–v7 int8 编码器表为 /127，v8 及齿槽表为
  // /32767。
  if (kind == "encoder" || kind == "encoder_refine" || kind == "cogging") {
    const auto snap = readConfigurationTables(b.port);
    const bool isEncoder = kind == "encoder" || kind == "encoder_refine";
    const auto tableKey =
        isEncoder ? QStringLiteral("encoder_correction") : kind;
    const auto scaleKey = isEncoder
                              ? QStringLiteral("encoder_correction_scale_turns")
                              : QStringLiteral("cogging_scale_a");
    const auto values = snap["tables"].toObject().value(tableKey).toArray();
    const double scale = snap["parameters"]
                             .toObject()["assembly"]
                             .toObject()
                             .value(scaleKey)
                             .toDouble();
    const int ver = snap["config_version"].toInt();
    const double fullScale =
        (isEncoder && ver > 0 && ver < 8) ? 127.0 : 32767.0;
    for (int i = 0; i < values.size(); ++i) {
      const double raw = values[i].toDouble();
      b.tableRows << Row{{"table", kind},
                         {"index", i},
                         {"value", raw},
                         {"scale", scale},
                         {"label", label},
                         {"mechanical_turn", i / 256.},
                         {"decoded", raw * scale / fullScale}};
    }
  }
}
Row compareCompensation(Experiment& b, QString name, QString key,
                        double enabled, double scale, double speed, double hold,
                        double stop) {
  if (!(scale > 0)) {
    b.pending(name, "Configure a measured nonzero compensation scale");
    return {{"executed", false}};
  }
  bool motionValid = true, stoppedValid = true;
  int captures = 0;
  Row result;
  for (bool on : {false, true}) {
    b.set(key, on ? enabled : 0);
    b.start("position");
    for (int sign : {1, -1}) {
      QString label =
          key + (on ? "_on_" : "_off_") + (sign > 0 ? "forward" : "reverse");
      const auto captured = motion(b, label, sign * speed, hold);
      motionValid &= all(captured, [](const Row& row) {
        return row["state"] == "position" && flag(row, "pwm") &&
               flag(row, "fresh");
      });
      ++captures;
      auto rows = tail(captured);
      result[label] =
          Row{{"velocity_error_rms_turns_s",
               std::sqrt(mean(rows,
                              [&](const Row& r) {
                                return std::pow(
                                    value(r, "velocity") - sign * speed, 2);
                              }))},
              {"iq_rms_a", std::sqrt(mean(rows, [](const Row& r) {
                 return std::pow(value(r, "iq"), 2);
               }))}};
    }
    b.stop(stop);
    stoppedValid &= isIdle(b.statusRows.last());
  }
  b.metrics[name] = result;
  return {{"executed", true},
          {"captures", captures},
          {"motion_valid", motionValid},
          {"stopped_valid", stoppedValid}};
}

// P5：按 profile 顺序执行标定，可选取消测试和逐项补偿对照。
// 标定结果先写入 RAM，Flash 持久化由记录步骤单独执行 save。
void p5(Experiment& b) {
  auto sequence = b.settings.value("calibrations").toArray({"r", "l", "commutation", "encoder", "cogging"});
  if (b.settings.contains("calibrations") && !b.settings["calibrations"].isArray()) {
    fail("Expected calibrations array");
  }
  const bool compare = b.settings.value("compare_compensation").toBool(true);
  double speed = 0, hold = 0, stop = 0;
  if (compare) {
    speed = b.setting("comparison_speed_turns_s", required, .000001, b.config("velocity_limit_turns_s"));
    hold = b.setting("comparison_s", 8, 1, 60);
    stop = b.setting("stop_timeout_s", required, .1, 30);
    b.recordParameters({"outer_loop_mode", "velocity_limit_turns_s"});
    checkCascadeTarget(b, false, static_cast<float>(speed));
  }
  QMap<QString, double> timeouts;
  for (auto v : sequence) {
    auto kind = v.toString();
    if (!calibrations.contains(kind)) {
      fail("Unknown calibration " + kind);
    }
    timeouts[kind] = b.setting(kind + "_timeout_s", required, .5, 1800);
  }
  // 先确认进入标定状态，以便 stop 测到的是取消标定而非空闲停机。
  if (b.settings["cancel_resistance_calibration"].toBool()) {
    b.power("cal r");
    b.wait("cal_r_before_cancel", [](const Row& r) { return r["state"] == "calibration"; }, 1);
    b.stop(1);
    b.check("cal_cancel_pwm_off", isIdle(b.status("cal_r_cancelled")));
  }
  b.recordParameters(calibrationKeys);
  for (auto v : sequence) {
    calibrate(b, v.toString(), timeouts[v.toString()]);
  }
  if (!compare) {
    return;
  }
  // 对照前关闭齿槽补偿，随后逐项比较同一低速下的正反转；比例非正的项目记为 pending。
  // 正常完成时恢复编码器和齿槽使能，死区补偿最后一次测量使用原值；异常中止不回滚。
  auto encoder = b.config("encoder_correction_enabled"), cogging = b.config("cogging_enabled"),
       deadtime = b.config("deadtime_comp_v");
  b.set("cogging_enabled", 0);
  compareCompensation(b, "encoder_comparison", "encoder_correction_enabled", 1,
                      b.config("encoder_correction_scale_turns"), speed, hold,
                      stop);
  b.set("encoder_correction_enabled", encoder);
  compareCompensation(b, "cogging_comparison", "cogging_enabled", 1,
                      b.config("cogging_scale_a"), speed, hold, stop);
  b.set("cogging_enabled", cogging);
  compareCompensation(b, "deadtime_comparison", "deadtime_comp_v", deadtime,
                      deadtime, speed, hold, stop);
}
// P6 CAN 负载：经 CAN 启动电流环并用心跳维持；期间对照 UART 状态，停止心跳后
// 确认命令超时锁存并关桥，同时统计实达心跳速率、截止余量和错误计数。
void canLoad(Experiment& b, double step, bool watchdogTest = true,
             bool clear = true, bool load = true) {
  double duration = load ? b.setting("can_load_s", 2, .5, 30) : 0,
         freq = b.setting("can_load_hz", 40, 1, 1000);
  double fraction = b.setting("can_measured_rate_fraction", .7, .1, 1),
         watchdog = b.config("command_timeout_ms") / 1000;
  // 预留至少半个看门狗时限给往返和 UART 轮询；实际节拍还取决于主机和总线。
  if (1 / freq >= watchdog / 2) {
    fail("CAN load frequency is too low for watchdog");
  }
  auto base = b.status("can_baseline");
  // 电流环由 CAN 启动，标记 powered 使异常路径仍会发送急停。
  b.powered = true;
  b.canTimeout = watchdog;
  auto exchange = [&](int op, float v, QString label) {
    const double timeout = std::min(.2, watchdog / 3);
    auto reply = b.canExchange ? b.canExchange(op, v, timeout)
                               : b.can->exchange(op, v, timeout);
    reply["t_s"] = b.seconds();
    reply["label"] = label;
    b.canRows << reply;
    return reply;
  };
  exchange(CAN_START_CURRENT, 0, "can_start");
  exchange(CAN_IQ, float(step), "can_iq_step");
  double start = b.seconds(), poll = start, last = start;
  int count = 0;
  Row during;
  while (b.seconds() - start < duration) {
    auto r = exchange(CAN_HEARTBEAT, 0, "can_load");
    last = b.seconds();
    ++count;
    // 应答首字节是 AxisState 枚举值（kCurrent=2），第二字节是 AxisFault；fault 必须为 0。
    if (r["state"] != 2 || value(r, "fault") != 0) {
      fail("Unexpected CAN current-loop state");
    }
    // 每 200 ms 用 UART 状态交叉核对，确认 CAN 遥控没有让两种通道的状态分叉。
    if (last >= poll) {
      during = b.status("can_load");
      if (during["state"] != "current" || !flag(during, "pwm")) {
        fail("UART disagrees with CAN state");
      }
      poll = last + .2;
    }
    auto next = std::min(start + count / freq, start + duration);
    QThread::usleep(static_cast<unsigned long>(1e6 * std::max(0., next - b.seconds())));
  }
  double elapsed = b.seconds() - start;
  b.canTimeout = 0;
  if (!watchdogTest) {
    b.stop(b.setting("stop_timeout_s", required, .1, 30));
    b.check("can_load_rate", count / elapsed >= freq * fraction,
            count / elapsed);
    b.check("can_load_has_margin", value(during, "min_deadline_margin") > 0,
            during["min_deadline_margin"]);
    b.check("can_load_no_errors",
            unchanged(base, b.status("can_load_final"), {"can_errors"}));
    return;
  }
  // 心跳停止后固件应在 command_timeout_ms 附近锁存 kCommandTimeout（枚举值 6）并关桥。
  auto off = b.wait("can_watchdog", [](const Row& r) { return r["state"] == "fault"; }, watchdog + 1, true);
  double delay = b.seconds() - last;
  bool disabled = !flag(off, "pwm") && !flag(off, "armed");
  b.check("can_watchdog_irq_off", value(off, "fault") == 6 && disabled,
          Row{{"observed_after_s", delay}, {"state", off["state"]}, {"fault", off["fault"]}});
  // 主机轮询有延迟，允许在配置超时前后一定范围内观察到故障。
  b.check("can_watchdog_host_timing", delay >= std::max(0., watchdog - .1) && delay <= watchdog + .3, delay);
  if (!disabled) {
    fail("CAN watchdog left outputs active");
  }
  if (load) {
    b.check("can_load_rate", count / elapsed >= freq * fraction,
            count / elapsed);
    b.check("can_load_has_margin", value(during, "min_deadline_margin") > 0,
            during["min_deadline_margin"]);
    b.check("can_load_no_errors", unchanged(base, off, {"can_errors"}));
  }
  if (!clear) {
    return;
  }
  exchange(CAN_CLEAR, 0, "can_clear");
  b.idle("can_clear");
}
// 单载波阶跃，调用方负责正常结束后的原频率恢复。
void rateStep(Experiment& b, Step s, int hz) {
  auto label = "rate_" + QString::number(hz);
  b.set("pwm_hz", hz);
  b.wait(label + "_ready", feedback, 1);
  // 单项快照属于已应用的实验频率；旧 P6 各频结果仍由 metrics 分别记录。
  if (b.stage == "trial") b.recordParameters(servoKeys);
  auto rows = currentStep(b, label, s).status;
  Row stats = b.metrics[label].toObject();
  stats["observed_pwm_hz"] = rows.last()["pwm_hz"];
  stats["max_isr_cycles"] =
      peak(rows, [](const Row& r) { return value(r, "max_isr_cycles"); });
  auto margin = -peak(
      rows, [](const Row& r) { return -value(r, "min_deadline_margin"); });
  stats["min_deadline_margin"] = margin;
  b.metrics[label] = stats;
  b.check(label + "_frequency",
          std::abs(value(rows.last(), "pwm_hz") - hz) <= hz * .01,
          rows.last()["pwm_hz"]);
  b.check(label + "_no_overrun",
          margin > 0 && unchanged(rows.first(), rows.last()));
}
// CAN
// 可选。切频后先等反馈重新有效，再比较同条件阶跃；只有走完扫频才恢复原频率。
void p6(Experiment& b) {
  auto s = stepSettings(b);
  double rate = b.config("pwm_hz");
  if (b.can) {
    canLoad(b, s.amps);
  } else {
    b.pending("can_load_and_watchdog",
              "Run with a terminated CAN bus and adapter arguments");
  }
  for (int hz : {20000, 30000, 40000}) {
    rateStep(b, s, hz);
  }
  b.set("pwm_hz", rate);
}
}  // namespace
// 用带符号目标归一化，使负向阶跃沿与正向一样按向上越过阈值处理。
Row stepResponse(const Rows& rows, double target, double tolerance, double hz) {
  if (rows.isEmpty()) {
    return {{"iq_rise_10_90_s", QJsonValue::Null},
            {"iq_settled_in_capture_s", QJsonValue::Null},
            {"iq_overshoot_a", QJsonValue::Null}};
  }
  QList<double> times{0};
  int lastOutside = -1;
  double peakRatio = -infinity;
  for (int i = 0; i < rows.size(); ++i) {
    if (i) {
      times << times.last() +
                   quint32(quint32(value(rows[i], "tick")) - quint32(value(rows[i - 1], "tick"))) / hz;
    }
    double iq = value(rows[i], "iq");
    peakRatio = std::max(peakRatio, iq / target);
    if (std::abs(iq - target) > tolerance) {
      lastOutside = i;
    }
  }
  auto crossing = [&](double level) {
    for (int i = 1; i < rows.size(); ++i) {
      double before = value(rows[i - 1], "iq") / target, after = value(rows[i], "iq") / target;
      if (before < level && after >= level) {
        // 在线性插值下估计相邻样点之间的越过时刻，避免将上升时间量化为整采样周期。
        return times[i - 1] + (times[i] - times[i - 1]) * (level - before) / (after - before);
      }
    }
    return required;
  };
  double rise = value(rows.first(), "iq") / target < .1 ? crossing(.9) - crossing(.1) : required;
  return {{"iq_rise_10_90_s", std::isfinite(rise) ? QJsonValue(rise) : QJsonValue::Null},
          {"iq_settled_in_capture_s",
           rows.size() - lastOutside - 1 >= 3 ? QJsonValue(times[lastOutside + 1]) : QJsonValue::Null},
          {"iq_overshoot_a", std::abs(target) * std::max(0., peakRatio - 1)}};
}
void runStage(Experiment& b) {
  static const QMap<QString, void (*)(Experiment&)> handlers{{"P0", p0}, {"P1", p1}, {"P2", p2}, {"P3", p3},
                                                             {"P4", p4}, {"P5", p5}, {"P6", p6}};
  handlers.value(b.stage)(b);
}
void runTrial(Experiment& b) {
  if (b.settings["action"] == "can-watchdog") {
    if (!b.can) {
      fail("CAN trial requires adapter");
    }
    b.recordParameters(servoKeys);
    canLoad(b, stepSettings(b).amps, true, false, false);
    return;
  }
  if (b.settings["action"] == "can-load") {
    if (!b.can) {
      fail("CAN trial requires adapter");
    }
    b.recordParameters(servoKeys);
    canLoad(b, stepSettings(b).amps, false, false);
    return;
  }
  if (b.settings["action"] == "rate-step") {
    const double hz = b.setting("pwm_hz", required, 20000, 40000);
    if (hz != 20000 && hz != 30000 && hz != 40000) {
      fail("Expected PWM rate 20000/30000/40000");
    }
    const auto rate = b.config("pwm_hz");
    const auto step = stepSettings(b);
    rateStep(b, step, int(hz));
    b.set("pwm_hz", rate);
    return;
  }
  if (b.settings["action"] == "compensation") {
    const auto key = b.settings["key"].toString();
    const QMap<QString, QString> names{
        {"encoder_correction_enabled", "encoder_comparison"},
        {"cogging_enabled", "cogging_comparison"},
        {"deadtime_comp_v", "deadtime_comparison"}};
    if (!names.contains(key)) {
      fail("Unknown compensation key");
    }
    const double speed = b.setting("comparison_speed_turns_s", required,
                                   .000001, b.config("velocity_limit_turns_s"));
    const double hold = b.setting("comparison_s", 2, 1, 60);
    const double stop = b.setting("stop_timeout_s", required, .1, 30);
    b.recordParameters(servoKeys + positionKeys);
    checkCascadeTarget(b, false, static_cast<float>(speed));
    const double before = b.config(key);
    const double scale = key == "deadtime_comp_v"
                             ? before
                             : b.config(key == "cogging_enabled"
                                            ? "cogging_scale_a"
                                            : "encoder_correction_scale_turns");
    const auto verified = compareCompensation(
        b, names[key], key, key == "deadtime_comp_v" ? before : 1, scale, speed,
        hold, stop);
    b.set(key, before);
    if (verified["executed"].toBool()) {
      b.check("compensation_motion_valid",
              verified["motion_valid"].toBool() &&
                  verified["captures"].toInt() == 4);
      b.check("compensation_pwm_off", verified["stopped_valid"].toBool());
    }
    return;
  }
  if (b.settings["action"] == "torque-ff") {
    b.recordParameters(servoKeys + positionKeys);
    const double hold = b.setting("hold_s", 2, .5, 20);
    const double stop = b.setting("stop_timeout_s", required, .1, 30);
    const double limit = std::min(
        b.config("torque_limit_nm"),
        b.config("torque_constant_nm_per_a") * b.config("current_limit_a"));
    const double torque = b.setting("torque_ff_nm", required, -limit, limit);
    if (!torque) {
      fail("Expected nonzero torque_ff_nm");
    }
    const double thold = b.setting("torque_ff_hold_s", .2, .1, .5);
    const double bound =
        b.setting("torque_ff_max_travel_turns", required, .000001);
    checkCascadeTarget(b, true);
    b.start("position");
    const auto verified = torqueFeedforward(b, torque, thold, bound, hold);
    b.check("torque_ff_motion_bounds", verified["applied_bounds"].toBool());
    b.check("torque_ff_recovery_bounds", verified["recovery_bounds"].toBool());
    b.stop(stop);
    b.check("torque_ff_pwm_off", isIdle(b.statusRows.last()));
    return;
  }
  if (b.settings["action"] == "mode-switch") {
    b.recordParameters(servoKeys + positionKeys);
    const double hold = b.setting("hold_s", 2, .5, 20);
    const double stop = b.setting("stop_timeout_s", required, .1, 30);
    const double maximum = b.setting("max_switch_iq_a", required, .000001);
    checkCascadeTarget(b, true);
    b.start("position");
    b.capture("mode_switch_position", hold, .05);
    b.stop(stop);
    switchCurrent(b, stop, maximum);
    return;
  }
  if (b.settings["action"] == "velocity") {
    b.recordParameters(servoKeys + positionKeys);
    const double hold = b.setting("hold_s", 2, .5, 60);
    const double stop = b.setting("stop_timeout_s", required, .1, 30);
    const double limit = b.config("velocity_limit_turns_s");
    const double speed = b.setting("speed_turns_s", required, -limit, limit);
    if (!speed) {
      fail("Expected nonzero speed_turns_s");
    }
    const double error =
        b.setting("max_velocity_error_turns_s", required, .000001);
    checkCascadeTarget(b, false, static_cast<float>(speed));
    b.start("position");
    velocityMove(b, std::abs(speed), speed > 0 ? 1 : -1, hold, error);
    const double stopDeadline = b.seconds() + stop;
    b.call("velocity 0");
    int settled = 0;
    Row reference;
    // 先完成轨迹减速并连续观察低速，再切换到电流停机；避免在速度仍非零时直接释放转矩。
    const auto stopped = b.wait(
        "velocity_decelerated",
        [&](const Row& row) {
          if (row["state"] != "position" || !flag(row, "pwm") ||
              !flag(row, "fresh") || !flag(row, "position_valid")) {
            settled = 0;
            return false;
          }
          reference = b.call("motion");
          settled = value(reference, "reference_velocity_turns_s") == 0 &&
                            std::abs(value(row, "velocity")) < .05
                        ? settled + 1
                        : 0;
          return settled >= 3;
        },
        std::max(0.0, stopDeadline - b.seconds()));
    const double remaining = stopDeadline - b.seconds();
    if (remaining <= 0)
      fail("velocity deceleration exhausted the stop timeout");
    b.metrics["velocity_deceleration"] = Row{
        {"reference_velocity_turns_s", reference["reference_velocity_turns_s"]},
        {"observed_velocity_turns_s", stopped["velocity"]},
        {"consecutive_samples", settled}};
    b.stop(remaining);
    b.check("velocity_deceleration_confirmed", true);
    return;
  }
  if (b.settings["action"] == "position-move") {
    b.recordParameters(servoKeys + positionKeys);
    const double hold = b.setting("hold_s", 2, .5, 20);
    const double stop = b.setting("stop_timeout_s", required, .1, 30);
    const double distance = b.setting("move_turns", required, -1000, 1000);
    if (!distance) {
      fail("Expected nonzero move_turns");
    }
    const double error =
        b.setting("max_position_error_turns", required, .000001);
    const double d = b.setting("move_trace_decimation", 0, 0, 500);
    if (std::floor(d) != d) {
      fail("move_trace_decimation must be integral");
    }
    checkCascadeTarget(b, true);
    b.start("position");
    positionMove(b, std::abs(distance), distance > 0 ? 1 : -1, hold, error, d);
    b.stop(stop);
    return;
  }
  if (b.settings["action"] == "position-hold") {
    b.recordParameters(servoKeys + positionKeys);
    const double hold = b.setting("hold_s", 2, .5, 20);
    const double error =
        b.setting("max_position_error_turns", required, .000001);
    const double stop = b.setting("stop_timeout_s", required, .1, 30);
    checkCascadeTarget(b, true);
    b.start("position");
    positionHold(b, hold, error);
    b.stop(stop);
    return;
  }
  if (b.settings["action"] == "controlled-stop") {
    b.recordParameters(servoKeys);
    controlledStop(b, stepSettings(b));
    return;
  }
  if (b.settings["action"] == "saturation") {
    b.recordParameters(servoKeys);
    saturation(b, stepSettings(b));
    return;
  }
  if (b.settings["action"] == "fault") {
    const QMap<QString, int> faults{
        {"adc", 1}, {"spi", 2}, {"overrun", 4}, {"break", 5}};
    const auto name = b.settings["fault"].toString();
    if (!faults.contains(name)) {
      fail("Expected fault adc/spi/overrun/break");
    }
    injectFault(b, {name, faults[name]}, false);
    return;
  }
  if (b.settings["action"] == "pwm") {
    QJsonArray duties;
    duties.append(b.settings.value("duty").toArray({.5, .5, .5}));
    b.settings["duties"] = duties;
    timedPwm(b);
    return;
  }
  if (b.settings["action"] == "handturn") {
    handturn(b);
    return;
  }
  if (b.settings["action"] == "zero-noise") {
    zeroNoise(b);
    return;
  }
  if (b.settings["action"] == "cal-cancel") {
    const double before = b.config("phase_resistance_ohm");
    b.power("cal r");
    b.wait(
        "cal_r_before_cancel",
        [](const Row& r) { return r["state"] == "calibration"; }, 1);
    b.stop(1);
    const auto stopped = b.status("cal_r_cancelled");
    const double after = b.config("phase_resistance_ohm");
    b.check("cal_cancel_pwm_off", isIdle(stopped));
    b.metrics["cal_cancel"] = Row{{"cal_failure", stopped["cal_failure"]},
                                  {"resistance_before_ohm", before},
                                  {"resistance_after_ohm", after}};
    // cal_failure=2 为 kCancelled；stop 应答和 idle 不能证明取消。
    if (stopped["cal_failure"] == 2) {
      b.check("cal_cancel_reason", true);
      b.check("cal_cancel_original_resistance", float(before) == float(after));
    } else {
      b.pending("cal_cancel_reason",
                "未观察到取消原因；正常完成抢先时不证明取消。");
      b.pending("cal_cancel_original_resistance",
                "未确认取消，前后阻值仅留档。");
    }
    return;
  }
  if (b.settings["action"] == "identify") {
    b.check("idle_pwm_off", isIdle(b.status("initial")));
    return;
  }
  if (b.settings["action"] != "cal" && b.settings["action"] != "iq-step") {
    fail("Unknown trial action");
  }
  bool cal = b.settings["action"] == "cal";
  QString kind = cal ? b.settings["kind"].toString() : "current";
  auto r = ready(b.port, kind);
  // 就绪结果原样记入 metrics，失败记录里仍保留固件给出的原因。
  b.metrics["readiness"] = r;
  if (!r["ready"].toBool()) {
    fail("ready " + kind + ": " + r["reason"].toString() + " — " + r["hint"].toString());
  }
  if (cal) {
    // 标定参数会改变结果，与回读值一起写入 result.json，便于复现本轮条件。
    b.recordParameters(servoKeys + positionKeys + calibrationKeys);
    calibrate(b, kind, b.setting("timeout_s"));
    return;
  }
  b.recordParameters(servoKeys);
  Step s{b.setting("amps", required, -100, 100), b.setting("hold_s"), b.setting("timeout_s"),
         int(b.setting("trace_decimation"))};
  if (std::abs(s.amps) > b.config("current_limit_a")) {
    fail("Step exceeds current limit");
  }
  double tolerance = b.setting("max_iq_error_a"), id = b.setting("max_id_a");
  QString label = s.amps > 0 ? "iq_positive" : "iq_negative";
  auto data = currentStep(b, label, s, tolerance);
  auto stats = b.metrics[label].toObject();
  auto response =
      stepResponse(data.trace, s.amps, tolerance,
                   data.trace.isEmpty() ? 0 : value(b.info, "tick_hz"));
  if (!b.actions[label].toObject().value("evidence_sufficient").toBool(true)) {
    response["iq_rise_10_90_s"] = QJsonValue::Null;
    response["iq_settled_in_capture_s"] = QJsonValue::Null;
  }
  for (auto it = response.begin(); it != response.end(); ++it) {
    stats[it.key()] = it.value();
  }
  b.metrics[label] = stats;
  stepChecks(b, label, data, s.amps, tolerance, id, true);
}
}  // namespace bench
