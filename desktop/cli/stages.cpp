#include <QThread>
#include <algorithm>
#include <cmath>
#include <numeric>

#include "../../communication/can_protocol.h"
#include "experiment.hpp"

namespace bench {
const QMap<QString, QStringList>& stageDescriptions() {
  static const QMap<QString, QStringList> stages{
      {"P0",
       {"MCU clock, sampling cadence, outputs off", "measure HSE/clock and six idle/reset levels at FD6288",
        "record SWD and linked Flash/RAM"}},
      {"P1",
       {"Passive current and encoder measurements",
        "apply calibrated positive/negative currents for A/B/C mapping and gain",
        "scope both encoder frames and record parity/magnet error/recovery",
        "repeat zero/gain at bench temperatures"}},
      {"P2",
       {"Timed PWM, independent deadline and break",
        "scope PWM polarities, effective deadtime, one ADC trigger/cycle and aperture",
        "scope six gate inputs during injected faults and physical COMP1/COMP3 break",
        "record independently measured R/L, pole pairs, direction, offset, and current limits"}},
      {"P3",
       {"Current step, voltage saturation and ramped stop",
        "compare external phase current and voltage during steps, saturation and PWM-off"}},
      {"P4",
       {"Hold, position/velocity reversal and mode switch",
        "measure Kt convention, independent motion reference, and load-disturbance recovery"}},
      {"P5",
       {"Motor calibration and compensation comparisons",
        "repeat calibrations under different settings and at bench temperatures",
        "verify cancellation/failure and independent encoder/torque/hold error before/after",
        "save parameters then verify restoration after reset"}},
      {"P6",
       {"CAN load and timeout, Flash checks, and PWM rate comparison",
        "verify CAN disconnect/error recovery and bus utilization with an analyzer",
        "power-cycle and interrupt Flash writes at specified points",
        "record scope timing, efficiency, temperature, and dynamics at each rate"}}};
  return stages;
}
namespace {
const QStringList servoKeys =
    QString(
        "pwm_hz sample_fraction min_duty deadtime_ns deadline_margin_ns bus_voltage_v "
        "phase_resistance_ohm phase_inductance_h current_bandwidth_hz current_limit_a trip_current_a "
        "velocity_limit_turns_s "
        "stop_ramp_a_s command_timeout_ms pole_pairs direction electrical_offset_rad pll_filter_hz "
        "angle_delay_us "
        "gain_a gain_b gain_c offset_a offset_b offset_c current_zero_valid_mask deadtime_comp_v "
        "deadtime_blend_a "
        "cogging_enabled cogging_scale_a encoder_correction_enabled encoder_correction_scale_turns "
        "resistance_feedforward_enabled "
        "inductance_feedforward_enabled back_emf_feedforward_enabled torque_constant_nm_per_a iq_slew_a_s "
        "soft_velocity_turns_s "
        "soft_min_turns soft_max_turns")
        .split(' ');
const QStringList positionKeys =
    QString(
        "position_kp position_ki position_kd position_integral_limit_nm torque_limit_nm "
        "trajectory_velocity_turns_s trajectory_accel_turns_s2 inertia_kg_m2 friction_positive_nm "
        "friction_negative_nm "
        "friction_blend_turns_s following_position_turns following_velocity_turns_s following_timeout_ms")
        .split(' ');
const QMap<QString, QStringList> calibrations{
    {"r", {"phase_resistance_ohm"}},
    {"l", {"phase_inductance_h"}},
    {"commutation", {"direction", "electrical_offset_rad", "commutation_calibrated"}},
    {"encoder", {"direction", "electrical_offset_rad", "encoder_correction_scale_turns"}},
    {"cogging", {"cogging_scale_a"}}};
const double required = std::numeric_limits<double>::quiet_NaN();
using Measure = std::function<double(const Row&)>;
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
double magnitude(const Rows& rows, QString key) {
  return peak(rows, [&](const Row& r) { return std::abs(value(r, key)); });
}
Rows tail(const Rows& r) {
  return r.last(std::max<qsizetype>(1, r.size() / 4));
}
bool all(const Rows& rows, const Predicate& f) {
  return std::all_of(rows.begin(), rows.end(), f);
}
double travel(const Row& r, const Row& start) {
  return value(r, "position_whole") - value(start, "position_whole") + value(r, "position_turn") -
         value(start, "position_turn");
}
bool unchanged(const Row& a, const Row& b, QStringList extra = {}) {
  extra.append({"adc_errors", "spi_errors", "timing_errors", "overruns"});
  for (const auto& key : extra) {
    if (value(a, key) != value(b, key)) {
      return false;
    }
  }
  return true;
}
bool feedback(const Row& r) {
  return flag(r, "fresh") && flag(r, "encoder_valid") && flag(r, "position_valid");
}
void p0(Experiment& b) {
  double hz = value(b.info, "tick_hz"), tolerance = b.setting("rate_error_fraction", .03, 0, .2);
  auto rows = b.capture("idle_clock", b.setting("sample_s", 2, 1, 10));
  auto delta = [&](QString key) {
    return quint32(quint32(value(rows.last(), key)) - quint32(value(rows.first(), key)));
  };
  double ticks = delta("tick"), rate = ticks ? delta("cycle") * hz / ticks : 0;
  b.check("g431_device_id", (quint32(value(b.info, "device_id")) & 0xfff) == 0x468, b.info["device_id"]);
  b.check("sysclk_and_tick_hz", hz == 170000000 && value(b.info, "sysclk_hz") == hz);
  b.check("board_initialization", flag(rows.first(), "started") && !flag(rows.first(), "config_error"));
  b.check("idle_pwm_off", all(rows, isIdle));
  b.check("20khz_sync_rate", std::abs(rate - 20000) <= 20000 * tolerance, rate);
  b.check("no_sampling_errors", unchanged(rows.first(), rows.last()));
}
void p1(Experiment& b) {
  double noise = b.setting("max_zero_noise_a", required, .000001),
         seconds = b.setting("handturn_s", 15, 3, 60);
  double distance = b.setting("min_handturn_turns", 1, .001),
         maxJump = b.setting("max_position_jump_turns", .3, .001, .49);
  b.note("Keep the rotor stationary at zero phase current.");
  b.call("zero");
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
  b.note(QString("Turn the shaft more than %1 turns and reverse within %2 s.").arg(distance).arg(seconds));
  rows = b.capture("handturn", seconds, .05);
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
void p2(Experiment& b) {
  int duration = int(b.setting("pwm_duration_ms", 700, 250, 10000)),
      inj = int(b.setting("injection_duration_ms", 1500, 500, 10000));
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
    b.call("trace arm 1");
    b.power("pwm " + values.join(' ') + " " + QString::number(duration));
    b.wait(label, [](const Row& s) { return s["state"] == "pwm_test" && flag(s, "pwm"); }, duration / 1000.);
    b.idle(label + "_auto_off", duration / 1000. + 1);
    auto last = b.trace(label).last();
    bool ok = true;
    for (int j = 0; j < 3; ++j) {
      ok &= std::abs(value(last, QStringList{"da", "db", "dc"}[j]) - d[j].toDouble()) <= .002;
    }
    b.check(label + "_duty", ok, d);
  }
  for (const auto& item : QList<QPair<QString, int>>{{"adc", 1}, {"spi", 2}, {"overrun", 4}, {"break", 5}}) {
    auto label = "inject_" + item.first;
    b.power("pwm 0.5 0.5 0.5 " + QString::number(inj));
    b.wait(label, [](const Row& s) { return s["state"] == "pwm_test" && flag(s, "pwm"); }, inj / 1000.);
    b.call("inject " + item.first);
    auto s = b.wait(label, [](const Row& r) { return r["state"] == "fault"; }, 1, true);
    bool off = !flag(s, "pwm") && !flag(s, "armed");
    b.check(label + "_latched_and_off", value(s, "board_fault") == item.second && off, s);
    if (!off) {
      fail(label + ": bridge still active");
    }
    b.wait(
        label + "_cause_cleared", [](const Row& r) { return flag(r, "fresh") && flag(r, "encoder_valid"); },
        1, true);
    b.call("clear");
    b.idle(label + "_clear");
  }
}
struct Step {
  double amps, hold, stop;
  int decimation;
};
Step stepSettings(Experiment& b) {
  return {b.setting("step_a", required, .000001, b.config("current_limit_a")), b.setting("hold_s", .5, .2, 5),
          b.setting("stop_timeout_s", required, .1, 30), int(b.setting("trace_decimation", 16, 1, 500))};
}
struct StepData {
  Rows status, trace;
};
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
  b.call("trace arm " + QString::number(s.decimation));
  auto cmd = "iq " + decimal(s.amps);
  b.call(cmd);
  auto rows = b.capture(label, s.hold, .05);
  b.stop(s.stop);
  b.check(label + "_current_mode",
          all(rows, [](const Row& r) { return r["state"] == "current" && flag(r, "pwm"); }));
  return {rows, b.trace(label, {{"command", cmd}, {"decimation", s.decimation}, {"hold_s", s.hold}})};
}
void stepChecks(Experiment& b, QString label, const StepData& data, double target, double tolerance,
                double maxId, bool checkSign) {
  double avg = mean(tail(data.status), [](const Row& r) { return value(r, "iq"); }),
         error = std::abs(avg - target);
  double id = std::max(magnitude(data.status, "id"), magnitude(data.trace, "id"));
  b.check(label + "_tracking", error <= tolerance && (!checkSign || avg * target > 0), error);
  b.check(label + "_id_peak", id <= maxId, id);
  b.check(label + "_deadline",
          all(data.status, [](const Row& r) { return value(r, "deadline_margin") > 0; }));
}
void p3(Experiment& b) {
  if (b.config("pwm_hz") != 20000) {
    fail("P3 requires the 20 kHz baseline");
  }
  const auto s = stepSettings(b);
  double sat = b.setting("saturation_a", required, s.amps, b.config("current_limit_a")),
         seconds = b.setting("saturation_s", .2, .1, 2);
  double tolerance = b.setting("max_iq_error_a", required, .000001),
         maxId = b.setting("max_id_a", required, .000001);
  double maxRecovery = b.setting("max_recovery_error_a", required, .000001);
  b.recordParameters(servoKeys);
  for (int sign : {1, -1}) {
    QString label = sign > 0 ? "iq_positive" : "iq_negative";
    auto op = s;
    op.amps *= sign;
    auto data = currentStep(b, label, op);
    stepChecks(b, label, data, op.amps, tolerance, maxId, false);
  }
  auto arm = "trace arm " + QString::number(s.decimation), cmd = "iq " + decimal(sat),
       recover = "iq " + decimal(s.amps);
  b.start("current");
  b.call(arm);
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
  b.check("voltage_limit_observed", !all(saturated + trace, unlimited));
  b.check("recovered_after_saturation", error <= maxRecovery && all(recovery, unlimited), error);
  b.start("current");
  b.call(recover);
  b.capture("stop_initial_current", s.hold, .05);
  b.call(arm);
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
  b.check("controlled_stop_reference_monotonic", monotonic,
          Row{{"first_a", std::abs(value(stopped.first(), "iq_ref"))}, {"last_a", prev}});
  b.check("controlled_stop_pwm_off", isIdle(b.status("stop_final")));
}
Rows motion(Experiment& b, QString label, double speed, double hold) {
  b.call("velocity " + decimal(speed));
  return b.capture(label, hold, .05);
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
  if (torque) {
    double limit = std::min(b.config("torque_limit_nm"),
                            b.config("torque_constant_nm_per_a") * b.config("current_limit_a"));
    if (std::abs(torque) > limit) {
      fail("Torque feedforward exceeds configured limits");
    }
    thold = b.setting("torque_ff_hold_s", .2, .1, .5);
    bound = b.setting("torque_ff_max_travel_turns", required, .000001, distance);
  }
  b.start("position");
  auto holdRows = b.capture("position_hold", hold, .05);
  double drift = peak(holdRows, [&](const Row& r) { return std::abs(travel(r, holdRows.first())); });
  b.check("position_hold_drift", drift <= posError, drift);
  for (int sign : {1, -1}) {
    QString label = sign > 0 ? "position_forward" : "position_reverse";
    auto start = b.status(label + "_initial");
    auto cmd = "move " + decimal(sign * distance);
    if (d) {
      b.call("trace arm " + decimal(d));
    }
    b.call(cmd);
    auto rows = b.capture(label, hold, .05);
    double err = mean(tail(rows), [&](const Row& r) { return travel(r, start); }) - sign * distance;
    b.check(label + "_error", std::abs(err) <= posError, err);
    if (d) {
      for (const auto& r : b.trace(label, {{"command", cmd}, {"decimation", d}, {"hold_s", hold}})) {
        for (const auto* key : {"velocity_ref", "acceleration_ref", "position_error"}) {
          (void)value(r, key);
        }
      }
    }
  }
  if (torque) {
    auto start = b.status("torque_ff_initial");
    auto bounded = [&](const Row& r) {
      return r["state"] == "position" && flag(r, "pwm") && flag(r, "position_valid") &&
             std::abs(travel(r, start)) <= bound;
    };
    b.call("torque_ff " + decimal(torque));
    auto rows = b.capture("torque_ff", thold, .05, true, bounded);
    b.call("torque_ff 0");
    b.capture("torque_ff_recovery", hold, .05, true, bounded);
    b.metrics["torque_ff"] =
        Row{{"command_nm", torque},
            {"hold_s", thold},
            {"peak_iq_a", magnitude(rows, "iq")},
            {"peak_travel_turns", peak(rows, [&](const Row& r) { return std::abs(travel(r, start)); })}};
  }
  for (int sign : {1, -1}) {
    QString label = sign > 0 ? "velocity_forward" : "velocity_reverse";
    auto rows = motion(b, label, sign * speed, hold);
    double err = mean(tail(rows), [](const Row& r) { return value(r, "velocity"); }) - sign * speed;
    b.check(label + "_error", std::abs(err) <= velError, err);
  }
  b.stop(stop);
  b.start("current");
  auto rows = b.capture("position_to_current", .4, .05);
  b.stop(stop);
  auto iq = magnitude(rows, "iq");
  b.check("switch_to_zero_current", iq <= maxSwitch, iq);
}
void calibrate(Experiment& b, QString kind, double timeout) {
  auto label = "cal_" + kind;
  b.note(QString("Running %1 calibration (timeout %2 s)").arg(kind).arg(timeout));
  b.power("cal " + kind);
  const bool windows = kind == "r" && b.info["fw"].toInt(1) >= 2;
  Row s;
  try {
    s = b.idle(label, timeout);
  } catch (...) {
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
  b.check(label + "_complete", value(s, "cal_progress") >= .999 && value(s, "cal_failure") == 0,
          Row{{"cal_progress", s["cal_progress"]}, {"cal_failure", s["cal_failure"]}});
  Row result;
  for (const auto& key : calibrations[kind]) {
    result[key] = b.config(key);
  }
  b.metrics[label] = result;
  if (kind == "r" || kind == "l") {
    b.check(label + "_positive", value(result, calibrations[kind].first()) > 0, result);
  }
  if (kind == "encoder" || kind == "cogging") {
    for (int i = 0; i < 256; ++i) {
      auto r = b.call("table " + kind + " " + QString::number(i));
      r["label"] = label;
      r["mechanical_turn"] = i / 256.;
      r["decoded"] = value(r, "value") * value(r, "scale") / (kind == "encoder" ? 127 : 32767);
      b.tableRows << r;
    }
  }
}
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
  }
  QMap<QString, double> timeouts;
  for (auto v : sequence) {
    auto kind = v.toString();
    if (!calibrations.contains(kind)) {
      fail("Unknown calibration " + kind);
    }
    timeouts[kind] = b.setting(kind + "_timeout_s", required, .5, 1800);
  }
  if (b.settings["cancel_resistance_calibration"].toBool()) {
    b.power("cal r");
    b.wait("cal_r_before_cancel", [](const Row& r) { return r["state"] == "calibration"; }, 1);
    b.stop(1);
    b.check("cal_cancel_pwm_off", isIdle(b.status("cal_r_cancelled")));
  }
  for (auto v : sequence) {
    calibrate(b, v.toString(), timeouts[v.toString()]);
  }
  if (!compare) {
    return;
  }
  auto encoder = b.config("encoder_correction_enabled"), cogging = b.config("cogging_enabled"),
       deadtime = b.config("deadtime_comp_v");
  b.set("cogging_enabled", 0);
  auto measure = [&](QString name, QString key, double enabled, double scale) {
    if (!(scale > 0)) {
      b.pending(name, "Configure a measured nonzero compensation scale");
      return;
    }
    Row result;
    for (bool on : {false, true}) {
      b.set(key, on ? enabled : 0);
      b.start("position");
      for (int sign : {1, -1}) {
        QString label = key + (on ? "_on_" : "_off_") + (sign > 0 ? "forward" : "reverse");
        auto rows = tail(motion(b, label, sign * speed, hold));
        result[label] = Row{
            {"velocity_error_rms_turns_s",
             std::sqrt(
                 mean(rows, [&](const Row& r) { return std::pow(value(r, "velocity") - sign * speed, 2); }))},
            {"iq_rms_a", std::sqrt(mean(rows, [](const Row& r) { return std::pow(value(r, "iq"), 2); }))}};
      }
      b.stop(stop);
    }
    b.metrics[name] = result;
  };
  measure("encoder_comparison", "encoder_correction_enabled", 1, b.config("encoder_correction_scale_turns"));
  b.set("encoder_correction_enabled", encoder);
  measure("cogging_comparison", "cogging_enabled", 1, b.config("cogging_scale_a"));
  b.set("cogging_enabled", cogging);
  measure("deadtime_comparison", "deadtime_comp_v", deadtime, deadtime);
}
void canLoad(Experiment& b, double step) {
  double duration = b.setting("can_load_s", 2, .5, 30), freq = b.setting("can_load_hz", 40, 1, 1000);
  double fraction = b.setting("can_measured_rate_fraction", .7, .1, 1),
         watchdog = b.config("command_timeout_ms") / 1000;
  if (1 / freq >= watchdog / 2) {
    fail("CAN load frequency is too low for watchdog");
  }
  auto base = b.status("can_baseline");
  b.powered = true;
  b.canTimeout = watchdog;
  auto exchange = [&](int op, float v, QString label) {
    auto reply = b.can->exchange(op, v, std::min(.2, watchdog / 3));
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
    if (r["state"] != 2 || value(r, "fault") != 0) {
      fail("Unexpected CAN current-loop state");
    }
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
  auto off = b.wait("can_watchdog", [](const Row& r) { return r["state"] == "fault"; }, watchdog + 1, true);
  double delay = b.seconds() - last;
  bool disabled = !flag(off, "pwm") && !flag(off, "armed");
  b.check("can_watchdog_irq_off", value(off, "fault") == 6 && disabled,
          Row{{"observed_after_s", delay}, {"state", off["state"]}, {"fault", off["fault"]}});
  b.check("can_watchdog_host_timing", delay >= std::max(0., watchdog - .1) && delay <= watchdog + .3, delay);
  if (!disabled) {
    fail("CAN watchdog left outputs active");
  }
  b.check("can_load_rate", count / elapsed >= freq * fraction, count / elapsed);
  b.check("can_load_has_margin", value(during, "min_deadline_margin") > 0, during["min_deadline_margin"]);
  b.check("can_load_no_errors", unchanged(base, off, {"can_errors"}));
  exchange(CAN_CLEAR, 0, "can_clear");
  b.idle("can_clear");
}
void p6(Experiment& b) {
  auto s = stepSettings(b);
  double rate = b.config("pwm_hz");
  if (b.can) {
    canLoad(b, s.amps);
  } else {
    b.pending("can_load_and_watchdog", "Run with a terminated CAN bus and adapter arguments");
  }
  for (int hz : {20000, 30000, 40000}) {
    auto label = "rate_" + QString::number(hz);
    b.set("pwm_hz", hz);
    b.wait(label + "_ready", feedback, 1);
    auto rows = currentStep(b, label, s).status;
    Row stats = b.metrics[label].toObject();
    stats["observed_pwm_hz"] = rows.last()["pwm_hz"];
    stats["max_isr_cycles"] = peak(rows, [](const Row& r) { return value(r, "max_isr_cycles"); });
    auto margin = -peak(rows, [](const Row& r) { return -value(r, "min_deadline_margin"); });
    stats["min_deadline_margin"] = margin;
    b.metrics[label] = stats;
    b.check(label + "_frequency", std::abs(value(rows.last(), "pwm_hz") - hz) <= hz * .01,
            rows.last()["pwm_hz"]);
    b.check(label + "_no_overrun", margin > 0 && unchanged(rows.first(), rows.last()));
  }
  b.set("pwm_hz", rate);
}
}  // namespace
Row stepResponse(const Rows& rows, double target, double tolerance, double hz) {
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
  bool cal = b.settings["action"] == "cal";
  QString kind = cal ? b.settings["kind"].toString() : "current";
  auto r = ready(b.port, kind);
  b.metrics["readiness"] = r;
  if (!r["ready"].toBool()) {
    fail("ready " + kind + ": " + r["reason"].toString() + " — " + r["hint"].toString());
  }
  if (cal) {
    b.recordParameters(servoKeys + positionKeys +
                       QStringList{"calibration_voltage_v", "calibration_current_a",
                                   "calibration_speed_turns_s", "calibration_settle_s",
                                   "calibration_resistance_max_beta_ratio",
                                   "calibration_resistance_target_a"});
    calibrate(b, kind, b.setting("timeout_s"));
    return;
  }
  b.recordParameters(servoKeys);
  Step s{b.setting("amps", required, -100, 100), b.setting("hold_s"), b.setting("timeout_s"),
         int(b.setting("trace_decimation"))};
  if (std::abs(s.amps) > b.config("current_limit_a")) {
    fail("Step exceeds current limit");
  }
  if (63 * s.decimation * value(b.status("iq_step_before_start"), "pwm_dt") > s.hold) {
    fail("Step hold shorter than trace");
  }
  double tolerance = b.setting("max_iq_error_a"), id = b.setting("max_id_a");
  QString label = s.amps > 0 ? "iq_positive" : "iq_negative";
  auto data = currentStep(b, label, s, tolerance);
  auto stats = b.metrics[label].toObject();
  auto response = stepResponse(data.trace, s.amps, tolerance, value(b.info, "tick_hz"));
  for (auto it = response.begin(); it != response.end(); ++it) {
    stats[it.key()] = it.value();
  }
  b.metrics[label] = stats;
  stepChecks(b, label, data, s.amps, tolerance, id, true);
}
}  // namespace bench
