/** @file simulated_board.cpp
 *  @brief 实现工作台离线演练模拟板卡的参数、标定表、音频流与就绪应答。
 */

#include "device/simulated_board.hpp"

#include <QJsonArray>
#include <algorithm>
#include <cmath>

#include "device/simulated_ram_parameters.hpp"
#include "motor/audio_budget.hpp"
#include "motor/tone_sequence.hpp"

using namespace Qt::StringLiterals;

namespace device {

void SimulatedBoard::ensureInitialized() {
  if (initialized_) {
    return;
  }
  initialized_ = true;
  reference_valid_ = true;
  parameters_ = simulatedRamParameters(true);
  parameters_["outer_loop_mode"] = 1;
  parameters_["cascade_position_kp"] = 4.0;
  parameters_["velocity_kp"] = 0.08;
  parameters_["velocity_ki"] = 0.1;
  parameters_["velocity_integral_limit_nm"] = 0;
  parameters_["position_filter_hz"] = 0;
  parameters_["trajectory_decel_turns_s2"] = 0;
  parameters_["trajectory_velocity_turns_s"] = 0.25;
  QJsonArray nodes;
  for (int i = 0; i < 256; ++i) {
    nodes.append(0);
  }
  tables_ = {{"encoder_correction", nodes}, {"cogging", nodes}};
}

void SimulatedBoard::resetRuntime() {
  audio_ = {};
  tones_ = {};
}

bool SimulatedBoard::toneActive(qint64 nowMs) const {
  if (audio_.active) {
    return true;
  }
  return std::any_of(
      tones_.begin(), tones_.end(),
      [nowMs](const ToneSlot& tone) { return tone.ends_at > nowMs; });
}

QJsonObject SimulatedBoard::snapshot() const {
  return {{"source", "simulation"},
          {"board_uid", reply(u"info"_s, 0)["board_uid"]},
          {"parameters", parameters_},
          {"tables", tables_}};
}

bool SimulatedBoard::rebootFromFlash() {
  if (flash_.isEmpty()) {
    return false;
  }
  parameters_ = flash_["parameters"].toObject();
  tables_ = flash_["tables"].toObject();
  return snapshot() == flash_;
}

void SimulatedBoard::setEmergencyStop(bool latched) {
  estop_ = latched;
  if (latched) {
    tones_ = {};
    audio_.active = false;
  }
}

void SimulatedBoard::applyParameters(const QJsonObject& values) {
  if (values.contains("pole_pairs") &&
      values["pole_pairs"] != parameters_["pole_pairs"]) {
    parameters_["commutation_calibrated"] = 0;
    reference_valid_ = false;
  }
  if (values.contains("outer_loop_mode") &&
      values["outer_loop_mode"] != parameters_["outer_loop_mode"]) {
    reference_valid_ = false;
  }
  for (auto it = values.begin(); it != values.end(); ++it) {
    parameters_[it.key()] = it.value();
  }
}

void SimulatedBoard::applyAction(const QString& task,
                                 const QJsonObject& options) {
  if (task == "config.bench-params" || task == "config.position-params") {
    applyParameters(options["values"].toObject());
  } else if (task == "config.save") {
    flash_ = snapshot();
  } else if (task == "sense.zero") {
    parameters_["current_zero_valid_mask"] = 7;
    parameters_["offset_a"] = 2047.9;
    parameters_["offset_b"] = 2048.4;
    parameters_["offset_c"] = 2048.1;
  } else if (task == "cal.r") {
    parameters_["phase_resistance_ohm"] = .806;
  } else if (task == "cal.l") {
    parameters_["phase_inductance_h"] = .000982;
  } else if (task == "cal.rl") {
    parameters_["phase_resistance_ohm"] = .806;
    parameters_["phase_inductance_h"] = .000982;
  } else if (task == "cal.deadtime") {
    parameters_["deadtime_comp_v"] = .025;
  } else if (task == "cal.identify" || task == "cal.identify-no-loop") {
    parameters_["torque_constant_nm_per_a"] = .0362;
    parameters_["friction_positive_nm"] = .00063;
    parameters_["friction_negative_nm"] = .00061;
    parameters_["viscous_nm_s_per_turn"] = .000024;
    parameters_["friction_blend_turns_s"] = .124;
    parameters_["inertia_kg_m2"] = .0000184;
    if (task == "cal.identify") {
      parameters_["velocity_kp"] = .005;
      parameters_["velocity_ki"] = .20;
      parameters_["back_emf_feedforward_enabled"] = 1;
      if (!(parameters_["torque_limit_nm"].toDouble() > 0))
        parameters_["torque_limit_nm"] = .1;
      if (!(parameters_["velocity_limit_turns_s"].toDouble() > 0))
        parameters_["velocity_limit_turns_s"] = 20.0;
      if (!(parameters_["pll_filter_hz"].toDouble() > 0))
        parameters_["pll_filter_hz"] = 350.0;
      if (!(parameters_["cascade_position_kp"].toDouble() > 0))
        parameters_["cascade_position_kp"] = 10.0;
      if (!(parameters_["position_kp"].toDouble() > 0))
        parameters_["position_kp"] = 2.0;
    }
  } else if (task == "cal.commutation" || task == "cal.encoder-basic" ||
             task == "cal.encoder" || task == "cal.encoder-refine" ||
             task == "algorithm.cogging-calibration") {
    const bool cogging = task == "algorithm.cogging-calibration";
    const bool refine = task == "cal.encoder-refine";
    const bool encoder =
        task == "cal.encoder-basic" || task == "cal.encoder" || refine;
    if (!cogging && !refine) {
      parameters_["commutation_calibrated"] = 1;
      parameters_["direction"] = -1;
      parameters_["electrical_offset_rad"] = -.1093;
      parameters_["encoder_correction_enabled"] = int(encoder);
    } else if (refine) {
      parameters_["encoder_correction_enabled"] = 1;
    }
    parameters_["cogging_enabled"] = int(cogging);
    if (encoder || cogging) {
      parameters_[encoder ? "encoder_correction_scale_turns"
                          : "cogging_scale_a"] = encoder ? .0006 : .042;
      QJsonArray nodes;
      for (int i = 0; i < 256; ++i) {
        const double angle = 2 * std::acos(-1.0) * i / 256;
        const double base_encoder = .82 * std::sin(2 * angle - .5) +
                                    .12 * std::sin(angle + .8) +
                                    .06 * std::sin(4 * angle + .2);
        const double refined_encoder =
            refine ? (base_encoder + .08 * std::sin(8 * angle) +
                      .04 * std::cos(6 * angle))
                   : base_encoder;
        const double value =
            encoder ? std::clamp(32767.0 * refined_encoder, -32767.0, 32767.0)
                    : 32767 * (.78 * std::sin(7 * angle) +
                               .22 * std::sin(14 * angle + .5));
        nodes.append(int(std::round(value)));
      }
      tables_[encoder ? "encoder_correction" : "cogging"] = nodes;
    }
  }
}

bool SimulatedBoard::consumeAudio(qint64 nowMs) {
  const auto elapsedMs = std::max<qint64>(0, nowMs - audio_.last_tick_ms);
  audio_.last_tick_ms = nowMs;
  if (!audio_.started_playing) return false;
  const double consumed =
      audio_.sample_hz * (static_cast<double>(elapsedMs) / 1000.0);
  if (audio_.buffered > consumed) {
    audio_.buffered -= consumed;
    audio_.in_underrun = false;
    return false;
  }
  if (audio_.eof_received) {
    // 收到末帧后自然播完停播，不计欠载。
    audio_.active = false;
  } else if (!audio_.in_underrun && audio_.buffered > 0.0) {
    ++audio_.underruns;
    audio_.in_underrun = true;
  }
  audio_.buffered = 0.0;
  return !audio_.active;
}

bool SimulatedBoard::ingestAudioFrame(const QByteArray& frame, qint64 nowMs,
                                      bool& shouldStartTimer) {
  shouldStartTimer = false;
  AudioStreamFrame decoded{};
  if (!AudioFrame_Decode(frame.constData(), static_cast<size_t>(frame.size()),
                         &decoded) ||
      !audio_.active) {
    return false;
  }
  // 固件边收边播。先扣掉已播样本再判断余量，否则缓冲虚高会误丢帧。
  // 末帧之后留给 stepAudio() 结算，由它上报播完。
  if (!audio_.eof_received) consumeAudio(nowMs);
  if (audio_.buffered + decoded.count <= 1024.0) {
    audio_.buffered += decoded.count;
    ++audio_.rx_packets;
    audio_.last_seq = decoded.seq;
    audio_.in_underrun = false;
    if ((decoded.flags & AUDIO_FRAME_FLAG_EOF) != 0U) {
      audio_.eof_received = true;
    }
  } else {
    ++audio_.drops;
  }
  shouldStartTimer = true;
  return true;
}

bool SimulatedBoard::stepAudio(qint64 nowMs, AudioFeedback& out,
                               bool& stopped) {
  if (!audio_.active) {
    stopped = true;
    return false;
  }
  if (audio_.buffered >= 256.0 ||
      (audio_.eof_received && audio_.buffered > 0.0)) {
    audio_.started_playing = true;
  }
  const bool eofFinished = consumeAudio(nowMs);
  stopped = eofFinished;
  out = {};
  out.buffered_samples = static_cast<std::uint16_t>(
      std::clamp(std::lround(audio_.buffered), 0L, 1024L));
  out.capacity_samples = 1024U;
  out.last_seq = audio_.last_seq;
  out.rx_packets = audio_.rx_packets;
  out.underruns = audio_.underruns;
  out.drops = audio_.drops;
  out.state = eofFinished ? AUDIO_STREAM_IDLE
                          : (audio_.started_playing ? AUDIO_STREAM_PLAYING
                                                    : AUDIO_STREAM_PRIMING);
  out.flags = (eofFinished ? 0U : AUDIO_FB_FLAG_ACTIVE) |
              (audio_.d_axis ? AUDIO_FB_FLAG_D_AXIS : 0U);
  out.rms_gain_q12 = 4096U;
  return true;
}

QJsonObject SimulatedBoard::handleToneCommand(const QString& command,
                                              qint64 nowMs) {
  const auto args = command.trimmed().split(u' ', Qt::SkipEmptyParts);
  constexpr int release_ms = 2;
  const auto reject = [](const QString& reason) {
    return QJsonObject{{u"ok"_s, false}, {u"error"_s, reason}};
  };
  if (args[0] == u"audio"_s) {
    if (args[1] == u"stop"_s) {
      audio_.active = false;
      audio_.buffered = 0.0;
      return {{u"ok"_s, true}};
    }
    if (args[1] == u"status"_s) {
      return {{u"ok"_s, true},
              {u"active"_s, audio_.active ? 1 : 0},
              {u"state"_s, audio_.active ? u"playing"_s : u"idle"_s},
              {u"axis"_s, audio_.d_axis ? u"d"_s : u"q"_s},
              {u"buffered"_s, static_cast<int>(audio_.buffered)},
              {u"capacity"_s, 1024},
              {u"last_seq"_s, static_cast<int>(audio_.last_seq)},
              {u"rx_packets"_s, static_cast<int>(audio_.rx_packets)},
              {u"underruns"_s, static_cast<int>(audio_.underruns)},
              {u"drops"_s, static_cast<int>(audio_.drops)}};
    }
  }
  if (args[0] == u"tone"_s && args[1] == u"stop"_s) {
    for (auto& tone : tones_) {
      tone.ends_at = std::min(tone.ends_at, nowMs + release_ms);
    }
    return {{u"ok"_s, true}};
  }
  const auto ready = reply(u"tone"_s, nowMs);
  if (!ready.value(u"ready"_s).toBool()) {
    return reject(ready.value(u"reason"_s).toString());
  }

  const auto& p = parameters_;
  const double resistance = p.value(u"phase_resistance_ohm"_s).toDouble();
  const double inductance = p.value(u"phase_inductance_h"_s).toDouble();
  const auto budget = phasechord::ComputeAudioBudget<double>(
      {p.value(u"bus_voltage_v"_s).toDouble(),
       p.value(u"min_duty"_s).toDouble(),
       p.value(u"deadtime_comp_v"_s).toDouble(),
       p.value(u"current_limit_a"_s).toDouble(),
       p.value(u"trip_current_a"_s).toDouble()},
      true);
  const auto ripple = [resistance, inductance](double hz, double v) {
    return phasechord::EstimateAudioRippleA<double>(hz, v, resistance,
                                                    inductance);
  };
  const auto checkBudget = [&](double extra_v, double extra_a,
                               int skip_channel) -> QString {
    double total_v = extra_v;
    double total_a = extra_a;
    if (audio_.active) {
      total_v += audio_.volts;
      total_a += ripple(audio_.min_hz, audio_.volts);
    }
    for (int index = 0; index < static_cast<int>(tones_.size()); ++index) {
      const auto& tone = tones_[index];
      if (index != skip_channel && tone.ends_at > nowMs) {
        total_v += tone.volts;
        total_a += ripple(tone.hz, tone.volts);
      }
    }
    if (!(total_v <= budget.max_volts)) {
      return u"tone_voltage"_s;
    }
    return total_a <= budget.max_ripple_a ? QString{} : u"tone_current"_s;
  };

  if (args[0] == u"audio"_s) {
    const double pwmHz = p.value(u"pwm_hz"_s).toDouble();
    const double sampleHz = args[2].toDouble();
    const double volts = args[3].toDouble();
    const bool dAxis = args.size() >= 5 && args[4] == u"d"_s;
    const double minHz = args.size() >= 6 ? args[5].toDouble() : 150.0;
    if (!(sampleHz >= 4000.0 && sampleHz <= pwmHz)) {
      return reject(u"audio_sample_rate"_s);
    }
    if (!(minHz >= 100.0 && minHz <= pwmHz / 4.0)) {
      return reject(u"audio_frequency"_s);
    }
    if (!(volts > 0.0)) {
      return reject(u"tone_voltage"_s);
    }
    if (const auto reason = checkBudget(volts, ripple(minHz, volts), -1);
        !reason.isEmpty()) {
      return reject(reason);
    }
    audio_ = {};
    audio_.active = true;
    audio_.d_axis = dAxis;
    audio_.sample_hz = sampleHz;
    audio_.volts = volts;
    audio_.min_hz = minHz;
    audio_.last_tick_ms = nowMs;
    return {{u"ok"_s, true},
            {u"audio"_s, QJsonObject{{u"sample_hz"_s, sampleHz},
                                     {u"v"_s, volts},
                                     {u"axis"_s, dAxis ? u"d"_s : u"q"_s},
                                     {u"min_hz"_s, minHz},
                                     {u"capacity"_s, 1024},
                                     {u"prime"_s, 256},
                                     {u"ripple_a"_s, ripple(minHz, volts)}}}};
  }

  const bool melody = args[1] == u"play"_s;
  bool valid_channel = true;
  const int channel = melody ? 0 : args[1].toInt(&valid_channel);
  if (!valid_channel || channel < 0 ||
      channel >= static_cast<int>(tones_.size())) {
    return reject(u"tone_channel"_s);
  }
  const double volts = args[3].toDouble();
  const auto check = [&](double hz, int duration) -> QString {
    if (!(hz >= 100 && hz <= p.value(u"pwm_hz"_s).toDouble() / 4)) {
      return u"tone_frequency"_s;
    }
    if (duration < 1 || duration > 10000) {
      return u"tone_duration"_s;
    }
    if (!(volts > 0.0)) {
      return u"tone_voltage"_s;
    }
    const auto& current = tones_[channel];
    const auto peak =
        current.ends_at > nowMs ? std::max(volts, current.volts) : volts;
    return checkBudget(peak, ripple(hz, peak), channel);
  };

  if (melody) {
    const auto* sequence =
        phasechord::FindToneMelody(args[2].toLatin1().constData());
    if (!sequence) {
      return reject(u"tone_melody"_s);
    }
    int duration = 0;
    for (unsigned i = 0; i < sequence->count; ++i) {
      const auto& note = sequence->notes[i];
      if (const auto reason = check(note.hz, note.ms); !reason.isEmpty()) {
        return reject(reason);
      }
      duration += note.ms;
    }
    // 演练只模拟序列占用，后续预算按频率最低的音估计纹波。
    const auto* lowest = std::min_element(
        sequence->notes, sequence->notes + sequence->count,
        [](const auto& a, const auto& b) { return a.hz < b.hz; });
    tones_[channel] = {lowest->hz, volts, nowMs + duration + release_ms};
    return {{u"ok"_s, true}};
  }

  const double hz = args[2].toDouble();
  const int duration = args[4].toInt();
  if (const auto reason = check(hz, duration); !reason.isEmpty()) {
    return reject(reason);
  }
  tones_[channel] = {hz, volts, nowMs + duration + release_ms};
  return {{u"ok"_s, true},
          {u"tone"_s, QJsonObject{{u"channel"_s, channel},
                                  {u"hz"_s, hz},
                                  {u"v"_s, volts},
                                  {u"ms"_s, duration},
                                  {u"ripple_a"_s, ripple(hz, volts)}}}};
}

QJsonObject SimulatedBoard::reply(const QString& action, qint64 nowMs) const {
  // 演练数据不参与实板批准。只按本模型支持的 RAM 字段和校准结果推进。
  const auto& p = parameters_;
  if (action == "info") {
    return {{"ok", true},
            {"fw", 6},
            {"device_id", 0x10000468},
            {"build_revision", "simulation-only"},
            {"board_uid", "002900343147501832373433"},
            {"tick_hz", 170000000},
            {"audio", true}};
  }
  const int mask = p["current_zero_valid_mask"].toInt();
  if (action.startsWith(u"get "_s)) {
    const auto key = action.mid(4);
    return p.contains(key)
               ? QJsonObject{{"ok", true}, {"key", key}, {"value", p[key]}}
               : QJsonObject{{"ok", false}};
  }
  if (action == "status") {
    const bool active = toneActive(nowMs);
    return {{"ok", true},
            {"state", estop_ ? "fault" : (active ? "tone" : "idle")},
            {"cycle", 64231},
            {"pwm", int(active)},
            {"armed", int(active)},
            {"tone", int(active)},
            {"velocity", 0},
            {"zero_active", 0},
            {"fresh", 1},
            {"encoder_valid", 1},
            {"position_valid", 1},
            {"raw_valid", QJsonArray{1, 1, 1}},
            {"current_valid",
             QJsonArray{mask & 1, (mask >> 1) & 1, (mask >> 2) & 1}},
            {"pwm_hz", p["pwm_hz"]},
            {"outer_loop_mode", p["outer_loop_mode"]},
            {"fault", estop_ ? 9 : 0},
            {"board_fault", 0}};
  }
  if (action == "tone") {
    if (toneActive(nowMs)) {
      return {{u"ok"_s, true},
              {u"action"_s, action},
              {u"ready"_s, true},
              {u"reason"_s, u"ready"_s}};
    }
    auto ready = reply(u"current"_s, nowMs);
    ready[u"action"_s] = action;
    if (ready.value(u"ready"_s) == true &&
        p.value(u"soft_min_turns"_s).toDouble() <
            p.value(u"soft_max_turns"_s).toDouble() &&
        !reference_valid_) {
      ready[u"ready"_s] = false;
      ready[u"reason"_s] = u"position_reference"_s;
    }
    return ready;
  }
  const bool open_loop = action == "open_loop";
  const bool impedance = action == "impedance";
  const bool calibration = action != "current" && action != "position" &&
                           action != "pwm" && !open_loop && !impedance;
  const bool refine = action == "encoder_refine";
  const bool closed =
      (!calibration && !open_loop) || action == "cogging" || refine;
  const bool position = action == "position" || action == "cogging" || refine;
  QString reason;
  if (estop_)
    reason = "axis_fault";
  else if ((mask & 3) != 3)
    reason = "current_zero";
  else if (action != "pwm" && p["bus_voltage_v"].toDouble() <= 0)
    reason = "bus_voltage";
  else if (action != "pwm" && !open_loop &&
           p["current_limit_a"].toDouble() <= 0)
    reason = "current_limit";
  else if (p["trip_current_a"].toDouble() <=
           ((action == "pwm" || open_loop) ? 0
                                           : p["current_limit_a"].toDouble()))
    reason = "trip_current";
  else if (action == "pwm" || open_loop)
    reason = "ready";
  else if ((closed || action == "commutation" || action == "encoder") &&
           !p["pole_pairs"].toInt())
    reason = "pole_pairs";
  else if ((closed || action == "l") &&
           p["phase_resistance_ohm"].toDouble() <= 0)
    reason = "phase_resistance";
  else if (closed && p["phase_inductance_h"].toDouble() <= 0)
    reason = "phase_inductance";
  else if (closed && !p["commutation_calibrated"].toInt())
    reason = "commutation";
  else if ((position || impedance) &&
           p["torque_constant_nm_per_a"].toDouble() <= 0)
    reason = "torque_constant";
  else if ((position || impedance) && p["torque_limit_nm"].toDouble() <= 0)
    reason = "torque_limit";
  else if ((position || impedance) &&
           p["velocity_limit_turns_s"].toDouble() <= 0)
    reason = "velocity_limit";
  else if (impedance && p["pll_filter_hz"].toDouble() <= 0)
    reason = "pll_filter_hz";
  else if (impedance && !reference_valid_)
    reason = "position_reference";
  else if (position && p["outer_loop_mode"].toInt() == 1 &&
           p["pll_filter_hz"].toDouble() <= 0)
    reason = "pll_filter_hz";
  else if (position && p["outer_loop_mode"].toInt() == 1 &&
           p["velocity_kp"].toDouble() <= 0)
    reason = "velocity_kp";
  else if ((action == "cogging" || refine) &&
           p["outer_loop_mode"].toInt() == 1 &&
           p["cascade_position_kp"].toDouble() <= 0)
    reason = "cascade_position_kp";
  else if ((action == "cogging" || refine) &&
           p["outer_loop_mode"].toInt() == 1 &&
           (!(p["trajectory_velocity_turns_s"].toDouble() > 0.0) ||
            !(static_cast<float>(p["trajectory_velocity_turns_s"].toDouble()) <
              static_cast<float>(p["velocity_limit_turns_s"].toDouble()))))
    reason = "trajectory_velocity_turns_s";
  else if (position && p["outer_loop_mode"].toInt() == 0 &&
           p["position_kp"].toDouble() <= 0 && p["velocity_kp"].toDouble() <= 0)
    reason = "position_kp";
  else if (calibration && !refine &&
           p["calibration_voltage_v"].toDouble() >
               (1.0 - 2.0 * p["min_duty"].toDouble()) *
                   p["bus_voltage_v"].toDouble() / std::sqrt(3.0))
    reason = "calibration_voltage_headroom";
  else if (calibration && p["calibration_current_a"].toDouble() <= 0)
    reason = "calibration_current";
  else if (calibration && p["calibration_settle_s"].toDouble() <= 0)
    reason = "calibration_settle";
  else if (calibration && action != "cogging" && !refine &&
           p["calibration_voltage_v"].toDouble() <= 0)
    reason = "calibration_voltage";
  else if (refine && p["pll_filter_hz"].toDouble() <= 0)
    reason = "pll_filter_hz";
  else if ((action == "commutation" || action == "encoder" ||
            action == "cogging") &&
           p["calibration_speed_turns_s"].toDouble() <= 0)
    reason = "calibration_speed";
  else if (action == "cogging" && p["calibration_speed_turns_s"].toDouble() >=
                                      p["velocity_limit_turns_s"].toDouble())
    reason = "calibration_speed";
  else
    reason = "ready";
  return {{"ok", true},
          {"action", action},
          {"ready", reason == "ready"},
          {"reason", reason}};
}

}  // namespace device
