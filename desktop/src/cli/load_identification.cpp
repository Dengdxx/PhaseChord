/** @file load_identification.cpp
 *  @brief 带载机械参数辨识：预检、分频率激励与录波、拟合及写入 RAM。
 */

#include <QElapsedTimer>
#include <array>
#include <cmath>

#include "cli/experiment.hpp"
#include "commissioning/parameter_identification.hpp"

using namespace Qt::StringLiterals;

namespace bench {
namespace {

constexpr double kTwoPi = 6.2831853071795864769;
constexpr quint8 kPositionState = 3;
// 实测位置允许偏离起点的范围，相对幅值；预检按同一范围核对软行程，因为到达软行程
// 边界后固件会把向外的 Iq 限为零。
constexpr double kTravelRatio = 1.25;
// 连续限幅超过该时长即停机。编码器噪声会造成零星限幅样本，由拟合剔除。
constexpr double kMaxLimitedS = 0.02;

// 在位置模式下施加参考曲线并接收 500 Hz 遥测。时间以采样 tick 计，单位为秒。
class LoadExcitation {
 public:
  LoadExcitation(Experiment& b, double tick_hz, double amplitude)
      : b_(b), tick_hz_(tick_hz), amplitude_(amplitude) {
    b_.port.setStreamCallback([this](const StreamSample& s) { OnFrame(s); });
  }
  ~LoadExcitation() { b_.port.setStreamCallback({}); }
  LoadExcitation(const LoadExcitation&) = delete;
  LoadExcitation& operator=(const LoadExcitation&) = delete;

  // 确认遥测到达后才使能输出，以当前位置为起点。
  void Start() {
    // 旧固件会拒绝该选项。退回基本帧会把外部前馈计入摩擦，因此直接报错。
    if (!flag(b_.call("stream on 500 torque_ff", true), "ok")) {
      fail(u"固件不支持回读外部力矩前馈，请更新固件。"_s);
    }
    last_frame_.start();
    while (!has_tick_) Pump();
    b_.start("position");
    origin_ = position_;
    driving_ = true;
  }

  // 关闭模型前馈跟踪一段正弦并录波，然后回到起点。
  void Sweep(double freq_hz) {
    b_.call("ref sine pos " + decimal(amplitude_) + " " + decimal(freq_hz) +
            " ff=0");
    label_ = "load_" + decimal(freq_hz) + "hz";
    recording_ = true;
    // 多走四分之一周期，在位移极值处退出，此时参考速度为零。
    const double end = seconds_ + 8.25 / freq_hz;
    while (seconds_ < end) Pump();
    recording_ = false;
    b_.call("ref stop");
    Settle(false);
    b_.call("move " + decimal(origin_ - position_));
    Settle(true);
  }

  void Stop(double timeout) {
    driving_ = recording_ = false;
    b_.stop(timeout);
    b_.call("stream off");
  }

  const QList<commissioning::MechanicsSample>& samples() const {
    return samples_;
  }

 private:
  // 回调可能在命令交换途中触发，不能抛异常；首个错误留给 Pump() 抛出。
  void OnFrame(const StreamSample& s) {
    last_frame_.restart();
    const auto m = commissioning::toMechanicsSample(s);
    if (has_tick_) seconds_ += (m.tick - tick_) / tick_hz_;
    tick_ = m.tick;
    has_tick_ = true;
    position_ = m.position_whole + static_cast<double>(m.position_turn);
    if (!recording_ || !(m.voltage_limited || m.current_limited)) {
      unlimited_at_ = seconds_;
    }
    if (recording_) Record(s, m);
    if (!driving_ || !error_.isEmpty()) return;
    if (m.fault != 0 || m.board_fault != 0) {
      error_ = u"板卡故障（fault=%1, board_fault=%2）。"_s.arg(m.fault).arg(
          m.board_fault);
    } else if (m.state != kPositionState || !m.position_valid) {
      error_ = u"轴退出位置模式或位置无效。"_s;
    } else if (std::abs(position_ - origin_) > kTravelRatio * amplitude_) {
      error_ = u"实测位置偏离起点 %1 圈，超过允许的 ±%2 圈。"_s
                   .arg(position_ - origin_, 0, 'g', 4)
                   .arg(kTravelRatio * amplitude_, 0, 'g', 4);
    } else if (seconds_ - unlimited_at_ > kMaxLimitedS) {
      error_ = u"激励期间持续%1限幅，请减小幅值或频率。"_s.arg(
          m.voltage_limited ? u"电压"_s : u"电流"_s);
    }
  }

  void Record(const StreamSample& s, const commissioning::MechanicsSample& m) {
    b_.traceRows.append({{"label", label_},
                         {"sample", static_cast<int>(samples_.size())},
                         {"tick", static_cast<qint64>(m.tick)},
                         {"state", m.state},
                         {"fault", m.fault},
                         {"voltage_limited", m.voltage_limited},
                         {"current_limited", m.current_limited},
                         {"position_whole", m.position_whole},
                         {"position", m.position_turn},
                         {"velocity", m.velocity},
                         {"velocity_ref", s.reference_velocity},
                         {"position_error", s.position_error},
                         {"iq", m.iq},
                         {"iq_ref", s.iq_ref},
                         {"torque_ff", s.torque_ff},
                         {"id", s.id}});
    samples_.append(m);
  }

  // 接收约 10 ms 遥测并按需续发心跳。越界和限幅判断都依赖遥测，因此中断即报错。
  void Pump() {
    b_.port.pumpStream(10);
    if (last_frame_.elapsed() > 250) fail(u"遥测中断超过 250 ms。"_s);
    if (!error_.isEmpty()) fail(error_);
    if (b_.nextPing >= 0 &&
        seconds_ - last_ping_ >= std::min(.1, b_.watchdog / 4)) {
      b_.ping();
      last_ping_ = seconds_;
    }
  }

  // 等到 0.1 s 内位移不超过幅值的 5%；at_origin 为真时还须距起点不超过幅值的
  // 10%。
  void Settle(bool at_origin) {
    const double deadline = seconds_ + 5;
    double anchor = position_;
    double since = seconds_;
    while (seconds_ - since < .1) {
      Pump();
      if (std::abs(position_ - anchor) > .05 * amplitude_ ||
          (at_origin && std::abs(position_ - origin_) > .1 * amplitude_)) {
        anchor = position_;
        since = seconds_;
      }
      if (seconds_ > deadline) {
        fail(at_origin ? u"5 s 内未回到起点，请检查位置环增益与外力矩。"_s
                       : u"激励结束后 5 s 内未停稳。"_s);
      }
    }
  }

  Experiment& b_;
  const double tick_hz_;
  const double amplitude_;
  QList<commissioning::MechanicsSample> samples_;
  QElapsedTimer last_frame_;
  QString label_;
  QString error_;
  quint32 tick_ = 0;
  bool has_tick_ = false;
  bool driving_ = false;
  bool recording_ = false;
  double seconds_ = 0.0;
  double last_ping_ = 0.0;
  double unlimited_at_ = 0.0;
  double position_ = 0.0;
  double origin_ = 0.0;
};

// 使能输出前核对软行程和峰值速度。若等固件在运行中拒绝，已受力的负载会因停机失去支撑。
void CheckTravel(const Experiment& b, const Row& motion, double amplitude,
                 double high_hz) {
  const double soft_min = value(b.parameters, "soft_min_turns");
  const double soft_max = value(b.parameters, "soft_max_turns");
  if (soft_min < soft_max) {
    const double start = value(motion, "referenced_position_turns");
    const double travel = kTravelRatio * amplitude;
    if (start - travel < soft_min || start + travel > soft_max) {
      fail(
          u"起点 %1 圈需要 ±%2 圈行程（幅值加 25% 余量），超出软行程 [%3, %4] 圈。"_s
              .arg(start, 0, 'g', 4)
              .arg(travel, 0, 'g', 4)
              .arg(soft_min, 0, 'g', 4)
              .arg(soft_max, 0, 'g', 4));
    }
  }
  // 串联外环的移动限速由固件保证低于硬超速阈值。
  const QString key = value(b.parameters, "outer_loop_mode") == 1
                          ? "trajectory_velocity_turns_s"
                          : "velocity_limit_turns_s";
  const double limit = value(b.parameters, key);
  const double peak = kTwoPi * high_hz * amplitude;
  if (!(peak < limit)) {
    fail(u"激励峰值速度 %1 turn/s 须低于 %2（当前 %3）。"_s.arg(peak, 0, 'g', 4)
             .arg(key)
             .arg(limit, 0, 'g', 4));
  }
}

}  // namespace

void runLoadIdentification(Experiment& b) {
  const double amplitude = b.setting("amplitude_turns");
  const double low_hz = b.setting("low_hz");
  const double high_hz = b.setting("high_hz");
  const double tick_hz = value(b.info, "tick_hz");

  const auto readiness = ready(b.port, "position");
  if (!readiness["ready"].toBool()) fail(readiness["hint"].toString());
  const auto config = readConfigurationTables(b.port);
  const auto groups = config["parameters"].toObject();
  for (const auto& group : groups) {
    const auto entries = group.toObject();
    for (auto it = entries.begin(); it != entries.end(); ++it) {
      b.parameters[it.key()] = it.value();
    }
  }
  const auto motion = b.call("motion");
  CheckTravel(b, motion, amplitude, high_hz);

  const double stop_timeout = 1 + value(b.parameters, "current_limit_a") /
                                      value(b.parameters, "stop_ramp_a_s");
  LoadExcitation excitation(b, tick_hz, amplitude);
  try {
    excitation.Start();
    excitation.Sweep(low_hz);
    excitation.Sweep(high_hz);
    excitation.Stop(stop_timeout);
  } catch (const std::exception&) {
    // 先受控停机。未能确认停机时保留 powered，由调用方急停。
    try {
      if (b.powered) b.stop(stop_timeout);
      b.port.exchange("stream off");
    } catch (const std::exception& e) {
      b.note(u"受控停机："_s + QString::fromUtf8(e.what()));
    }
    throw;
  }

  std::array<qint16, 256> cogging{};
  const auto table = config["tables"].toObject()["cogging"].toArray();
  for (size_t i = 0; i < cogging.size(); ++i) {
    cogging[i] = static_cast<qint16>(table[static_cast<qsizetype>(i)].toInt());
  }
  const double cogging_scale = flag(b.parameters, "cogging_enabled")
                                   ? value(b.parameters, "cogging_scale_a")
                                   : 0.0;
  const auto fit = commissioning::fitLoadMechanics(
      excitation.samples(), value(b.parameters, "torque_constant_nm_per_a"),
      tick_hz, cogging, cogging_scale);
  b.metrics = fit.toJson();
  b.metrics["applied"] = false;
  if (!fit.ok) fail(fit.error);

  if (b.settings["apply"].toBool()) {
    b.set("inertia_kg_m2", fit.inertia_kg_m2);
    b.set("viscous_nm_s_per_turn", fit.viscous_nm_s_per_turn);
    b.set("friction_positive_nm", fit.friction_positive_nm);
    b.set("friction_negative_nm", fit.friction_negative_nm);
    b.metrics["applied"] = true;
    if (flag(motion, "reference_valid")) {
      const bool kept = flag(b.call("motion"), "reference_valid");
      b.check("position_reference_kept", kept);
      if (!kept) b.note(u"参数已写入，但机械参考失效，请重新建立参考。"_s);
    }
  }
  printJson(b.metrics);
}

}  // namespace bench
