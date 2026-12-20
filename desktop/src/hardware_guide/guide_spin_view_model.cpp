/** @file guide_spin_view_model.cpp
 *  @brief
 * 实现电机试转控制逻辑、安全联锁、参考发生器/阻抗预检与零拷贝三轨示波数据流。
 */

#include "hardware_guide/guide_spin_view_model.hpp"

#include <QFile>
#include <QJsonDocument>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <utility>
#include <vector>

#include "appearance/appearance.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/task_execution.hpp"
#include "wave/wave_series.hpp"

using namespace Qt::StringLiterals;

namespace {

constexpr int kMaxScopeSamples = 16000;
constexpr double kWindowSpanSec = 30.0;
constexpr int kUiRedrawIntervalMs = 33;
constexpr int kScopeRedrawIntervalMs = 15;
constexpr double kTwoPi = 2.0 * 3.14159265358979323846;

struct ParamFieldSpec {
  const char* key;
  const char16_t* label;
  const char16_t* unit;
  double min_val;
  double max_val;
  double step;
  int decimals;
  double default_val;
};

constexpr std::array<ParamFieldSpec, 5> kBenchSpecs{{
    {"bus_voltage_v", u"母线电压", u"V", 6.0, 60.0, 0.1, 4, 12.4},
    {"current_limit_a", u"运行限流", u"A", 0.2, 50.0, 0.1, 4, 2.0},
    {"trip_current_a", u"过流跳闸", u"A", 0.5, 60.0, 0.1, 4, 3.0},
    {"pole_pairs", u"极对数", u"pp", 1.0, 30.0, 1.0, 0, 7.0},
    {"torque_constant_nm_per_a", u"力矩常数 Kt", u"N·m/A", 0.0, 5.0, 0.01, 4,
     0.12},
}};

constexpr std::array<ParamFieldSpec, 4> kInnerSpecs{{
    {"current_bandwidth_hz", u"电流带宽", u"Hz", 20.0, 2000.0, 10.0, 4, 200.0},
    {"iq_slew_a_s", u"Iq 变化率", u"A/s", 0.0, 500.0, 5.0, 4, 0.0},
    {"deadtime_comp_v", u"死区补偿", u"V", 0.0, 2.0, 0.02, 4, 0.0},
    {"deadtime_blend_a", u"补偿过渡", u"A", 0.01, 2.0, 0.01, 4, 0.1},
}};

constexpr std::array<ParamFieldSpec, 4> kSingleSpecs{{
    {"position_kp", u"Kp", u"N·m/rev", 0.0, 100.0, 0.05, 4, 0.8},
    {"position_ki", u"Ki", u"N·m/(rev·s)", 0.0, 100.0, 0.05, 4, 0.0},
    {"position_kd", u"Kd", u"N·m/(rev/s)", 0.0, 20.0, 0.005, 4, 0.05},
    {"position_integral_limit_nm", u"积分上限", u"N·m", 0.0, 20.0, 0.05, 4,
     0.2},
}};

constexpr std::array<ParamFieldSpec, 4> kCascadeSpecs{{
    {"velocity_kp", u"速度 Kp", u"N·m/(rev/s)", 0.0, 50.0, 0.001, 4, 0.0},
    {"velocity_ki", u"速度 Ki", u"N·m/rev", 0.0, 50.0, 0.001, 4, 0.0},
    {"velocity_integral_limit_nm", u"积分限幅", u"N·m", 0.0, 20.0, 0.05, 4,
     0.0},
    {"cascade_position_kp", u"位置 Kp", u"s⁻¹", 0.0, 50.0, 0.1, 4, 0.0},
}};

constexpr std::array<ParamFieldSpec, 4> kSharedOuterSpecs{{
    {"trajectory_velocity_turns_s", u"移动限速", u"rev/s", 0.0, 200.0, 0.5, 4,
     20.0},
    {"trajectory_accel_turns_s2", u"轨迹加速度", u"rev/s²", 0.0, 500.0, 1.0, 4,
     40.0},
    {"torque_limit_nm", u"力矩上限", u"N·m", 0.0, 20.0, 0.05, 4, 0.6},
    {"velocity_limit_turns_s", u"超速保护阈值", u"rev/s", 0.0, 200.0, 0.5, 4,
     20.0},
}};

constexpr std::array<double, 3> kStepPeriods{{1.0, 2.0, 4.0}};
constexpr std::array<double, 4> kOlVoltagePresets{{0.8, 1.5, 2.5, 4.0}};
constexpr std::array<double, 6> kIqPresets{{-1.0, -0.5, 0.3, 0.5, 1.0, 1.5}};
constexpr std::array<const char*, 3> kFfKeys{{"resistance_feedforward_enabled",
                                              "inductance_feedforward_enabled",
                                              "back_emf_feedforward_enabled"}};

struct ImpFieldSpec {
  const char* key;
  const char16_t* symbol;
  const char16_t* unit;
  const char16_t* name;
  double min_val;
  double max_val;
  double step;
  int decimals;
  int slider_min;
  int slider_max;
  double slider_scale;
  bool signed_field;
  double default_val;
};

constexpr std::array<ImpFieldSpec, 5> kImpFieldSpecs{{
    {"q_ref", u"q_ref", u"rad", u"位置参考", -1000.0, 1000.0, 0.05, 4, -628,
     628, 100.0, true, 0.5},
    {"omega_ref", u"ω_ref", u"rad/s", u"速度参考", -1000.0, 1000.0, 0.25, 3,
     -240, 240, 20.0, true, 0.0},
    {"kp", u"Kp", u"N·m/rad", u"刚度", -100.0, 100.0, 0.02, 4, 0, 2000, 1000.0,
     false, 0.25},
    {"kd", u"Kd", u"N·m·s/rad", u"阻尼", -100.0, 100.0, 0.0005, 5, 0, 500,
     10000.0, false, 0.006},
    {"tau_ff", u"τ_ff", u"N·m", u"前馈力矩", -100.0, 100.0, 0.005, 5, -600, 600,
     1000.0, true, 0.0},
}};

struct ImpPresetSpec {
  const char* id;
  const char16_t* label;
  const char16_t* tip;
  std::array<double, 5> values;
  guide::SpinExcitation excitation;
};

constexpr std::array<ImpPresetSpec, 5> kImpPresets{{
    {"zero",
     u"零力矩",
     u"全零设定：自由空载手感，可用于核对编码器与反馈有效位",
     {0.0, 0.0, 0.0, 0.0, 0.0},
     guide::SpinExcitation::Constant},
    {"spring",
     u"纯弹簧",
     u"仅启用刚度 Kp：偏离 q_ref 时产生线性回中力矩",
     {0.5, 0.0, 0.25, 0.0, 0.0},
     guide::SpinExcitation::Constant},
    {"damping",
     u"纯阻尼",
     u"仅启用阻尼 Kd：q_ref=0、ω_ref=0，提供粘滞阻尼",
     {0.0, 0.0, 0.0, 0.008, 0.0},
     guide::SpinExcitation::Constant},
    {"ff",
     u"小力矩前馈",
     u"仅施加前馈力矩 τ_ff（Kp=0, Kd=0）",
     {0.0, 0.0, 0.0, 0.0, 0.025},
     guide::SpinExcitation::Constant},
    {"step",
     u"q 阶跃",
     u"弹簧 + 阻尼与 ±q_ref 往复阶跃，用于观察收敛",
     {0.6, 0.0, 0.35, 0.008, 0.0},
     guide::SpinExcitation::Step},
}};

bool SameValue(double a, double b) { return std::abs(a - b) <= 1e-6; }

bool TruthFlag(const QJsonObject& obj, const QString& key) {
  return device::statusFlagSet(obj.value(key));
}

QString FormatSigned(double val, int decimals) {
  if (!std::isfinite(val)) return u"--"_s;
  if (std::abs(val) < std::pow(10.0, -decimals) * 0.5) {
    return QString::number(0.0, 'f', decimals);
  }
  const QString body = QString::number(std::abs(val), 'f', decimals);
  return val > 0.0 ? u"+"_s + body : u"-"_s + body;
}

QString ReadinessMessage(const QString& reason) {
  static const QJsonObject hints = [] {
    QFile file(u":/ready-hints.zh.json"_s);
    if (!file.open(QIODevice::ReadOnly)) return QJsonObject{};
    return QJsonDocument::fromJson(file.readAll()).object();
  }();
  const QString hint = hints.value(reason).toString();
  return hint.isEmpty() ? reason : u"%1 · %2"_s.arg(reason, hint);
}

QJsonObject DefaultSpinParameters() {
  QJsonObject obj;
  for (const auto& s : kBenchSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  for (const auto& s : kInnerSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  for (const auto& s : kSingleSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  for (const auto& s : kCascadeSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  for (const auto& s : kSharedOuterSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  obj.insert(u"outer_loop_mode"_s, 1);
  obj.insert(u"resistance_feedforward_enabled"_s, 0);
  obj.insert(u"inductance_feedforward_enabled"_s, 0);
  obj.insert(u"back_emf_feedforward_enabled"_s, 0);
  obj.insert(u"stop_ramp_a_s"_s, 1.0);
  obj.insert(u"command_timeout_ms"_s, 500);
  obj.insert(u"min_duty"_s, 0.15);
  return obj;
}

bool IsOuterParamReason(const QString& reason) {
  return reason == u"torque_constant"_s || reason == u"torque_limit"_s ||
         reason == u"velocity_limit"_s || reason == u"position_kp"_s ||
         reason == u"velocity_kp"_s || reason == u"cascade_position_kp"_s;
}

bool IsImpParamReason(const QString& reason) {
  return reason == u"torque_constant"_s || reason == u"torque_limit"_s ||
         reason == u"velocity_limit"_s;
}

template <size_t N>
QVariantList BuildSpecList(const std::array<ParamFieldSpec, N>& specs) {
  QVariantList list;
  list.reserve(static_cast<qsizetype>(N));
  for (const auto& s : specs) {
    list.append(QVariantMap{
        {u"key"_s, QString::fromLatin1(s.key)},
        {u"label"_s, QString::fromUtf16(s.label)},
        {u"unit"_s, QString::fromUtf16(s.unit)},
        {u"minVal"_s, s.min_val},
        {u"maxVal"_s, s.max_val},
        {u"step"_s, s.step},
        {u"decimals"_s, s.decimals},
        {u"defaultVal"_s, s.default_val},
    });
  }
  return list;
}

struct ScopePoint {
  double t = 0.0;
  double iq = 0.0;
  double iq_ref = 0.0;
  double spd = 0.0;
  double spd_ref = 0.0;
  double pos = 0.0;
  double pos_ref = 0.0;
  bool limited = false;
};

constexpr int kSpinBlockSize = 64;
constexpr int kSpinSignalCount = 8;
enum SpinSignalIndex {
  SigIq = 0,
  SigIqRef = 1,
  SigSpd = 2,
  SigSpdRef = 3,
  SigPos = 4,
  SigPosRef = 5,
  SigSpdErr = 6,
  SigPosErr = 7,
};

struct SpinScopeBlock {
  std::array<double, kSpinBlockSize> times{};
  std::array<std::array<double, kSpinBlockSize>, kSpinSignalCount> values{};
  std::array<std::uint8_t, kSpinBlockSize> limited{};
  std::array<WaveLiveSeries::Extrema, kSpinSignalCount> extrema{};
};

struct SpinScopeWindow {
  QVector<std::shared_ptr<const SpinScopeBlock>> blocks;
  int offset = 0;
  int count = 0;
};

/** @brief 分块索引实时示波样点并缓存每块极值，供 GPU 曲线视图零拷贝读取。 */
class SpinLiveSeries final : public WaveLiveSeries {
 public:
  SpinLiveSeries(std::shared_ptr<const SpinScopeWindow> window, int signal,
                 double scale)
      : window_(std::move(window)), signal_(signal), scale_(scale) {}

  int size() const override { return window_->count; }

  QPointF sample(int index) const override {
    const int absolute = window_->offset + index;
    const auto& block = *window_->blocks[absolute / kSpinBlockSize];
    const int local = absolute % kSpinBlockSize;
    return {block.times[local], block.values[signal_][local] * scale_};
  }

  bool breakBefore(int) const override { return false; }

  Extrema extrema(int first, int last) const override {
    Extrema result;
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = -minimum;
    const int begin = window_->offset + first;
    const int end = window_->offset + last + 1;
    const auto include = [&](double value, int index) {
      if (value < minimum) {
        minimum = value;
        result.minimum = index;
      }
      if (value > maximum) {
        maximum = value;
        result.maximum = index;
      }
    };
    for (int at = begin; at < end;) {
      const int base = at - at % kSpinBlockSize;
      const int stop = std::min(base + kSpinBlockSize, end);
      const auto& block = *window_->blocks[base / kSpinBlockSize];
      const auto& values = block.values[signal_];
      if (at == base && stop - base == kSpinBlockSize) {
        const auto& bounds = block.extrema[signal_];
        result.hasGap |= bounds.hasGap;
        if (bounds.minimum >= 0) {
          include(values[bounds.minimum] * scale_,
                  base + bounds.minimum - window_->offset);
          include(values[bounds.maximum] * scale_,
                  base + bounds.maximum - window_->offset);
        }
      } else {
        for (int i = at - base; i < stop - base; ++i) {
          const double value = values[i] * scale_;
          result.hasGap |= !std::isfinite(value);
          if (std::isfinite(value)) {
            include(value, base + i - window_->offset);
          }
        }
      }
      at = stop;
    }
    return result;
  }

 private:
  std::shared_ptr<const SpinScopeWindow> window_;
  int signal_ = 0;
  double scale_ = 1.0;
};

/** @brief 64 点分块写时复制环形缓存，支持冻结快照与 30 s 滑窗裁剪。 */
class SpinScopeHistory {
 public:
  bool isEmpty() const { return count_ == 0; }
  int size() const { return count_; }

  ScopePoint at(int index) const {
    const int absolute = offset_ + index;
    const auto& block = *blocks_[absolute / kSpinBlockSize];
    const int local = absolute % kSpinBlockSize;
    return {block.times[local],
            block.values[SigIq][local],
            block.values[SigIqRef][local],
            block.values[SigSpd][local],
            block.values[SigSpdRef][local],
            block.values[SigPos][local],
            block.values[SigPosRef][local],
            block.limited[local] != 0};
  }

  ScopePoint front() const { return at(0); }
  ScopePoint last() const { return at(count_ - 1); }

  double timeAt(int index) const {
    const int absolute = offset_ + index;
    return blocks_[absolute / kSpinBlockSize]->times[absolute % kSpinBlockSize];
  }

  void clear() {
    blocks_.clear();
    offset_ = 0;
    count_ = 0;
  }

  void assign(const QVector<ScopePoint>& pts) {
    clear();
    for (const auto& pt : pts) appendRaw(pt);
  }

  void appendRaw(const ScopePoint& pt) {
    const int absolute = offset_ + count_;
    const int local = absolute % kSpinBlockSize;
    if (local == 0) {
      blocks_.push_back(std::make_shared<SpinScopeBlock>());
    } else if (blocks_.back().use_count() > 1) {
      // 尾块若仍被已发布的绘图窗口持有，追加前须复制以免并发读写。
      blocks_.back() = std::make_shared<SpinScopeBlock>(*blocks_.back());
    }
    auto& block = *blocks_.back();
    block.times[local] = pt.t;
    block.limited[local] = pt.limited ? 1U : 0U;
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const std::array<double, kSpinSignalCount> sig_vals{
        pt.iq,
        pt.iq_ref,
        pt.spd,
        pt.spd_ref,
        pt.pos,
        pt.pos_ref,
        (std::isfinite(pt.spd) && std::isfinite(pt.spd_ref))
            ? (pt.spd - pt.spd_ref)
            : qnan,
        (std::isfinite(pt.pos) && std::isfinite(pt.pos_ref))
            ? (pt.pos - pt.pos_ref)
            : qnan,
    };
    for (int sig = 0; sig < kSpinSignalCount; ++sig) {
      const double value = sig_vals[sig];
      auto& samples = block.values[sig];
      samples[local] = value;
      auto& bounds = block.extrema[sig];
      const bool finite = std::isfinite(value);
      bounds.hasGap |= !finite;
      if (!finite) continue;
      if (bounds.minimum < 0 || value < samples[bounds.minimum]) {
        bounds.minimum = local;
      }
      if (bounds.maximum < 0 || value > samples[bounds.maximum]) {
        bounds.maximum = local;
      }
    }
    ++count_;
  }

  void trimToWindow() {
    while (count_ > 1 &&
           (count_ > kMaxScopeSamples ||
            timeAt(count_ - 1) - timeAt(0) > kWindowSpanSec + 0.5)) {
      ++offset_;
      --count_;
      if (offset_ >= kSpinBlockSize) {
        blocks_.pop_front();
        offset_ -= kSpinBlockSize;
      }
    }
  }

  int lowerBoundTime(double t) const {
    int first = 0;
    int end = count_;
    while (first < end) {
      const int middle = first + (end - first) / 2;
      if (timeAt(middle) < t) {
        first = middle + 1;
      } else {
        end = middle;
      }
    }
    return first;
  }

  std::optional<std::pair<double, double>> fullBounds(int signal,
                                                      double scale) const {
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = -minimum;
    const int begin = offset_;
    const int end = offset_ + count_;
    for (int at = begin; at < end;) {
      const int base = at - at % kSpinBlockSize;
      const int stop = std::min(base + kSpinBlockSize, end);
      const auto& block = *blocks_[base / kSpinBlockSize];
      const auto& values = block.values[signal];
      if (at == base && stop - base == kSpinBlockSize) {
        const auto& bounds = block.extrema[signal];
        if (bounds.minimum >= 0) {
          minimum = std::min(minimum, values[bounds.minimum] * scale);
          maximum = std::max(maximum, values[bounds.maximum] * scale);
        }
      } else {
        for (int i = at - base; i < stop - base; ++i) {
          const double value = values[i] * scale;
          if (std::isfinite(value)) {
            minimum = std::min(minimum, value);
            maximum = std::max(maximum, value);
          }
        }
      }
      at = stop;
    }
    if (minimum > maximum) return std::nullopt;
    return std::pair<double, double>{minimum, maximum};
  }

  std::shared_ptr<const SpinScopeWindow> window(int first, int last) const {
    auto w = std::make_shared<SpinScopeWindow>();
    w->count = std::max(0, last - first);
    if (w->count == 0) return w;
    const int begin = offset_ + first;
    const int end = offset_ + last;
    w->offset = begin % kSpinBlockSize;
    const int first_block = begin / kSpinBlockSize;
    const int last_block = (end - 1) / kSpinBlockSize;
    w->blocks.reserve(last_block - first_block + 1);
    for (int b = first_block; b <= last_block; ++b) {
      w->blocks.append(blocks_[b]);
    }
    return w;
  }

 private:
  std::deque<std::shared_ptr<SpinScopeBlock>> blocks_;
  int offset_ = 0;
  int count_ = 0;
};

bool SameScopeDouble(double a, double b) {
  return a == b || (std::isnan(a) && std::isnan(b));
}

bool SameScopePoint(const ScopePoint& a, const ScopePoint& b) {
  return a.t == b.t && SameScopeDouble(a.iq, b.iq) &&
         SameScopeDouble(a.iq_ref, b.iq_ref) && SameScopeDouble(a.spd, b.spd) &&
         SameScopeDouble(a.spd_ref, b.spd_ref) &&
         SameScopeDouble(a.pos, b.pos) && SameScopeDouble(a.pos_ref, b.pos_ref);
}

bool SameScopeHistory(const SpinScopeHistory& history,
                      const QVector<ScopePoint>& next) {
  if (history.size() != next.size()) return false;
  for (int i = 0; i < next.size(); ++i) {
    if (!SameScopePoint(history.at(i), next[i])) return false;
  }
  return true;
}

}  // namespace

struct GuideSpinViewModel::Impl {
  SpinScopeHistory scope_history;
  SpinScopeHistory frozen_scope_history;

  static const char* RefFieldRoleKey(RefFieldRole role) {
    switch (role) {
      case RefFieldRole::PosAmp:
        return "posAmpTurns";
      case RefFieldRole::VelAmp:
        return "velAmpRps";
      case RefFieldRole::Freq:
        return "freqHz";
      case RefFieldRole::ChirpStart:
        return "chirpStartHz";
      case RefFieldRole::ChirpEnd:
        return "chirpEndHz";
      case RefFieldRole::VelBias:
        return "velBiasRps";
      case RefFieldRole::None:
        return "";
    }
    return "";
  }

  static const char* RefFieldSpinObjectName(RefFieldRole role, int slot) {
    switch (role) {
      case RefFieldRole::PosAmp:
      case RefFieldRole::VelAmp:
        return "spinRefAmp";
      case RefFieldRole::Freq:
        return "spinRefFreq";
      case RefFieldRole::ChirpStart:
        return "spinRefF0";
      case RefFieldRole::ChirpEnd:
        return "spinRefF1";
      case RefFieldRole::VelBias:
        return "spinRefBias";
      case RefFieldRole::None:
        return slot == 2 ? "spinRefUnused2" : "spinRefUnused3";
    }
    return "spinRefUnused";
  }

  struct RefFieldMeta {
    RefFieldRole role;
    const char16_t* label;
    const char16_t* unit;
    double min_val;
    double max_val;
    double step;
    int decimals;
    double slider_min;
    double slider_max;
    double slider_scale;
  };

  static RefFieldMeta GetRefFieldMeta(RefFieldRole role, double hard_vel_lim) {
    const double vel_smax = std::max(
        15.0, std::min(30.0, hard_vel_lim > 0.0 ? hard_vel_lim : 15.0));
    switch (role) {
      case RefFieldRole::PosAmp:
        return {role, u"幅值 ±A", u"rev", 0.0, 1000.0,
                0.05, 2,          0.05,   3.0, 100.0};
      case RefFieldRole::VelAmp:
        return {role, u"幅值 ±A", u"rev/s", 0.0,      100.0,
                0.2,  2,          0.2,      vel_smax, 10.0};
      case RefFieldRole::Freq:
        return {role, u"频率 f", u"Hz", 0.0, 20.0, 0.05, 2, 0.05, 5.0, 20.0};
      case RefFieldRole::ChirpStart:
        return {role, u"起频", u"Hz", 0.0, 20.0, 0.05, 2, 0.05, 3.0, 20.0};
      case RefFieldRole::ChirpEnd:
        return {role, u"止频", u"Hz", 0.0, 20.0, 0.1, 2, 0.2, 10.0, 10.0};
      case RefFieldRole::VelBias:
        return {role, u"偏置", u"rev/s",  -100.0,   100.0,
                0.2,  2,       -vel_smax, vel_smax, 10.0};
      case RefFieldRole::None:
      default:
        return {
            RefFieldRole::None, u"", u"", 0.0, 1.0, 0.1, 2, 0.0, 10.0, 10.0};
    }
  }
};

GuideSpinViewModel::GuideSpinViewModel(QObject* parent)
    : QObject(parent),
      d_(std::make_unique<Impl>()),
      applied_params_(DefaultSpinParameters()),
      draft_params_(applied_params_),
      write_feedback_timer_(new QTimer(this)),
      redraw_timer_(new QTimer(this)),
      idle_preview_timer_(new QTimer(this)),
      target_notify_timer_(new QTimer(this)) {
  scope_plot_.setCompact(true);
  scope_plot_.setShowLegend(false);

  bench_specs_ = BuildSpecList(kBenchSpecs);
  inner_specs_ = BuildSpecList(kInnerSpecs);
  single_specs_ = BuildSpecList(kSingleSpecs);
  cascade_specs_ = BuildSpecList(kCascadeSpecs);
  shared_outer_specs_ = BuildSpecList(kSharedOuterSpecs);

  imp_field_specs_.reserve(static_cast<qsizetype>(kImpFieldSpecs.size()));
  for (int i = 0; i < static_cast<int>(kImpFieldSpecs.size()); ++i) {
    const auto& s = kImpFieldSpecs[i];
    imp_field_specs_.append(QVariantMap{
        {u"index"_s, i},
        {u"key"_s, QString::fromLatin1(s.key)},
        {u"objectName"_s, u"spinImp-"_s + QString::fromLatin1(s.key)},
        {u"sliderObjectName"_s,
         u"spinImpSlider-"_s + QString::fromLatin1(s.key)},
        {u"symbol"_s, QString::fromUtf16(s.symbol)},
        {u"unit"_s, QString::fromUtf16(s.unit)},
        {u"name"_s, QString::fromUtf16(s.name)},
        {u"minVal"_s, s.min_val},
        {u"maxVal"_s, s.max_val},
        {u"step"_s, s.step},
        {u"decimals"_s, s.decimals},
        {u"sliderMin"_s, s.slider_min / s.slider_scale},
        {u"sliderMax"_s, s.slider_max / s.slider_scale},
        {u"sliderStep"_s, 1.0 / s.slider_scale},
        {u"defaultVal"_s, s.default_val},
    });
  }

  imp_presets_.reserve(static_cast<qsizetype>(kImpPresets.size()));
  for (int i = 0; i < static_cast<int>(kImpPresets.size()); ++i) {
    const auto& p = kImpPresets[i];
    imp_presets_.append(QVariantMap{
        {u"index"_s, i},
        {u"id"_s, QString::fromLatin1(p.id)},
        {u"objectName"_s, u"spinImpPreset-"_s + QString::fromLatin1(p.id)},
        {u"label"_s, QString::fromUtf16(p.label)},
        {u"tip"_s, QString::fromUtf16(p.tip)},
    });
  }

  setAppearance(AppearanceTheme{});

  write_feedback_timer_->setSingleShot(true);
  connect(write_feedback_timer_, &QTimer::timeout, this, [this] {
    refreshParamBadges();
    emit stateChanged();
  });

  redraw_timer_->setSingleShot(true);
  redraw_timer_->setTimerType(Qt::PreciseTimer);
  connect(redraw_timer_, &QTimer::timeout, this, [this] {
    if (page_active_) flushTelemetryUi();
  });

  idle_preview_timer_->setSingleShot(true);
  connect(idle_preview_timer_, &QTimer::timeout, this,
          [this] { flushIdleScopePreview(); });

  target_notify_timer_->setSingleShot(true);
  connect(target_notify_timer_, &QTimer::timeout, this,
          [this] { flushTargetNotify(); });

  refreshTargetBounds();
  updateWavePlot(false);
  refreshAll(false);
}

GuideSpinViewModel::~GuideSpinViewModel() = default;

QString GuideSpinViewModel::modeTagText() const {
  return mode_ == guide::SpinMode::OpenLoop ? u"电压矢量"_s : u"电流内环"_s;
}

bool GuideSpinViewModel::supportsCascade() const {
  return is_simulation_ || readback_keys_.contains(u"outer_loop_mode"_s);
}

bool GuideSpinViewModel::deviceCascade() const {
  return supportsCascade() &&
         applied_params_.value(u"outer_loop_mode"_s).toInt() == 1;
}

int GuideSpinViewModel::excitation() const {
  return excitation_ == guide::SpinExcitation::Step       ? 1
         : excitation_ == guide::SpinExcitation::Sine     ? 2
         : excitation_ == guide::SpinExcitation::Triangle ? 3
         : excitation_ == guide::SpinExcitation::Chirp    ? 4
                                                          : 0;
}

bool GuideSpinViewModel::isImpedanceView() const {
  return mode_ == guide::SpinMode::Outer &&
         effectiveOuterView() == OuterView::Impedance;
}

bool GuideSpinViewModel::controlsLocked() const {
  return isBusy() || !conn_available_ || ext_busy_ || write_pending_ ||
         unknown_out_ || isRemoteActive();
}

bool GuideSpinViewModel::targetLocked() const {
  const bool locked = !conn_available_ || ext_busy_ || write_pending_ ||
                      unknown_out_ || isRemoteActive();
  return phase_ == guide::SpinPhase::Stopping || locked;
}

bool GuideSpinViewModel::canSwitchOuterCmd() const {
  if (targetLocked()) return false;
  if (phase_ != guide::SpinPhase::Running) return true;
  if (isCurveModeActive()) return false;
  return true;
}

void GuideSpinViewModel::syncPresetLists() {
  const double vbus = std::max(6.0, appliedValue(u"bus_voltage_v"_s, 12.4));
  const double min_duty =
      std::clamp(appliedValue(u"min_duty"_s, 0.15), 0.0001, 0.49);
  const double vmax = (1.0 - 2.0 * min_duty) * vbus / std::sqrt(3.0);
  const double ilim = std::max(0.2, appliedValue(u"current_limit_a"_s, 2.0));
  const bool locked = targetLocked();

  if (!presets_initialized_ || !SameValue(cached_ol_vmax_, vmax) ||
      cached_ol_locked_ != locked) {
    QVariantList next_ol;
    next_ol.reserve(static_cast<qsizetype>(kOlVoltagePresets.size()));
    for (double vp : kOlVoltagePresets) {
      next_ol.append(QVariantMap{
          {u"value"_s, vp},
          {u"label"_s, u"%1 V"_s.arg(vp, 0, 'f', 1)},
          {u"enabled"_s, !locked && vp <= vmax + 1e-4},
      });
    }
    ol_voltage_preset_states_ = std::move(next_ol);
    cached_ol_vmax_ = vmax;
    cached_ol_locked_ = locked;
    emit olVoltagePresetsChanged();
  }

  if (!presets_initialized_ || !SameValue(cached_iq_ilim_, ilim) ||
      cached_iq_locked_ != locked) {
    QVariantList next_iq;
    next_iq.reserve(static_cast<qsizetype>(kIqPresets.size()));
    for (double val : kIqPresets) {
      next_iq.append(QVariantMap{
          {u"value"_s, val},
          {u"label"_s,
           u"%1 A"_s.arg(val > 0 ? u"+"_s + QString::number(val, 'f', 1)
                                 : QString::number(val, 'f', 1))},
          {u"visible"_s, std::abs(val) <= ilim + 1e-4},
          {u"enabled"_s, !locked},
      });
    }
    iq_preset_states_ = std::move(next_iq);
    cached_iq_ilim_ = ilim;
    cached_iq_locked_ = locked;
    emit iqPresetsChanged();
  }

  presets_initialized_ = true;
}

bool GuideSpinViewModel::sendMoveVisible() const {
  return !isCurveModeActive() && outer_cmd_ == guide::SpinOuterCmd::Position &&
         phase_ == guide::SpinPhase::Running;
}

bool GuideSpinViewModel::refFfEnabled() const {
  const bool locked = !conn_available_ || ext_busy_ || write_pending_ ||
                      unknown_out_ || isRemoteActive();
  return isCurveModeActive() && !locked && phase_ != guide::SpinPhase::Stopping;
}

bool GuideSpinViewModel::impPokeEnabled() const {
  const bool locked = !conn_available_ || ext_busy_ || write_pending_ ||
                      unknown_out_ || isRemoteActive();
  return is_simulation_ && phase_ == guide::SpinPhase::Running && !locked;
}

QString GuideSpinViewModel::stepPeriodText() const {
  return u"%1s"_s.arg(step_period_sec_, 0, 'f', 0);
}

bool GuideSpinViewModel::sharedStepPeriodVisible() const {
  return mode_ != guide::SpinMode::Outer &&
         excitation_ == guide::SpinExcitation::Step;
}

bool GuideSpinViewModel::outerStepPeriodVisible() const {
  return excitation_ == guide::SpinExcitation::Step;
}

bool GuideSpinViewModel::canEditRam() const {
  if (phase_ != guide::SpinPhase::Idle || !conn_available_ || ext_busy_ ||
      write_pending_ || statusUnknown() || statusFaulted() ||
      isRemoteActive()) {
    return false;
  }
  if (is_simulation_ && status_reply_.isEmpty()) return true;
  return status_reply_.value(u"state"_s) == u"idle"_s &&
         (is_simulation_ || device::hasConfirmedProtection(status_reply_)) &&
         !TruthFlag(status_reply_, u"pwm"_s) &&
         !TruthFlag(status_reply_, u"armed"_s);
}

bool GuideSpinViewModel::velDirectActive() const {
  return mode_ == guide::SpinMode::Outer &&
         outer_cmd_ == guide::SpinOuterCmd::Velocity;
}

bool GuideSpinViewModel::cascadeVisible() const {
  return effectiveOuterView() == OuterView::Cascade;
}

bool GuideSpinViewModel::singleVisible() const {
  return effectiveOuterView() == OuterView::Single;
}

void GuideSpinViewModel::setBenchDialogOpen(bool open) {
  if (bench_dialog_open_ == open) return;
  bench_dialog_open_ = open;
  refreshParamBadges();
  if (open) emit paramValuesChanged();
  emit stateChanged();
}

bool GuideSpinViewModel::canFreeze() const {
  return isBusy() || has_run_trace_ || scope_frozen_ ||
         !d_->scope_history.isEmpty();
}

bool GuideSpinViewModel::canClearScope() const {
  return !isBusy() && (has_run_trace_ || scope_frozen_);
}

bool GuideSpinViewModel::canEditStreamRate() const {
  if (is_simulation_ || link_text_.startsWith(u"CAN"_s) ||
      phase_ == guide::SpinPhase::Stopping) {
    return false;
  }
  if (conn_available_ && !info_reply_.isEmpty() &&
      info_reply_.value(u"fw"_s).toInt(0) < 5) {
    return false;
  }
  return true;
}

QString GuideSpinViewModel::streamRateTooltip() const {
  if (is_simulation_) {
    return u"演练模式使用固定 5 Hz 仿真抽样，不启用串口推流"_s;
  }
  if (link_text_.startsWith(u"CAN"_s)) {
    return u"CAN 链路不使用串口精简推流，由设备连接栏的「周期状态」或阻抗问答控制"_s;
  }
  if (conn_available_ && !info_reply_.isEmpty() &&
      info_reply_.value(u"fw"_s).toInt(0) < 5) {
    return u"当前固件协议低于 fw 5，不支持串口精简推流（stream on）"_s;
  }
  return u"串口精简遥测推流频率（1–500 Hz，默认 200 Hz）；支持运行中在线调整"_s;
}

void GuideSpinViewModel::setPageActive(bool active) {
  if (page_active_ == active) return;
  page_active_ = active;
  if (page_active_ && pending_redraw_) {
    redraw_timer_->start(0);
  }
}

void GuideSpinViewModel::setMode(int mode_val) {
  if (isBusy()) return;
  if (mode_val < 0 || mode_val > 2) return;
  const auto next = static_cast<guide::SpinMode>(mode_val);
  if (next == mode_) return;
  mode_ = next;
  has_run_trace_ = false;
  last_run_was_curve_ = false;
  clearFreezeState();
  if (mode_ != guide::SpinMode::Outer &&
      guide::isCurveExcitation(excitation_)) {
    excitation_ = guide::SpinExcitation::Constant;
  }
  confirm_checked_ = false;
  resetIdleScopePreview();
  refreshAll(false);
}

void GuideSpinViewModel::setOuterView(int view_id) {
  if (isBusy()) return;
  OuterView next = OuterView::Single;
  if (view_id == 0 && supportsCascade()) {
    next = OuterView::Cascade;
  } else if (view_id == 2) {
    next = OuterView::Impedance;
  }
  if (next == outer_view_) return;
  outer_view_ = next;
  if (next == OuterView::Impedance) {
    last_run_was_curve_ = false;
    if (guide::isCurveExcitation(excitation_)) {
      excitation_ = guide::SpinExcitation::Constant;
    }
  }
  confirm_checked_ = false;
  refreshTargetBounds();
  if (!has_run_trace_) {
    resetIdleScopePreview();
  } else {
    updateWavePlot(false);
  }
  refreshAll(false);
}

void GuideSpinViewModel::setOuterCmd(int cmd) {
  if (isBusy() && isCurveModeActive()) return;
  if (phase_ == guide::SpinPhase::Running &&
      !cascadeBlocker(cmd == 0 ? guide::SpinOuterCmd::Position
                               : guide::SpinOuterCmd::Velocity)
           .isEmpty()) {
    return;
  }
  const auto next =
      cmd == 0 ? guide::SpinOuterCmd::Position : guide::SpinOuterCmd::Velocity;
  if (outer_cmd_ == next) return;
  outer_cmd_ = next;
  const bool plot_updated = !isBusy() && !has_run_trace_;
  if (plot_updated) resetIdleScopePreview();
  refreshAll(!plot_updated);
  notifyTargetChange();
}

void GuideSpinViewModel::setExcitation(int excite) {
  if (isBusy()) return;
  static constexpr std::array<guide::SpinExcitation, 5> kOrder{{
      guide::SpinExcitation::Constant,
      guide::SpinExcitation::Step,
      guide::SpinExcitation::Sine,
      guide::SpinExcitation::Triangle,
      guide::SpinExcitation::Chirp,
  }};
  if (excite < 0 || excite >= static_cast<int>(kOrder.size())) return;
  const auto next = kOrder[excite];
  if (mode_ != guide::SpinMode::Outer && guide::isCurveExcitation(next)) return;
  if (next == excitation_) return;
  const bool was_curve = guide::isCurveExcitation(excitation_);
  const bool will_curve = guide::isCurveExcitation(next);
  excitation_ = next;
  has_run_trace_ = false;
  if (!will_curve) last_run_was_curve_ = false;
  if (!was_curve && will_curve) {
    scope_window_sec_ = 10.0;
    if (duration_sec_ < 8.0) {
      duration_sec_ = next == guide::SpinExcitation::Chirp ? 10.0 : 8.0;
      emit targetSpinsChanged();
    }
  } else if (next == guide::SpinExcitation::Chirp && duration_sec_ < 8.0) {
    duration_sec_ = 10.0;
    emit targetSpinsChanged();
  }
  if (next == guide::SpinExcitation::Chirp && ref_preset_id_ != u"std"_s &&
      ref_preset_id_ != u"wide"_s) {
    const auto presets = guide::refCurvePresetsFor(
        guide::RefCurveKind::Chirp, outer_cmd_ == guide::SpinOuterCmd::Velocity,
        ref_curve_);
    if (!presets.isEmpty()) {
      ref_preset_id_ = presets.front().id;
      const bool keep_ff = ref_curve_.feedforward;
      ref_curve_ = presets.front().values;
      ref_curve_.feedforward = keep_ff;
    }
  }
  resetIdleScopePreview();
  refreshAll(false);
}

void GuideSpinViewModel::cycleStepPeriod() {
  if (isBusy()) return;
  auto it =
      std::find(kStepPeriods.begin(), kStepPeriods.end(), step_period_sec_);
  const size_t next =
      it == kStepPeriods.end()
          ? 0
          : size_t((it - kStepPeriods.begin() + 1) % kStepPeriods.size());
  step_period_sec_ = kStepPeriods[next];
  const bool plot_updated = !isBusy() && !has_run_trace_ && !scope_frozen_;
  if (plot_updated) resetIdleScopePreview();
  refreshAll(!plot_updated);
}

void GuideSpinViewModel::setDurationMode(int dmode) {
  if (isBusy()) return;
  const auto next = dmode == 0 ? guide::SpinDurationMode::Timed
                               : guide::SpinDurationMode::Continuous;
  if (duration_mode_ == next) return;
  duration_mode_ = next;
  refreshAll();
}

void GuideSpinViewModel::setDurationSec(double sec) {
  if (!std::isfinite(sec)) return;
  const double clamped = std::clamp(sec, 0.5, 60.0);
  if (SameValue(duration_sec_, clamped)) return;
  duration_sec_ = clamped;
  if (isCurveModeActive()) {
    syncRefCurveUi();
    requestIdleScopePreview(false);
    refreshOperationalUi();
  } else if (!isBusy() && !has_run_trace_) {
    refreshIdleStatus();
  }
  emit stateChanged();
}

void GuideSpinViewModel::setOlVoltage(double volts, bool from_slider) {
  if (!std::isfinite(volts)) return;
  const double clamped = std::clamp(volts, 0.0, ol_voltage_max_);
  if (SameValue(ol_voltage_, clamped)) return;
  ol_voltage_ = clamped;
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  if (!isBusy() && !has_run_trace_) refreshIdleStatus();
  notifyTargetChange();
  emit stateChanged();
}

void GuideSpinViewModel::setOlUnit(int unit_idx) {
  if (unit_idx < 0 || unit_idx > 2) return;
  const auto next = static_cast<SpeedUnit>(unit_idx);
  if (ol_unit_ == next) return;
  ol_unit_ = next;
  refreshTargetBounds();
  refreshAll();
}

void GuideSpinViewModel::toggleOlDir() {
  if (phase_ == guide::SpinPhase::Stopping) return;
  ol_dir_ = ol_dir_ > 0 ? -1 : 1;
  if (!isBusy() && !has_run_trace_) resetIdleScopePreview();
  refreshOpenLoopTargetLabels();
  notifyTargetChange();
  emit stateChanged();
}

void GuideSpinViewModel::setOlSpeedDisplay(double val, bool from_slider) {
  if (!std::isfinite(val)) return;
  const double clamped = std::clamp(val, ol_speed_min_, ol_speed_max_);
  ol_speed_display_ = clamped;
  ol_speed_rps_ = std::clamp(speedRpsFromUnit(clamped, ol_unit_), 0.1, 200.0);
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  requestIdleScopePreview(from_slider);
  refreshOpenLoopTargetLabels();
  notifyTargetChange();
  emit stateChanged();
}

void GuideSpinViewModel::setIqTarget(double amps, bool from_slider) {
  if (!std::isfinite(amps)) return;
  const double clamped = std::clamp(amps, -iq_limit_max_, iq_limit_max_);
  if (SameValue(iq_target_, clamped)) return;
  iq_target_ = clamped;
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  if (!isBusy() && !has_run_trace_) {
    requestIdleScopePreview(from_slider);
    refreshIdleStatus();
  }
  notifyTargetChange();
  emit stateChanged();
}

void GuideSpinViewModel::setPosMove(double turns, bool from_slider) {
  if (!std::isfinite(turns)) return;
  const double clamped = std::clamp(turns, -20.0, 20.0);
  if (SameValue(pos_move_, clamped)) return;
  pos_move_ = clamped;
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  requestIdleScopePreview(from_slider);
  emit stateChanged();
}

void GuideSpinViewModel::sendRelativeMove() {
  if (phase_ == guide::SpinPhase::Running) {
    emit relativeMoveRequested(pos_move_);
  }
}

void GuideSpinViewModel::setVelUnit(int unit_idx) {
  const auto next = unit_idx == 0 ? SpeedUnit::Rps : SpeedUnit::Rpm;
  if (vel_unit_ == next) return;
  vel_unit_ = next;
  refreshTargetBounds();
  refreshAll();
}

void GuideSpinViewModel::toggleVelDir() {
  if (phase_ == guide::SpinPhase::Stopping) return;
  vel_dir_ = vel_dir_ > 0 ? -1 : 1;
  if (!isBusy() && !has_run_trace_) resetIdleScopePreview();
  refreshVelocityTargetLabels();
  notifyTargetChange();
  emit stateChanged();
}

void GuideSpinViewModel::setVelSpeedDisplay(double val, bool from_slider) {
  if (!std::isfinite(val)) return;
  const double clamped = std::clamp(val, vel_speed_min_, vel_speed_max_);
  const QString previous_blocker =
      cascadeBlocker(guide::SpinOuterCmd::Velocity);
  vel_speed_display_ = clamped;
  vel_speed_rps_ = speedRpsFromUnit(clamped, vel_unit_);
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  requestIdleScopePreview(from_slider);
  refreshVelocityTargetLabels();
  if (cascadeBlocker(guide::SpinOuterCmd::Velocity) != previous_blocker) {
    refreshBanner();
    refreshButtons();
  }
  notifyTargetChange();
  emit stateChanged();
}

double GuideSpinViewModel::refFieldValue(RefFieldRole role) const {
  switch (role) {
    case RefFieldRole::PosAmp:
      return ref_curve_.posAmpTurns;
    case RefFieldRole::VelAmp:
      return ref_curve_.velAmpRps;
    case RefFieldRole::Freq:
      return ref_curve_.freqHz;
    case RefFieldRole::ChirpStart:
      return ref_curve_.chirpStartHz;
    case RefFieldRole::ChirpEnd:
      return ref_curve_.chirpEndHz;
    case RefFieldRole::VelBias:
      return ref_curve_.velBiasRps;
    case RefFieldRole::None:
      return 0.0;
  }
  return 0.0;
}

QVariantMap GuideSpinViewModel::refSlotMeta(int slot) const {
  if (slot < 0 || slot >= 4) return {};
  const auto role = ref_roles_[slot];
  const bool active = role != RefFieldRole::None;
  const double hard_vel = appliedValue(u"velocity_limit_turns_s"_s, 20.0);
  const auto meta = Impl::GetRefFieldMeta(role, hard_vel);
  return QVariantMap{
      {u"slot"_s, slot},
      {u"active"_s, active},
      {u"objectName"_s,
       QString::fromLatin1(Impl::RefFieldSpinObjectName(role, slot))},
      {u"title"_s, QString::fromUtf16(meta.label)},
      {u"unit"_s, QString::fromUtf16(meta.unit)},
      {u"minVal"_s, meta.min_val},
      {u"maxVal"_s, meta.max_val},
      {u"step"_s, meta.step},
      {u"decimals"_s, meta.decimals},
      {u"sliderMin"_s, meta.slider_min},
      {u"sliderMax"_s, meta.slider_max},
      {u"sliderStep"_s, 1.0 / meta.slider_scale},
      {u"invalid"_s, ref_invalid_[slot]},
  };
}

double GuideSpinViewModel::refSlotValue(int slot) const {
  if (slot < 0 || slot >= 4) return 0.0;
  return refFieldValue(ref_roles_[slot]);
}

double GuideSpinViewModel::refSlotSliderMax(int slot) const {
  if (slot < 0 || slot >= 4) return 1.0;
  const double hard_vel = appliedValue(u"velocity_limit_turns_s"_s, 20.0);
  return Impl::GetRefFieldMeta(ref_roles_[slot], hard_vel).slider_max;
}

void GuideSpinViewModel::setRefSlotValue(int slot, double val,
                                         bool from_slider) {
  if (slot < 0 || slot >= 4 || !std::isfinite(val)) return;
  const auto role = ref_roles_[slot];
  if (role == RefFieldRole::None) return;
  const double hard_vel = appliedValue(u"velocity_limit_turns_s"_s, 20.0);
  const auto meta = Impl::GetRefFieldMeta(role, hard_vel);
  const double clamped = std::clamp(val, meta.min_val, meta.max_val);

  switch (role) {
    case RefFieldRole::PosAmp:
      ref_curve_.posAmpTurns = clamped;
      break;
    case RefFieldRole::VelAmp:
      ref_curve_.velAmpRps = clamped;
      break;
    case RefFieldRole::Freq:
      ref_curve_.freqHz = clamped;
      break;
    case RefFieldRole::ChirpStart:
      ref_curve_.chirpStartHz = clamped;
      break;
    case RefFieldRole::ChirpEnd:
      ref_curve_.chirpEndHz = clamped;
      break;
    case RefFieldRole::VelBias:
      ref_curve_.velBiasRps = clamped;
      break;
    case RefFieldRole::None:
      return;
  }
  ref_preset_id_.clear();
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  syncRefCurveUi(false);
  requestIdleScopePreview(from_slider);
  refreshBanner();
  refreshStartButtonState();
  emit stateChanged();
}

void GuideSpinViewModel::applyRefPreset(const QString& preset_id) {
  if (isBusy()) return;
  const auto kind = guide::curveKindFromExcitation(excitation_);
  if (!kind) return;
  const auto presets = guide::refCurvePresetsFor(
      *kind, outer_cmd_ == guide::SpinOuterCmd::Velocity, ref_curve_);
  for (const auto& p : presets) {
    if (p.id == preset_id) {
      ref_preset_id_ = p.id;
      const bool keep_ff = ref_curve_.feedforward;
      ref_curve_ = p.values;
      ref_curve_.feedforward = keep_ff;
      if (!has_run_trace_) resetIdleScopePreview();
      refreshAll(has_run_trace_);
      emit targetSpinsChanged();
      emit targetSlidersChanged();
      return;
    }
  }
}

void GuideSpinViewModel::setRefFeedforward(bool on) {
  if (ref_curve_.feedforward == on) return;
  ref_curve_.feedforward = on;
  if (isBusy() && run_was_curve_) {
    run_curve_feedforward_ = on;
    // 从当前末尾之后重新统计指标，保留切换前的波形但排除切换前样本。
    run_metrics_start_sec_ =
        d_->scope_history.isEmpty() ? 0.0 : (d_->scope_history.last().t + 1e-6);
  }
  curve_metrics_timer_.invalidate();
  syncRefCurveUi();
  refreshCurveMetrics();
  notifyTargetChange();
  emit stateChanged();
  emit telemetryChanged();
}

double GuideSpinViewModel::impFieldValue(int index) const {
  if (index < 0 || index >= static_cast<int>(imp_values_.size())) return 0.0;
  return imp_values_[index];
}

QVariantMap GuideSpinViewModel::impFieldUiState(int index) const {
  if (index < 0 || index >= static_cast<int>(kImpFieldSpecs.size())) return {};
  const auto& s = kImpFieldSpecs[index];
  double sl_min = s.slider_min / s.slider_scale;
  double sl_max = s.slider_max / s.slider_scale;
  if (index == 4) {
    const double ff_bound =
        std::clamp(appliedValue(u"torque_limit_nm"_s, 0.6), 0.1, 5.0);
    sl_min = -ff_bound;
    sl_max = ff_bound;
  }
  return QVariantMap{
      {u"invalid"_s, imp_invalid_[index]},
      {u"badge"_s, imp_badges_[index]},
      {u"sliderMin"_s, sl_min},
      {u"sliderMax"_s, sl_max},
      {u"sliderStep"_s, 1.0 / s.slider_scale},
  };
}

void GuideSpinViewModel::setImpFieldValue(int index, double val,
                                          bool from_slider) {
  if (index < 0 || index >= static_cast<int>(kImpFieldSpecs.size()) ||
      !std::isfinite(val)) {
    return;
  }
  const auto& spec = kImpFieldSpecs[index];
  const double clamped = std::clamp(val, spec.min_val, spec.max_val);
  if (SameValue(imp_values_[index], clamped)) return;
  imp_values_[index] = clamped;
  imp_preset_id_.clear();
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  requestIdleScopePreview(from_slider);
  const auto validation = currentImpedanceValidation();
  refreshImpedanceUi(&validation);
  refreshBanner(&validation);
  refreshStartButtonState(&validation);
  if (!isBusy() && !has_run_trace_) refreshIdleStatus();
  requestTargetChange(from_slider, &validation);
  emit stateChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::applyImpedancePreset(int index) {
  if (phase_ == guide::SpinPhase::Stopping) return;
  if (index < 0 || index >= static_cast<int>(kImpPresets.size())) return;
  const auto& preset = kImpPresets[index];
  imp_preset_id_ = QString::fromLatin1(preset.id);
  if (!isBusy()) {
    excitation_ = preset.excitation;
  }
  for (int i = 0; i < 5; ++i) {
    imp_values_[i] = preset.values[i];
  }
  emit targetSpinsChanged();
  emit targetSlidersChanged();
  const bool plot_updated = !isBusy() && !has_run_trace_;
  if (plot_updated) resetIdleScopePreview();
  refreshAll(!plot_updated);
  notifyTargetChange();
}

void GuideSpinViewModel::alignImpedancePosition() {
  if (phase_ == guide::SpinPhase::Stopping) return;
  const double meas_q = has_latest_telemetry_ && latest_telemetry_.encoderValid
                            ? latest_telemetry_.posTurns * kTwoPi
                            : 0.0;
  imp_preset_id_.clear();
  imp_values_[0] = std::round(meas_q * 10000.0) / 10000.0;
  emit targetSpinsChanged();
  emit targetSlidersChanged();
  requestIdleScopePreview(false);
  const auto val = currentImpedanceValidation();
  refreshImpedanceUi(&val);
  refreshBanner(&val);
  refreshStartButtonState(&val);
  if (!isBusy() && !has_run_trace_) refreshIdleStatus();
  notifyTargetChange(&val);
  emit stateChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::triggerSimulationDisturbance() {
  if (is_simulation_ && phase_ == guide::SpinPhase::Running) {
    emit simulationDisturbanceRequested(0.08);
  }
}

void GuideSpinViewModel::setImpRenewHz(int hz) {
  if (phase_ == guide::SpinPhase::Stopping) return;
  const int clamped = std::clamp(hz, 20, 100);
  if (imp_renew_hz_ == clamped) return;
  imp_renew_hz_ = clamped;
  refreshAll();
  notifyTargetChange();
}

void GuideSpinViewModel::commitIdlePreviewAndTarget(bool) {
  flushIdleScopePreview();
  flushTargetNotify();
}

double GuideSpinViewModel::paramDraftValue(const QString& key) const {
  return draftValue(key, 0.0);
}

void GuideSpinViewModel::setParamDraftValue(const QString& key, double val) {
  if (!std::isfinite(val)) return;
  if (SameValue(draftValue(key, val), val) && !write_pending_ &&
      !write_confirmed_ && write_message_.isEmpty()) {
    return;
  }
  clearWriteFeedback();
  draft_params_.insert(key, val);
  refreshParamBadges();
  emit paramValuesChanged();
  emit stateChanged();
}

bool GuideSpinViewModel::paramCellDisabled(const QString& key) const {
  const bool lock_all = !canEditRam();
  return lock_all ||
         (velDirectActive() && (key == u"cascade_position_kp"_s ||
                                key == u"trajectory_velocity_turns_s"_s));
}

bool GuideSpinViewModel::feedforwardEnabled(int idx) const {
  if (idx < 0 || idx >= static_cast<int>(kFfKeys.size())) return false;
  return draftValue(QString::fromLatin1(kFfKeys[idx]), 0.0) != 0.0;
}

void GuideSpinViewModel::setFeedforwardEnabled(int idx, bool enabled) {
  if (idx < 0 || idx >= static_cast<int>(kFfKeys.size())) return;
  clearWriteFeedback();
  draft_params_.insert(QString::fromLatin1(kFfKeys[idx]), enabled ? 1 : 0);
  refreshParamBadges();
  emit stateChanged();
}

void GuideSpinViewModel::resetActiveParams() {
  if (!canEditRam()) return;
  clearWriteFeedback();
  for (const auto& k : activeParamKeys()) {
    draft_params_.insert(k, applied_params_.value(k));
  }
  emit paramValuesChanged();
  refreshAll();
}

void GuideSpinViewModel::applyActiveParams() {
  if (!canEditRam()) return;
  const QJsonObject diff = dirtyValues(activeParamKeys());
  if (!diff.isEmpty()) emit writeParametersRequested(diff);
}

void GuideSpinViewModel::applyBenchParams() {
  if (!canEditRam()) return;
  QStringList bench_keys;
  for (const auto& s : kBenchSpecs) bench_keys << QString::fromLatin1(s.key);
  const QJsonObject diff = dirtyValues(bench_keys);
  if (!diff.isEmpty()) emit writeParametersRequested(diff);
}

void GuideSpinViewModel::openBenchDialog() { setBenchDialogOpen(true); }

void GuideSpinViewModel::requestSaveToFlash() {
  QStringList bench_keys;
  for (const auto& s : kBenchSpecs) bench_keys << QString::fromLatin1(s.key);
  if (!canEditRam() || !dirtyValues(activeParamKeys()).isEmpty() ||
      !dirtyValues(bench_keys).isEmpty()) {
    return;
  }
  save_flash_confirm_open_ = true;
  emit stateChanged();
}

void GuideSpinViewModel::confirmSaveToFlash() {
  if (!save_flash_confirm_open_) return;
  save_flash_confirm_open_ = false;
  emit stateChanged();
  emit saveToFlashRequested();
}

void GuideSpinViewModel::cancelSaveToFlash() {
  if (!save_flash_confirm_open_) return;
  save_flash_confirm_open_ = false;
  emit stateChanged();
}

void GuideSpinViewModel::setConfirmChecked(bool checked) {
  if (confirm_checked_ == checked) return;
  confirm_checked_ = checked;
  refreshButtons();
  emit stateChanged();
}

void GuideSpinViewModel::requestStart() {
  if (!can_start_) return;
  emit startSpinRequested(buildTarget());
}

void GuideSpinViewModel::requestStop() { emit stopSpinRequested(); }

void GuideSpinViewModel::requestEmergencyStop() {
  emit emergencyStopRequested();
}

void GuideSpinViewModel::triggerBannerAction() {
  const QString act = blocker_action_id_;
  if (act == u"switch-open"_s) {
    if (!isBusy()) {
      mode_ = guide::SpinMode::OpenLoop;
      has_run_trace_ = false;
      confirm_checked_ = false;
      resetIdleScopePreview();
      refreshAll(false);
    }
  } else if (act == u"switch-controller"_s) {
    if (!canEditRam() || !supportsCascade()) return;
    confirm_checked_ = false;
    const int target_ctrl = effectiveOuterView() == OuterView::Cascade ? 1 : 0;
    emit stateChanged();
    emit writeParametersRequested({{u"outer_loop_mode"_s, target_ctrl}});
  } else if (act == u"open-bench"_s) {
    openBenchDialog();
  } else if (act == u"imp-set-ref"_s) {
    if (canEditRam()) emit setPositionReferenceRequested(0.0);
  } else if (act == u"clear-fault"_s) {
    emit clearFaultRequested();
  } else if (act == u"reprobe"_s) {
    emit reprobeRequested();
  } else if (act == u"details"_s) {
    emit statusDetailsRequested();
  }
}

void GuideSpinViewModel::requestStatusDetails() {
  emit statusDetailsRequested();
}

void GuideSpinViewModel::setScopeWindowSec(int sec) {
  if (sec != 5 && sec != 10 && sec != 30) return;
  scope_window_sec_ = double(sec);
  curve_metrics_timer_.invalidate();
  refreshScopeSampleText();
  if (!isBusy() && !has_run_trace_ && !scope_frozen_ &&
      (isCurveModeActive() || excitation_ == guide::SpinExcitation::Step)) {
    resetIdleScopePreview();
  } else {
    updateWavePlot(isBusy());
  }
  emit stateChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::setStreamRateHz(int hz) {
  const int clamped = std::clamp(hz, 1, 500);
  if (stream_rate_hz_ == clamped) return;
  stream_rate_hz_ = clamped;
  refreshScopeSampleText();
  emit streamRateHzChanged(stream_rate_hz_);
  emit stateChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::setShowRefTraces(bool on) {
  if (show_ref_traces_ == on) return;
  show_ref_traces_ = on;
  updateWavePlot(isBusy());
  emit stateChanged();
}

void GuideSpinViewModel::setScopeFrozen(bool on) {
  if (scope_frozen_ == on) return;
  if (on) {
    scope_frozen_ = true;
    d_->frozen_scope_history = d_->scope_history;
  } else {
    scope_frozen_ = false;
    d_->frozen_scope_history.clear();
  }
  refreshAll();
  updateWavePlot(isBusy());
}

void GuideSpinViewModel::clearScopeTrace() {
  if (isBusy()) return;
  has_run_trace_ = false;
  last_run_was_curve_ = false;
  active_sample_rate_hz_ = 0;
  active_uart_stream_ = false;
  clearFreezeState();
  resetIdleScopePreview();
  refreshAll(false);
}

void GuideSpinViewModel::setShowErrorTrack(bool on) {
  if (show_error_track_ == on) return;
  show_error_track_ = on;
  updateWavePlot(isBusy());
  emit stateChanged();
}

void GuideSpinViewModel::selectMode(guide::SpinMode m) {
  setMode(static_cast<int>(m));
}

void GuideSpinViewModel::setAppearance(const AppearanceTheme& theme) {
  scope_plot_.setAppearance(theme);
  live_dot_color_ = theme.statusSuccessInk();
  const QColor canvas = theme.plotCanvas();
  const QColor muted = theme.panelMuted(QColor(u"#716456"_s));
  static constexpr std::array<int, 5> kIndices{{4, 3, 6, -1, 5}};
  for (size_t i = 0; i < legend_colors_.size(); ++i) {
    legend_colors_[i] =
        kIndices[i] >= 0
            ? theme.semanticInk(wavePlotChannelColor(kIndices[i]), canvas, 3.0)
            : muted;
  }
  emit stateChanged();
}

void GuideSpinViewModel::setConnectionState(bool available, bool simulation,
                                            bool external_busy,
                                            bool unknown_output,
                                            const QString& link_label,
                                            bool status_or_local_write) {
  const bool conn_changed =
      (available != conn_available_) || (simulation != is_simulation_);
  const bool source_changed =
      simulation != is_simulation_ ||
      (!link_label.isEmpty() && link_label != link_text_);
  if (!conn_changed && !source_changed && external_busy == ext_busy_ &&
      unknown_output == unknown_out_ &&
      status_or_local_write == quiet_operation_) {
    return;
  }
  const bool unknown_changed = unknown_output != unknown_out_;
  if (source_changed) {
    info_reply_ = {};
    readiness_reply_ = {};
    applied_params_ = DefaultSpinParameters();
    draft_params_ = applied_params_;
    emit paramValuesChanged();
  }
  if (conn_changed || source_changed) {
    clearWriteFeedback();
    readback_keys_.clear();
    status_reply_ = {};
    has_latest_telemetry_ = false;
    telemetry_faulted_ = false;
    active_sample_rate_hz_ = 0;
    active_uart_stream_ = false;
    save_flash_confirm_open_ = false;
  }
  conn_available_ = available;
  is_simulation_ = simulation;
  if (source_changed) {
    outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
  }
  ext_busy_ = external_busy;
  quiet_operation_ = status_or_local_write;
  unknown_out_ = unknown_output;
  if (!link_label.isEmpty()) link_text_ = link_label;
  if (conn_changed) {
    confirm_checked_ = false;
  }
  if (conn_changed || source_changed) {
    refreshTargetBounds();
    refreshIdleScopePreview();
  }
  if (conn_changed || source_changed || unknown_changed) {
    refreshAll();
  } else {
    refreshOperationalUi();
    emit stateChanged();
    emit telemetryChanged();
  }
}

void GuideSpinViewModel::setDeviceReadback(const QJsonObject& info,
                                           const QJsonObject& status,
                                           const QJsonObject& readiness) {
  const bool clear_tel_fault =
      telemetry_faulted_ && !isBusy() && device::hasConfirmedProtection(status);
  const bool readback_reset =
      info.isEmpty() && status.isEmpty() && readiness.isEmpty();
  if (!readback_reset && !clear_tel_fault && info == info_reply_ &&
      status == status_reply_ && readiness == readiness_reply_) {
    return;
  }
  const auto uid = info.value(u"board_uid"_s);
  const auto previous_uid = info_reply_.value(u"board_uid"_s);
  const bool source_changed =
      readback_reset ||
      (previous_uid.isString() && uid.isString() && uid != previous_uid);
  const bool prior_encoder_valid = encoderValid();
  const bool prior_device_cascade = deviceCascade();
  const bool prior_cascade_support = supportsCascade();
  const auto prior_outer_view = effectiveOuterView();
  if (source_changed) {
    clearWriteFeedback();
    readback_keys_.clear();
    applied_params_ = DefaultSpinParameters();
    draft_params_ = applied_params_;
    emit paramValuesChanged();
    outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
    telemetry_faulted_ = false;
    confirm_checked_ = false;
  }
  const QString key = u"outer_loop_mode"_s;
  const bool had_outer_mode = readback_keys_.contains(key);
  info_reply_ = info;
  status_reply_ = status;
  readiness_reply_ = readiness;
  if (clear_tel_fault) telemetry_faulted_ = false;
  if (!is_simulation_ && status.value(key).isDouble()) {
    const auto actual = status.value(key);
    draft_params_.insert(key, actual);
    applied_params_.insert(key, actual);
    readback_keys_.insert(key);
    if (outer_view_ != OuterView::Impedance &&
        (!had_outer_mode || prior_device_cascade != deviceCascade())) {
      outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
    }
  } else if (!is_simulation_ && status.value(u"state"_s).isString()) {
    readback_keys_.remove(key);
    if (outer_view_ != OuterView::Impedance && !supportsCascade()) {
      outer_view_ = OuterView::Single;
    }
  }
  const bool cascade_changed = prior_device_cascade != deviceCascade();
  if (source_changed || cascade_changed) refreshTargetBounds();
  if (source_changed || cascade_changed ||
      prior_encoder_valid != encoderValid()) {
    refreshIdleScopePreview();
  }
  if (source_changed || cascade_changed ||
      prior_cascade_support != supportsCascade() ||
      prior_outer_view != effectiveOuterView()) {
    refreshAll(false);
  } else {
    refreshOperationalUi();
    if (!isBusy() && !has_run_trace_) refreshIdleStatus();
    emit stateChanged();
    emit telemetryChanged();
  }
}

void GuideSpinViewModel::applyLoadedParameters(const QJsonObject& parameters) {
  if (parameters.isEmpty()) return;
  const QString mode_key = u"outer_loop_mode"_s;
  const bool had_outer_mode = readback_keys_.contains(mode_key);
  const bool prior_device_cascade = deviceCascade();
  const auto pending = dirtyValues(parameters.keys());
  bool changed = false;
  bool draft_updated = false;
  for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
    const bool follow_readback =
        it.key() == mode_key || !pending.contains(it.key());
    if (readback_keys_.contains(it.key()) &&
        applied_params_.value(it.key()) == it.value() &&
        (!follow_readback || draft_params_.value(it.key()) == it.value())) {
      continue;
    }
    changed = true;
    applied_params_.insert(it.key(), it.value());
    if (follow_readback) {
      draft_params_.insert(it.key(), it.value());
      draft_updated = true;
    }
    readback_keys_.insert(it.key());
  }
  if (!changed) return;
  if (parameters.contains(mode_key) && outer_view_ != OuterView::Impedance &&
      (!had_outer_mode || prior_device_cascade != deviceCascade())) {
    outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
  }
  if (draft_updated) emit paramValuesChanged();
  refreshTargetBounds();
  refreshIdleScopePreview();
  refreshAll(false);
}

void GuideSpinViewModel::setParameterWritePending() {
  clearWriteFeedback();
  write_from_bench_ = bench_dialog_open_;
  write_origin_keys_ = activeParamKeys();
  write_pending_ = true;
  write_feedback_timer_->start(250);
  refreshOperationalUi();
  emit stateChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::notifyParameterWriteFailed(
    const QString& summary, bool verification_uncertain) {
  clearWriteFeedback();
  write_message_ = summary;
  write_uncertain_ = verification_uncertain;
  refreshOperationalUi();
  if (inlineWriteFeedback(activeParamKeys())) progress_text_ = summary;
  emit stateChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::notifyParametersWritten(const QJsonObject& parameters,
                                                 const QString& summary) {
  const QString mode_key = u"outer_loop_mode"_s;
  const bool prior_device_cascade = deviceCascade();
  for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
    applied_params_.insert(it.key(), it.value());
    draft_params_.insert(it.key(), it.value());
    readback_keys_.insert(it.key());
  }
  if (parameters.contains(mode_key) && outer_view_ != OuterView::Impedance &&
      (prior_device_cascade != deviceCascade() || outerViewMismatch())) {
    outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
  }
  const QString pos_reason = readiness_reply_.value(u"position"_s)
                                 .toObject()
                                 .value(u"reason"_s)
                                 .toString();
  if (parameters.contains(mode_key) || parameters.contains(u"velocity_kp"_s) ||
      parameters.contains(u"cascade_position_kp"_s) ||
      IsOuterParamReason(pos_reason)) {
    readiness_reply_.remove(u"position"_s);
  }
  const QString imp_reason = readiness_reply_.value(u"impedance"_s)
                                 .toObject()
                                 .value(u"reason"_s)
                                 .toString();
  if (parameters.contains(mode_key) || parameters.contains(u"pole_pairs"_s) ||
      parameters.contains(u"pll_filter_hz"_s) ||
      parameters.contains(u"torque_constant_nm_per_a"_s) ||
      parameters.contains(u"torque_limit_nm"_s) ||
      parameters.contains(u"velocity_limit_turns_s"_s) ||
      IsImpParamReason(imp_reason)) {
    readiness_reply_.remove(u"impedance"_s);
  }
  const bool confirm_write = write_pending_;
  clearWriteFeedback();
  write_confirmed_ = confirm_write;
  if (confirm_write) write_message_ = summary;
  emit paramValuesChanged();
  refreshTargetBounds();
  refreshIdleScopePreview();
  if (parameters.contains(mode_key)) {
    refreshAll(false);
  } else {
    refreshImpedanceUi();
    syncRefCurveUi();
    refreshOpenLoopTargetLabels();
    refreshVelocityTargetLabels();
    refreshOperationalUi();
    emit stateChanged();
    emit telemetryChanged();
  }
}

void GuideSpinViewModel::setSpinPhase(guide::SpinPhase phase,
                                      const QString& detail) {
  phase_ = phase;
  phase_detail_ = detail;
  if (phase != guide::SpinPhase::Running) {
    target_notify_timer_->stop();
    pending_target_notify_ = false;
  }
  if (phase == guide::SpinPhase::Idle || phase == guide::SpinPhase::Fault ||
      phase == guide::SpinPhase::Uncertain) {
    confirm_checked_ = false;
    if (pending_redraw_) {
      flushTelemetryUi();
    } else {
      updateWavePlot(false);
    }
  } else if (phase == guide::SpinPhase::Running) {
    redraw_timer_->stop();
    pending_redraw_ = false;
    clearFreezeState();
    active_sample_rate_hz_ = 0;
    active_uart_stream_ = false;
    has_latest_telemetry_ = false;
    has_run_trace_ = true;
    run_was_curve_ = isCurveModeActive();
    last_run_was_curve_ = run_was_curve_;
    run_curve_kind_ = guide::curveKindFromExcitation(excitation_)
                          .value_or(guide::RefCurveKind::Sine);
    run_outer_cmd_vel_ = outer_cmd_ == guide::SpinOuterCmd::Velocity;
    run_curve_freq_hz_ = ref_curve_.freqHz;
    run_curve_feedforward_ = ref_curve_.feedforward;
    run_metrics_start_sec_ = 0.0;
    curve_metrics_timer_.invalidate();
    d_->scope_history.clear();
  }
  kpi_vals_[3] = phase == guide::SpinPhase::Running     ? u"输出中"_s
                 : phase == guide::SpinPhase::Stopping  ? u"停机中"_s
                 : phase == guide::SpinPhase::Fault     ? u"故障锁存"_s
                 : phase == guide::SpinPhase::Uncertain ? u"状态未知"_s
                                                        : u"待机"_s;
  if (!detail.isEmpty()) progress_text_ = detail;
  refreshAll();
}

void GuideSpinViewModel::appendTelemetry(const guide::SpinTelemetry& sample) {
  bool fault_changed = false;
  ingestTelemetrySample(sample, fault_changed);
  if (fault_changed) {
    refreshOperationalUi();
    emit stateChanged();
  }
  if (!isBusy()) {
    flushTelemetryUi();
  } else {
    pending_redraw_ = true;
    if (page_active_ && !redraw_timer_->isActive()) {
      redraw_timer_->start(kScopeRedrawIntervalMs);
    }
  }
}

void GuideSpinViewModel::appendTelemetryBatch(
    const QList<guide::SpinTelemetry>& samples) {
  if (samples.isEmpty()) return;
  bool fault_changed = false;
  for (const auto& sample : samples) {
    ingestTelemetrySample(sample, fault_changed);
  }
  if (fault_changed) {
    refreshOperationalUi();
    emit stateChanged();
  }
  if (!isBusy()) {
    flushTelemetryUi();
  } else {
    pending_redraw_ = true;
    if (page_active_ && !redraw_timer_->isActive()) {
      redraw_timer_->start(kScopeRedrawIntervalMs);
    }
  }
}

void GuideSpinViewModel::showMessage(const QString& message) {
  if (message.isEmpty() || progress_text_ == message) return;
  progress_text_ = message;
  emit telemetryChanged();
}

guide::SpinTarget GuideSpinViewModel::currentTarget() const {
  return buildTarget();
}

double GuideSpinViewModel::appliedValue(const QString& key,
                                        double fallback) const {
  const auto v = applied_params_.value(key);
  return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble() : fallback;
}

double GuideSpinViewModel::draftValue(const QString& key,
                                      double fallback) const {
  const auto v = draft_params_.value(key);
  return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble() : fallback;
}

int GuideSpinViewModel::activePolePairs() const {
  return std::clamp(int(std::lround(appliedValue(u"pole_pairs"_s, 7.0))), 1,
                    30);
}

bool GuideSpinViewModel::isBusy() const {
  return phase_ == guide::SpinPhase::Running ||
         phase_ == guide::SpinPhase::Stopping;
}

bool GuideSpinViewModel::isRemoteActive() const {
  if (isBusy() || status_reply_.isEmpty()) return false;
  const QString st = status_reply_.value(u"state"_s).toString();
  return !st.isEmpty() && st != u"idle"_s && st != u"fault"_s;
}

bool GuideSpinViewModel::statusFaulted() const {
  return phase_ == guide::SpinPhase::Fault || telemetry_faulted_ ||
         device::reportsFault(status_reply_);
}

bool GuideSpinViewModel::statusUnknown() const {
  return unknown_out_ || phase_ == guide::SpinPhase::Uncertain;
}

void GuideSpinViewModel::clearWriteFeedback() {
  write_feedback_timer_->stop();
  write_pending_ = false;
  if (!write_confirmed_ && !write_message_.isEmpty() &&
      progress_text_ == write_message_) {
    progress_text_.clear();
  }
  write_confirmed_ = false;
  write_message_.clear();
  write_uncertain_ = false;
}

bool GuideSpinViewModel::encoderValid() const {
  if (status_reply_.isEmpty() || !status_reply_.contains(u"encoder_valid"_s)) {
    return true;
  }
  return TruthFlag(status_reply_, u"encoder_valid"_s);
}

GuideSpinViewModel::OuterView GuideSpinViewModel::effectiveOuterView() const {
  if (outer_view_ == OuterView::Impedance) return OuterView::Impedance;
  return supportsCascade() ? outer_view_ : OuterView::Single;
}

bool GuideSpinViewModel::isCurveModeActive() const {
  return mode_ == guide::SpinMode::Outer && !isImpedanceView() &&
         guide::isCurveExcitation(excitation_);
}

bool GuideSpinViewModel::showsCurveMetricsBar() const {
  return mode_ == guide::SpinMode::Outer && !isImpedanceView() &&
         (guide::isCurveExcitation(excitation_) || last_run_was_curve_);
}

bool GuideSpinViewModel::curveUnsupported() const {
  return isCurveModeActive() && !is_simulation_ && !info_reply_.isEmpty() &&
         info_reply_.value(u"fw"_s).toInt(0) < 5;
}

guide::RefCurveValidation GuideSpinViewModel::currentCurveValidation() const {
  const auto kind = guide::curveKindFromExcitation(excitation_)
                        .value_or(guide::RefCurveKind::Sine);
  return guide::validateRefCurve(
      kind, outer_cmd_ == guide::SpinOuterCmd::Velocity, applied_params_,
      deviceCascade(), duration_sec_, ref_curve_);
}

QString GuideSpinViewModel::curveBlockerReason() const {
  if (!isCurveModeActive()) return {};
  const bool vel_cmd = outer_cmd_ == guide::SpinOuterCmd::Velocity;
  if (deviceCascade()) {
    if ((is_simulation_ || readback_keys_.contains(u"velocity_kp"_s)) &&
        appliedValue(u"velocity_kp"_s, 0.0) <= 0.0) {
      return u"velocity_kp"_s;
    }
    if (!vel_cmd) {
      if ((is_simulation_ ||
           readback_keys_.contains(u"cascade_position_kp"_s)) &&
          appliedValue(u"cascade_position_kp"_s, 0.0) <= 0.0) {
        return u"cascade_position_kp"_s;
      }
      const double traj = appliedValue(u"trajectory_velocity_turns_s"_s, 0.0);
      const double hard = appliedValue(u"velocity_limit_turns_s"_s, 0.0);
      if ((is_simulation_ ||
           readback_keys_.contains(u"trajectory_velocity_turns_s"_s)) &&
          (traj <= 0.0 || (hard > 0.0 && traj >= hard))) {
        return u"trajectory_velocity_turns_s"_s;
      }
    }
  }
  const auto v = currentCurveValidation();
  return v.ok ? QString{} : v.code;
}

bool GuideSpinViewModel::outerViewMismatch() const {
  if (mode_ != guide::SpinMode::Outer || !supportsCascade()) return false;
  const auto view = effectiveOuterView();
  if (view == OuterView::Impedance) return false;
  return (view == OuterView::Cascade) != deviceCascade();
}

bool GuideSpinViewModel::impedanceUnsupported() const {
  return isImpedanceView() && !is_simulation_ && !info_reply_.isEmpty() &&
         info_reply_.value(u"fw"_s).toInt(0) < 5;
}

guide::SpinImpedanceTarget GuideSpinViewModel::impTargetDraft() const {
  guide::SpinImpedanceTarget imp;
  imp.qRefRad = imp_values_[0];
  imp.omegaRefRadS = imp_values_[1];
  imp.kpNmPerRad = imp_values_[2];
  imp.kdNmSPerRad = imp_values_[3];
  imp.tauFfNm = imp_values_[4];
  imp.renewHz = imp_renew_hz_;
  return imp;
}

guide::ImpedanceValidation GuideSpinViewModel::currentImpedanceValidation()
    const {
  const double pos_rad = has_latest_telemetry_ && latest_telemetry_.encoderValid
                             ? latest_telemetry_.posTurns * kTwoPi
                             : 0.0;
  const double vel_rad_s =
      has_latest_telemetry_ && latest_telemetry_.encoderValid
          ? latest_telemetry_.speedRps * kTwoPi
          : 0.0;
  return guide::validateImpedanceTarget(impTargetDraft(), applied_params_,
                                        pos_rad, vel_rad_s);
}

QStringList GuideSpinViewModel::collectImpedanceMissingParams(
    const QString& fw_reason, bool& missing_kt) const {
  QStringList missing;
  missing_kt = false;
  auto is_missing = [&](const QString& key, const QString& reason_name) {
    if (!fw_reason.isEmpty() && fw_reason == reason_name) return true;
    return (is_simulation_ || readback_keys_.contains(key)) &&
           appliedValue(key, 0.0) <= 0.0;
  };
  if (is_missing(u"torque_constant_nm_per_a"_s, u"torque_constant"_s)) {
    missing << u"力矩常数 Kt"_s;
    missing_kt = true;
  }
  if (is_missing(u"torque_limit_nm"_s, u"torque_limit"_s)) {
    missing << u"力矩上限"_s;
  }
  if (is_missing(u"velocity_limit_turns_s"_s, u"velocity_limit"_s)) {
    missing << u"超速保护阈值"_s;
  }
  return missing;
}

bool GuideSpinViewModel::impReadinessBlocked(
    const guide::ImpedanceValidation* pre_imp) const {
  const auto entry = readiness_reply_.value(u"impedance"_s).toObject();
  if (!entry.isEmpty() && entry.contains(u"ready"_s)) {
    if (!entry.value(u"ready"_s).toBool()) return true;
  } else {
    if (applied_params_.contains(u"commutation_calibrated"_s) &&
        applied_params_.value(u"commutation_calibrated"_s).toInt() == 0) {
      return true;
    }
    if (!encoderValid()) return true;
    bool unused_kt = false;
    if (!collectImpedanceMissingParams({}, unused_kt).isEmpty()) return true;
  }
  return !(pre_imp ? pre_imp->ok : currentImpedanceValidation().ok);
}

QStringList GuideSpinViewModel::collectOuterMissingParams(
    bool cascade, guide::SpinOuterCmd cmd, const QString& fw_reason,
    bool& missing_kt) const {
  QStringList missing;
  missing_kt = false;
  auto is_missing = [&](const QString& key, const QString& reason_name) {
    if (!fw_reason.isEmpty() && fw_reason == reason_name) return true;
    return (is_simulation_ || readback_keys_.contains(key)) &&
           appliedValue(key, 0.0) <= 0.0;
  };
  if (is_missing(u"torque_constant_nm_per_a"_s, u"torque_constant"_s)) {
    missing << u"力矩常数 Kt"_s;
    missing_kt = true;
  }
  if (is_missing(u"torque_limit_nm"_s, u"torque_limit"_s)) {
    missing << u"力矩上限"_s;
  }
  if (is_missing(u"velocity_limit_turns_s"_s, u"velocity_limit"_s)) {
    missing << u"超速保护阈值"_s;
  }
  if (cascade) {
    if (is_missing(u"velocity_kp"_s, u"velocity_kp"_s)) {
      missing << u"速度 Kp"_s;
    }
    if (cmd == guide::SpinOuterCmd::Position &&
        is_missing(u"cascade_position_kp"_s, u"cascade_position_kp"_s)) {
      missing << u"位置 Kp"_s;
    }
  } else if (is_missing(u"position_kp"_s, u"position_kp"_s)) {
    missing << u"Kp"_s;
  }
  return missing;
}

bool GuideSpinViewModel::closedLoopBlocked(
    const guide::ImpedanceValidation* pre_imp) const {
  if (mode_ == guide::SpinMode::OpenLoop) return false;
  if (isImpedanceView()) {
    return impedanceUnsupported() || impReadinessBlocked(pre_imp);
  }
  const QString key =
      mode_ == guide::SpinMode::Current ? u"current"_s : u"position"_s;
  const auto entry = readiness_reply_.value(key).toObject();
  if (mode_ == guide::SpinMode::Outer && outerViewMismatch()) return true;
  const QString blocker =
      isCurveModeActive() ? curveBlockerReason() : cascadeBlocker(outer_cmd_);
  if (!entry.isEmpty() && entry.contains(u"ready"_s)) {
    if (!entry.value(u"ready"_s).toBool()) return true;
    return !blocker.isEmpty();
  }
  if (applied_params_.contains(u"commutation_calibrated"_s) &&
      applied_params_.value(u"commutation_calibrated"_s).toInt() == 0) {
    return true;
  }
  if (!encoderValid()) return true;
  if (mode_ == guide::SpinMode::Outer) {
    bool unused_kt = false;
    if (!collectOuterMissingParams(deviceCascade(), outer_cmd_, {}, unused_kt)
             .isEmpty()) {
      return true;
    }
    return !blocker.isEmpty();
  }
  return false;
}

bool GuideSpinViewModel::openLoopUnsupported() const {
  return mode_ == guide::SpinMode::OpenLoop && !info_reply_.isEmpty() &&
         info_reply_.value(u"fw"_s).toInt(0) < 5;
}

QString GuideSpinViewModel::cascadeBlocker(guide::SpinOuterCmd command) const {
  if (mode_ != guide::SpinMode::Outer || !deviceCascade()) return {};
  const auto unconfigured = [this](const QString& key) {
    return (is_simulation_ || readback_keys_.contains(key)) &&
           appliedValue(key, 0.0) <= 0.0;
  };
  if (unconfigured(u"velocity_kp"_s)) return u"velocity_kp"_s;
  QJsonObject motion;
  for (const auto& key :
       {u"velocity_limit_turns_s"_s, u"trajectory_velocity_turns_s"_s,
        u"cascade_position_kp"_s}) {
    if (is_simulation_ || readback_keys_.contains(key)) {
      motion.insert(key, applied_params_.value(key));
    }
  }
  return guide::cascadeMotionBlocker(command, vel_speed_rps_, motion);
}

QStringList GuideSpinViewModel::activeParamKeys() const {
  QStringList keys;
  if (mode_ == guide::SpinMode::OpenLoop) {
    for (const auto& s : kBenchSpecs) keys << QString::fromLatin1(s.key);
  } else if (mode_ == guide::SpinMode::Current) {
    for (const auto& s : kInnerSpecs) keys << QString::fromLatin1(s.key);
    keys << u"current_limit_a"_s << u"resistance_feedforward_enabled"_s
         << u"inductance_feedforward_enabled"_s
         << u"back_emf_feedforward_enabled"_s;
  } else if (effectiveOuterView() == OuterView::Impedance) {
    keys << u"torque_limit_nm"_s << u"velocity_limit_turns_s"_s;
  } else {
    if (effectiveOuterView() == OuterView::Cascade) {
      for (const auto& s : kCascadeSpecs) keys << QString::fromLatin1(s.key);
    } else {
      for (const auto& s : kSingleSpecs) keys << QString::fromLatin1(s.key);
    }
    for (const auto& s : kSharedOuterSpecs) keys << QString::fromLatin1(s.key);
  }
  return keys;
}

QJsonObject GuideSpinViewModel::dirtyValues(const QStringList& keys) const {
  QJsonObject diff;
  for (const auto& key : keys) {
    const double d = draftValue(key, 0.0);
    const double a = appliedValue(key, d);
    if (!SameValue(d, a)) diff.insert(key, d);
  }
  return diff;
}

bool GuideSpinViewModel::inlineWriteFeedback(const QStringList& keys) const {
  return !write_from_bench_ && write_origin_keys_ == keys;
}

QString GuideSpinViewModel::parameterReadbackLabel(const QStringList& keys,
                                                   bool dirty,
                                                   bool write_here) const {
  if (statusUnknown()) return u"输出状态未知"_s;
  if (conn_available_ && statusFaulted()) return u"设备故障"_s;
  if (write_here) {
    if (write_pending_ && !write_feedback_timer_->isActive()) {
      return u"写入中…"_s;
    }
    if (!write_confirmed_ && !write_message_.isEmpty()) {
      return write_uncertain_ ? u"读回未确认"_s : u"写入失败"_s;
    }
    if (write_confirmed_ && !dirty) return u"已写入 RAM"_s;
  }
  if (dirty) return u"待写入 RAM"_s;
  const bool complete = std::all_of(
      keys.begin(), keys.end(),
      [this](const QString& key) { return readback_keys_.contains(key); });
  return complete ? u"RAM 已读回"_s : u"未读回"_s;
}

double GuideSpinViewModel::speedRpsFromUnit(double display_val,
                                            SpeedUnit unit) const {
  if (unit == SpeedUnit::Rpm) return display_val / 60.0;
  if (unit == SpeedUnit::Hz) return display_val / activePolePairs();
  return display_val;
}

double GuideSpinViewModel::speedToUnit(double rps, SpeedUnit unit) const {
  if (unit == SpeedUnit::Rpm) return rps * 60.0;
  if (unit == SpeedUnit::Hz) return rps * activePolePairs();
  return rps;
}

guide::SpinTarget GuideSpinViewModel::buildTarget() const {
  guide::SpinTarget t;
  t.mode = mode_;
  t.outerLoop = isImpedanceView() ? guide::SpinOuterLoop::Impedance
                                  : guide::SpinOuterLoop::Position;
  t.outerCmd = outer_cmd_;
  t.excitation = excitation_;
  t.stepPeriodSec = step_period_sec_;
  t.durationMode =
      isImpedanceView() ? guide::SpinDurationMode::Continuous : duration_mode_;
  t.durationSec = duration_sec_;
  t.iqTargetA = iq_target_;
  t.olVoltageV = ol_voltage_;
  t.olDir = ol_dir_;
  t.olUseElecHz = (ol_unit_ == SpeedUnit::Hz);
  t.olSpeedRps = ol_speed_rps_;
  t.olElecHz = speedToUnit(ol_speed_rps_, SpeedUnit::Hz);
  t.velDir = vel_dir_;
  t.velSpeedRps = vel_speed_rps_;
  t.posMoveTurns = pos_move_;
  t.refCurve = ref_curve_;
  t.impedance = impTargetDraft();
  t.streamRateHz = stream_rate_hz_;
  t.parameters = applied_params_;
  if (!supportsCascade()) {
    t.parameters.remove(u"outer_loop_mode"_s);
    for (const auto& s : kCascadeSpecs) {
      t.parameters.remove(QString::fromLatin1(s.key));
    }
  }
  return t;
}

void GuideSpinViewModel::appendScopePoint(double t, double iq, double iq_ref,
                                          double spd, double spd_ref,
                                          double pos, double pos_ref,
                                          bool limited) {
  ScopePoint pt{t, iq, iq_ref, spd, spd_ref, pos, pos_ref, limited};
  if (!d_->scope_history.isEmpty()) {
    const double last_t = d_->scope_history.last().t;
    if (pt.t <= last_t) pt.t = last_t + 1e-4;
  }
  d_->scope_history.appendRaw(pt);
  d_->scope_history.trimToWindow();
}

void GuideSpinViewModel::clearFreezeState() {
  scope_frozen_ = false;
  d_->frozen_scope_history.clear();
}

void GuideSpinViewModel::requestIdleScopePreview(bool from_slider) {
  if (isBusy() || has_run_trace_) return;
  idle_preview_from_slider_ = from_slider;
  pending_idle_preview_ = true;
  if (!idle_preview_timer_->isActive()) {
    idle_preview_timer_->start(kUiRedrawIntervalMs);
  }
}

void GuideSpinViewModel::flushIdleScopePreview() {
  if (!pending_idle_preview_) return;
  idle_preview_timer_->stop();
  pending_idle_preview_ = false;
  if (!isBusy() && !has_run_trace_) resetIdleScopePreview();
}

void GuideSpinViewModel::requestTargetChange(
    bool from_slider, const guide::ImpedanceValidation* pre_imp) {
  if (phase_ != guide::SpinPhase::Running) return;
  if (from_slider) {
    pending_target_notify_ = true;
    if (!target_notify_timer_->isActive()) {
      target_notify_timer_->start(kUiRedrawIntervalMs);
    }
    return;
  }
  pending_target_notify_ = false;
  target_notify_timer_->stop();
  notifyTargetChange(pre_imp);
}

void GuideSpinViewModel::notifyTargetChange(
    const guide::ImpedanceValidation* pre_imp) {
  if (phase_ != guide::SpinPhase::Running) return;
  if (isImpedanceView() &&
      !(pre_imp ? pre_imp->ok : currentImpedanceValidation().ok)) {
    return;
  }
  if (isCurveModeActive() && !currentCurveValidation().ok) return;
  emit targetUpdated(buildTarget());
}

void GuideSpinViewModel::flushTargetNotify() {
  if (!pending_target_notify_) return;
  target_notify_timer_->stop();
  pending_target_notify_ = false;
  notifyTargetChange();
}

void GuideSpinViewModel::rebuildIdleScopePreview(bool skip_if_unchanged) {
  idle_preview_timer_->stop();
  pending_idle_preview_ = false;
  const double qnan = std::numeric_limits<double>::quiet_NaN();
  const bool enc = encoderValid();
  const bool imp = isImpedanceView();
  const auto imp_draft = impTargetDraft();

  if (!conn_available_ && !has_run_trace_ && !scope_frozen_) {
    d_->scope_history.clear();
    updateWavePlot(false);
    return;
  }

  QVector<ScopePoint> next;
  if (isCurveModeActive()) {
    const double span = scope_window_sec_;
    const auto kind = guide::curveKindFromExcitation(excitation_)
                          .value_or(guide::RefCurveKind::Sine);
    const bool is_vel = outer_cmd_ == guide::SpinOuterCmd::Velocity;
    const double dur = duration_sec_;
    const double peak_hz =
        kind == guide::RefCurveKind::Chirp
            ? std::max({0.05, ref_curve_.chirpStartHz, ref_curve_.chirpEndHz})
            : std::max(0.05, ref_curve_.freqHz);
    const int count = std::clamp(int(std::ceil(span * peak_hz * 32.0)) + 1, 240,
                                 kMaxScopeSamples);
    next.reserve(count);
    for (int i = 0; i < count; ++i) {
      const double t = (span * i) / (count - 1);
      const auto ref =
          guide::evaluateRefCurve(kind, is_vel, t, dur, ref_curve_);
      next.push_back({t, 0.0, qnan, enc ? 0.0 : qnan, enc ? ref.velRps : qnan,
                      enc ? 0.0 : qnan,
                      (enc && ref.posTurns.has_value()) ? *ref.posTurns : qnan,
                      false});
    }
  } else if (excitation_ == guide::SpinExcitation::Step) {
    const double span = scope_window_sec_;
    const double period = std::max(0.5, step_period_sec_);
    const double half = period * 0.5;
    const double iq_base =
        mode_ == guide::SpinMode::Current ? iq_target_ : qnan;
    const double spd_base =
        mode_ == guide::SpinMode::OpenLoop ? ol_dir_ * ol_speed_rps_
        : imp ? imp_draft.omegaRefRadS / kTwoPi
              : (mode_ == guide::SpinMode::Outer &&
                         outer_cmd_ == guide::SpinOuterCmd::Velocity
                     ? vel_dir_ * vel_speed_rps_
                     : qnan);
    const double pos_base = imp ? imp_draft.qRefRad / kTwoPi
                                : ((mode_ == guide::SpinMode::Outer &&
                                    outer_cmd_ == guide::SpinOuterCmd::Position)
                                       ? pos_move_
                                       : qnan);
    const int steps = std::min(128, int(std::ceil(span / half)));
    const double eps = 1e-4;
    for (int k = 0; k < steps; ++k) {
      const double t0 = k * half;
      if (t0 > span) break;
      const double t1 = std::min(span, (k + 1) * half);
      const double sign = (k % 2 == 0) ? 1.0 : -1.0;
      const double iq_r = std::isfinite(iq_base) ? iq_base * sign : qnan;
      const double spd_r =
          enc && std::isfinite(spd_base) ? spd_base * sign : qnan;
      const double pos_r =
          enc && std::isfinite(pos_base) ? pos_base * sign : qnan;
      if (k > 0 && t0 > 0.0) {
        next.push_back({t0 - eps, 0.0, iq_r, enc ? 0.0 : qnan, spd_r,
                        enc ? 0.0 : qnan, pos_r, false});
      }
      next.push_back({t0, 0.0, iq_r, enc ? 0.0 : qnan, spd_r, enc ? 0.0 : qnan,
                      pos_r, false});
      if (t1 > t0 + eps) {
        next.push_back({t1 - eps, 0.0, iq_r, enc ? 0.0 : qnan, spd_r,
                        enc ? 0.0 : qnan, pos_r, false});
      }
    }
  } else {
    const double iq_ref = mode_ == guide::SpinMode::Current ? iq_target_ : qnan;
    const double spd_ref =
        mode_ == guide::SpinMode::OpenLoop ? ol_dir_ * ol_speed_rps_
        : imp ? imp_draft.omegaRefRadS / kTwoPi
              : (mode_ == guide::SpinMode::Outer &&
                         outer_cmd_ == guide::SpinOuterCmd::Velocity
                     ? vel_dir_ * vel_speed_rps_
                     : qnan);
    const double pos_ref = imp ? imp_draft.qRefRad / kTwoPi
                               : ((mode_ == guide::SpinMode::Outer &&
                                   outer_cmd_ == guide::SpinOuterCmd::Position)
                                      ? pos_move_
                                      : qnan);
    next.push_back({0.0, 0.0, iq_ref, enc ? 0.0 : qnan, enc ? spd_ref : qnan,
                    enc ? 0.0 : qnan, enc ? pos_ref : qnan, false});
  }

  if (skip_if_unchanged && SameScopeHistory(d_->scope_history, next)) {
    return;
  }
  d_->scope_history.assign(next);
  updateWavePlot(false);
}

void GuideSpinViewModel::resetIdleScopePreview() {
  rebuildIdleScopePreview(false);
}

void GuideSpinViewModel::refreshIdleScopePreview() {
  if (isBusy() || has_run_trace_ || scope_frozen_) return;
  rebuildIdleScopePreview(true);
}

void GuideSpinViewModel::updateWavePlot(bool running) {
  const auto& render_history =
      scope_frozen_ ? d_->frozen_scope_history : d_->scope_history;
  const bool render_running = running && !scope_frozen_;
  const bool imp = isImpedanceView();
  const double spd_scale = imp ? kTwoPi : 1.0;
  const double pos_scale = imp ? kTwoPi : 1.0;
  const QString spd_unit = imp ? u"rad/s"_s : u"rev/s"_s;
  const QString pos_unit = imp ? u"rad"_s : u"rev"_s;
  const bool curve_bar_visible = showsCurveMetricsBar();
  const bool show_err = curve_bar_visible && show_error_track_;
  const bool err_vel = (isBusy() || has_run_trace_)
                           ? run_outer_cmd_vel_
                           : (outer_cmd_ == guide::SpinOuterCmd::Velocity);
  const double win_span = scope_window_sec_;
  const double end_s = render_history.isEmpty()
                           ? win_span
                           : std::max(win_span, render_history.last().t);
  const double start_s = std::max(0.0, end_s - win_span);
  int first_index = 0;
  if (render_running) {
    first_index = render_history.lowerBoundTime(
        scope_plot_.liveDataStart(start_s, end_s));
    if (first_index > 0) --first_index;
  }
  auto win = render_history.window(first_index, render_history.size());
  const auto make_channel =
      [&](const QString& name, const QString& unit, int sig, double scale,
          int color_idx, bool reference, const QString& track_group = {}) {
        WavePlotChannel ch;
        ch.name = name;
        ch.unit = unit;
        ch.colorIndex = color_idx;
        ch.reference = reference;
        ch.trackGroup = track_group;
        if (!reference || show_ref_traces_) {
          ch.liveSeries = std::make_shared<SpinLiveSeries>(win, sig, scale);
          if (render_running) {
            ch.liveBounds = render_history.fullBounds(sig, scale);
          }
        }
        return ch;
      };
  QVector<WavePlotChannel> channels{
      make_channel(u"电流 Iq"_s, u"A"_s, SigIq, 1.0, 4, false),
      make_channel(u"电流参考"_s, u"A"_s, SigIqRef, 1.0, 4, true),
      make_channel(u"实测转速"_s, spd_unit, SigSpd, spd_scale, 3, false),
      make_channel(u"目标转速"_s, spd_unit, SigSpdRef, spd_scale, 3, true),
      make_channel(u"实测位置"_s, pos_unit, SigPos, pos_scale, 6, false),
      make_channel(u"参考位置"_s, pos_unit, SigPosRef, pos_scale, 6, true),
  };
  if (show_err) {
    channels.append(make_channel(
        err_vel ? u"速度误差"_s : u"位置误差"_s, err_vel ? spd_unit : pos_unit,
        err_vel ? SigSpdErr : SigPosErr, 1.0, 5, false, u"error"_s));
  }
  if (show_err_legend_ != show_err) {
    show_err_legend_ = show_err;
    emit stateChanged();
  }
  refreshScopeOverlays(false);
  constexpr qint64 kLiveMetricsIntervalMs = 100;
  if (!running || !curve_metrics_timer_.isValid() ||
      curve_metrics_timer_.elapsed() >= kLiveMetricsIntervalMs) {
    refreshCurveMetrics();
    curve_metrics_timer_.start();
  }
  scope_plot_.setLiveWindow(std::move(channels), start_s, end_s,
                            render_running);
  const bool next_offline_hint = !conn_available_ && !has_run_trace_ &&
                                 !scope_frozen_ && d_->scope_history.isEmpty();
  if (show_offline_hint_ != next_offline_hint) {
    show_offline_hint_ = next_offline_hint;
    emit stateChanged();
  }
}

void GuideSpinViewModel::refreshScopeOverlays(bool replot) {
  const auto& render_history =
      scope_frozen_ ? d_->frozen_scope_history : d_->scope_history;
  const std::optional<ScopePoint> latest =
      render_history.isEmpty()
          ? std::nullopt
          : std::optional<ScopePoint>(render_history.last());
  const bool valid = (conn_available_ || scope_frozen_) && latest.has_value();
  const bool imp = isImpedanceView();
  const QString iq_readout = valid && std::isfinite(latest->iq)
                                 ? u"%1 A"_s.arg(latest->iq, 0, 'f', 2)
                                 : u"--"_s;
  const QString spd_readout =
      valid && std::isfinite(latest->spd)
          ? (imp ? u"%1 rad/s"_s.arg(latest->spd * kTwoPi, 0, 'f', 2)
                 : u"%1 rev/s"_s.arg(latest->spd, 0, 'f', 1))
          : u"--"_s;
  const QString pos_readout =
      valid && std::isfinite(latest->pos)
          ? (imp ? u"%1 rad"_s.arg(latest->pos * kTwoPi, 0, 'f', 3)
                 : u"%1 rev"_s.arg(latest->pos, 0, 'f', 2))
          : u"--"_s;
  QVector<WavePlotTrackOverlay> overlays{
      {u"电流 Iq / 参考 (A)"_s, iq_readout, 4},
      {imp ? u"转速 (rad/s)"_s : u"转速 (rev/s)"_s, spd_readout, 3},
      {imp ? u"位置 (rad)"_s : u"位置 (rev)"_s, pos_readout, 6},
  };
  if (showsCurveMetricsBar() && show_error_track_) {
    const bool err_vel = (isBusy() || has_run_trace_)
                             ? run_outer_cmd_vel_
                             : (outer_cmd_ == guide::SpinOuterCmd::Velocity);
    double err_val = std::numeric_limits<double>::quiet_NaN();
    if (valid) {
      const double v = err_vel ? latest->spd : latest->pos;
      const double r = err_vel ? latest->spd_ref : latest->pos_ref;
      if (std::isfinite(v) && std::isfinite(r)) err_val = v - r;
    }
    const QString err_readout =
        std::isfinite(err_val)
            ? (err_vel ? u"%1 rev/s"_s.arg(FormatSigned(err_val, 2))
                       : u"%1 rev"_s.arg(FormatSigned(err_val, 3)))
            : u"--"_s;
    overlays.append({err_vel ? u"速度误差 (rev/s)"_s : u"位置误差 (rev)"_s,
                     err_readout, 5});
  }
  scope_plot_.setTrackOverlays(overlays, replot);
}

void GuideSpinViewModel::ingestTelemetrySample(
    const guide::SpinTelemetry& sample, bool& fault_changed) {
  const double qnan = std::numeric_limits<double>::quiet_NaN();
  const double iq_ref_curve =
      mode_ == guide::SpinMode::OpenLoop ? qnan : sample.iqRefA;
  const double spd_plot = sample.encoderValid ? sample.speedRps : qnan;
  const double spd_ref_plot = sample.encoderValid ? sample.speedRefRps : qnan;
  const double pos_plot = sample.encoderValid ? sample.posTurns : qnan;
  const double pos_ref_plot = sample.encoderValid ? sample.posRefTurns : qnan;
  appendScopePoint(sample.timeSec, sample.iqA, iq_ref_curve, spd_plot,
                   spd_ref_plot, pos_plot, pos_ref_plot,
                   sample.currentLimited || sample.voltageLimited);
  if (sample.sampleRateHz > 0) {
    active_sample_rate_hz_ = sample.sampleRateHz;
    active_uart_stream_ = sample.uartStream || !sample.isImpedance;
  }
  const bool was_faulted = statusFaulted();
  latest_telemetry_ = sample;
  has_latest_telemetry_ = true;
  telemetry_faulted_ = sample.axisState == u"fault"_s || sample.fault != 0 ||
                       sample.boardFault != 0;
  if (was_faulted != statusFaulted()) fault_changed = true;
}

void GuideSpinViewModel::flushTelemetryUi() {
  redraw_timer_->stop();
  pending_redraw_ = false;
  updateWavePlot(isBusy());
  if (has_latest_telemetry_) {
    updateTelemetryWidgets(latest_telemetry_);
  }
  refreshScopeSampleText();
  emit telemetryChanged();
}

void GuideSpinViewModel::updateTelemetryWidgets(
    const guide::SpinTelemetry& sample) {
  const bool imp = isImpedanceView();
  kpi_vals_[0] = u"%1 A"_s.arg(FormatSigned(sample.iqA, 2));
  kpi_subs_[0] = mode_ == guide::SpinMode::OpenLoop
                     ? u"Vq %1 V"_s.arg(FormatSigned(sample.vqV, 2))
                     : u"参考 %1 A"_s.arg(FormatSigned(sample.iqRefA, 2));

  if (!sample.encoderValid) {
    kpi_vals_[1] = u"无编码器"_s;
    kpi_subs_[1] = u"无反馈"_s;
    kpi_vals_[2] = u"无编码器"_s;
    kpi_subs_[2] = u"无反馈"_s;
  } else if (imp) {
    kpi_vals_[1] = u"%1 rad/s"_s.arg(FormatSigned(sample.speedRps * kTwoPi, 2));
    kpi_subs_[1] =
        std::isfinite(sample.speedRefRps)
            ? u"参考 %1 rad/s"_s.arg(
                  FormatSigned(sample.speedRefRps * kTwoPi, 2))
            : u"%1 RPM"_s.arg(int(std::lround(sample.speedRps * 60.0)));
    kpi_vals_[2] = u"%1 rad"_s.arg(FormatSigned(sample.posTurns * kTwoPi, 3));
    kpi_subs_[2] =
        std::isfinite(sample.posRefTurns)
            ? u"参考 %1 rad"_s.arg(FormatSigned(sample.posRefTurns * kTwoPi, 3))
            : u"机械参考"_s;
  } else {
    kpi_vals_[1] = u"%1 rev/s"_s.arg(FormatSigned(sample.speedRps, 1));
    kpi_subs_[1] = u"%1 RPM"_s.arg(int(std::lround(sample.speedRps * 60.0)));
    kpi_vals_[2] = u"%1 rev"_s.arg(FormatSigned(sample.posTurns, 2));
    kpi_subs_[2] =
        run_was_curve_
            ? (std::isfinite(sample.posRefTurns)
                   ? u"参考 %1 rev"_s.arg(FormatSigned(sample.posRefTurns, 2))
                   : u"多圈累计"_s)
            : (std::isfinite(sample.posGoalTurns) &&
                       mode_ == guide::SpinMode::Outer &&
                       outer_cmd_ == guide::SpinOuterCmd::Position
                   ? u"目标 %1 rev"_s.arg(FormatSigned(sample.posGoalTurns, 2))
                   : u"多圈累计"_s);
  }

  kpi_subs_[3] =
      phase_ == guide::SpinPhase::Running
          ? ((imp || duration_mode_ == guide::SpinDurationMode::Continuous)
                 ? (imp ? u"%1 s · 续期 %2"_s.arg(sample.elapsedSec, 0, 'f', 1)
                              .arg(sample.heartbeatCount)
                        : u"%1 s · 心跳 %2"_s.arg(sample.elapsedSec, 0, 'f', 1)
                              .arg(sample.heartbeatCount))
                 : u"%1 / %2 s"_s.arg(sample.elapsedSec, 0, 'f', 1)
                       .arg(duration_sec_, 0, 'f', 1))
          : (phase_ == guide::SpinPhase::Stopping ? u"降流关桥中"_s
                                                  : u"待机"_s);

  const double trip = std::max(0.5, appliedValue(u"trip_current_a"_s, 3.0));
  const double lim = std::max(0.2, appliedValue(u"current_limit_a"_s, 2.0));
  const double abs_iq = std::abs(sample.iqA);
  iq_meter_ratio_ = std::clamp(abs_iq / trip, 0.0, 1.0);
  iq_meter_text_ = u"%1 / %2 A"_s.arg(abs_iq, 0, 'f', 2).arg(lim, 0, 'f', 1);
  iq_meter_level_ = abs_iq >= trip        ? u"over"_s
                    : abs_iq > lim * 0.85 ? u"warn"_s
                                          : u"ok"_s;

  if (mode_ == guide::SpinMode::Outer) {
    const double t_lim =
        std::max(0.05, appliedValue(u"torque_limit_nm"_s, 0.6));
    aux_meter_label_ = u"力矩占比"_s;
    aux_meter_ratio_ = std::clamp(sample.torqueNm / t_lim, 0.0, 1.0);
    aux_meter_text_ =
        u"%1 / %2 N·m"_s.arg(sample.torqueNm, 0, 'f', 2).arg(t_lim, 0, 'f', 2);
    aux_meter_level_ = aux_meter_ratio_ >= 0.98  ? u"over"_s
                       : aux_meter_ratio_ >= 0.8 ? u"warn"_s
                                                 : u"ok"_s;
  } else {
    const double vbus = std::max(6.0, sample.busVoltageV);
    const double abs_vq = std::abs(sample.vqV);
    const double ratio = std::clamp(abs_vq / vbus, 0.0, 1.0);
    aux_meter_label_ = u"调制深度"_s;
    aux_meter_ratio_ = ratio;
    aux_meter_text_ = u"%1% · %2 V"_s.arg(int(std::lround(ratio * 100.0)))
                          .arg(abs_vq, 0, 'f', 1);
    aux_meter_level_ = ratio >= 0.9 ? u"warn"_s : u"ok"_s;
  }

  run_progress_ratio_ =
      phase_ == guide::SpinPhase::Running && !imp &&
              duration_mode_ == guide::SpinDurationMode::Timed
          ? std::clamp(sample.elapsedSec / std::max(0.5, duration_sec_), 0.0,
                       1.0)
          : 0.0;

  if (imp) {
    const int timeout_ms = std::max(
        50, int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
    if (phase_ == guide::SpinPhase::Running && sample.isImpedance) {
      imp_watchdog_text_ =
          u"余量 %1ms"_s.arg(sample.impedance.watchdogRemainMs);
      progress_text_ =
          u"运行中 · %1 Hz 续期 · 看门狗余量 %2 ms"_s.arg(imp_renew_hz_)
              .arg(sample.impedance.watchdogRemainMs);
    } else {
      imp_watchdog_text_ = u"超时 %1ms"_s.arg(timeout_ms);
    }
    updateImpFeedbackBar(currentImpedanceValidation());
  }

  axis_meta_text_ = u"状态 %1"_s.arg(sample.axisState);
  bus_id_meta_text_ =
      u"母线/Id %1 V · Id %2 A"_s.arg(sample.busVoltageV, 0, 'f', 1)
          .arg(FormatSigned(sample.idA, 2));
  refreshProtection();
  link_meta_text_ = u"链路 %1 · %2"_s.arg(
      link_text_, sample.encoderValid ? u"编码有效"_s : u"无编码"_s);
}

void GuideSpinViewModel::refreshTargetBounds() {
  const double vbus = std::max(6.0, appliedValue(u"bus_voltage_v"_s, 12.4));
  const double min_duty =
      std::clamp(appliedValue(u"min_duty"_s, 0.15), 0.0001, 0.49);
  ol_voltage_max_ =
      std::max(0.5, (1.0 - 2.0 * min_duty) * vbus / std::sqrt(3.0));
  ol_voltage_ = std::clamp(ol_voltage_, 0.0, ol_voltage_max_);

  iq_limit_max_ = std::max(0.2, appliedValue(u"current_limit_a"_s, 2.0));
  iq_target_ = std::clamp(iq_target_, -iq_limit_max_, iq_limit_max_);
  iq_min_label_ = u"-%1 A"_s.arg(iq_limit_max_, 0, 'f', 1);
  iq_max_label_ = u"+%1 A"_s.arg(iq_limit_max_, 0, 'f', 1);

  const int pp = activePolePairs();
  if (ol_unit_ == SpeedUnit::Rpm) {
    ol_speed_min_ = 30.0;
    ol_speed_max_ = 3000.0;
    ol_speed_step_ = 30.0;
    ol_speed_unit_text_ = u"RPM"_s;
  } else if (ol_unit_ == SpeedUnit::Hz) {
    ol_speed_min_ = 1.0;
    ol_speed_max_ = 50.0 * pp;
    ol_speed_step_ = 1.0;
    ol_speed_unit_text_ = u"eHz"_s;
  } else {
    ol_speed_min_ = 0.5;
    ol_speed_max_ = 50.0;
    ol_speed_step_ = 0.5;
    ol_speed_unit_text_ = u"rev/s"_s;
  }
  ol_speed_display_ = std::clamp(speedToUnit(ol_speed_rps_, ol_unit_),
                                 ol_speed_min_, ol_speed_max_);
  ol_speed_rps_ = speedRpsFromUnit(ol_speed_display_, ol_unit_);

  const double max_spd = appliedValue(u"velocity_limit_turns_s"_s, 20.0);
  const double min_spd = deviceCascade() ? 0.0 : std::min(0.2, max_spd);
  if (vel_unit_ == SpeedUnit::Rpm) {
    vel_speed_min_ = min_spd * 60.0;
    vel_speed_max_ = max_spd * 60.0;
    vel_speed_step_ = 30.0;
    vel_unit_text_ = u"RPM"_s;
  } else {
    vel_speed_min_ = min_spd;
    vel_speed_max_ = max_spd;
    vel_speed_step_ = 0.5;
    vel_unit_text_ = u"rev/s"_s;
  }
  vel_speed_display_ = std::clamp(speedToUnit(vel_speed_rps_, vel_unit_),
                                  vel_speed_min_, vel_speed_max_);
  vel_speed_rps_ = speedRpsFromUnit(vel_speed_display_, vel_unit_);

  emit targetSpinsChanged();
  emit targetSlidersChanged();
}

void GuideSpinViewModel::refreshProtection() {
  protect_meta_text_ = !conn_available_ || statusUnknown() ? u"保护 未知"_s
                       : statusFaulted()                   ? u"保护 故障"_s
                       : device::hasConfirmedProtection(status_reply_)
                           ? u"保护 正常"_s
                           : u"保护 未知"_s;
}

void GuideSpinViewModel::refreshParamBadges() {
  const QStringList active_keys = activeParamKeys();
  const bool has_dirty = !dirtyValues(active_keys).isEmpty();
  const bool inline_write = inlineWriteFeedback(active_keys);
  params_sync_text_ =
      parameterReadbackLabel(active_keys, has_dirty, inline_write);
  params_sync_attention_ = has_dirty || (inline_write && !write_confirmed_ &&
                                         !write_message_.isEmpty());
  params_sync_tooltip_ = inline_write ? write_message_ : QString{};

  QStringList bench_keys;
  for (const auto& s : kBenchSpecs) bench_keys << QString::fromLatin1(s.key);
  const bool bench_dirty = !dirtyValues(bench_keys).isEmpty();
  dialog_sync_text_ =
      parameterReadbackLabel(bench_keys, bench_dirty, write_from_bench_);
  dialog_sync_attention_ =
      bench_dirty ||
      (write_from_bench_ && !write_confirmed_ && !write_message_.isEmpty());
  dialog_sync_tooltip_ = write_from_bench_ ? write_message_ : QString{};
  const QString bench_error =
      write_from_bench_ && !write_confirmed_ ? write_message_ : QString{};
  dialog_note_text_ =
      bench_error.isEmpty()
          ? u"停机状态下可写入 RAM 调参；停机斜坡与看门狗为固件保护项。"_s
          : bench_error;

  if (!inline_write && !write_confirmed_ && !write_message_.isEmpty() &&
      progress_text_ == write_message_) {
    progress_text_.clear();
  }

  const bool editable = canEditRam();
  const bool any_dirty = has_dirty || bench_dirty;
  can_apply_bench_ = editable && bench_dirty;
  can_apply_params_ = editable && has_dirty;
  can_save_flash_ = editable && !any_dirty;
  save_flash_tooltip_ =
      any_dirty ? u"存在待写入 RAM 的修改，请先写入 RAM 后再保存到 Flash。"_s
                : u"将当前设备 RAM 的全部配置和补偿表保存到 Flash。"_s;

  const double vbus = appliedValue(u"bus_voltage_v"_s, 12.4);
  const double ilim = appliedValue(u"current_limit_a"_s, 2.0);
  const double itrip = appliedValue(u"trip_current_a"_s, 3.0);
  const double kt = appliedValue(u"torque_constant_nm_per_a"_s, 0.12);
  const QString suffix = bench_dirty ? u"（待写入）"_s : QString{};
  if (mode_ == guide::SpinMode::Current) {
    bench_summary_text_ =
        u"台架 %1 V · 跳闸 %2 A · %3 pp%4"_s.arg(vbus, 0, 'f', 1)
            .arg(itrip, 0, 'f', 1)
            .arg(activePolePairs())
            .arg(suffix);
  } else {
    bench_summary_text_ =
        u"台架 %1 V · 限流 %2 A · 跳闸 %3 A · %4 pp · Kt %5 N·m/A%6"_s
            .arg(vbus, 0, 'f', 1)
            .arg(ilim, 0, 'f', 1)
            .arg(itrip, 0, 'f', 1)
            .arg(activePolePairs())
            .arg(QString::number(kt, 'g', 4))
            .arg(suffix);
  }
  limit_meta_text_ = u"%1 A 限流 / %2 A 跳闸"_s.arg(
      QString::number(ilim, 'g', 4), QString::number(itrip, 'g', 4));
  readonly_ramp_text_ =
      u"%1 A/s"_s.arg(appliedValue(u"stop_ramp_a_s"_s, 1.0), 0, 'f', 1);
  readonly_watchdog_text_ = u"%1 ms"_s.arg(
      int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
}

void GuideSpinViewModel::refreshBanner(
    const guide::ImpedanceValidation* pre_imp) {
  blocker_action_id_.clear();
  QString tone = u"info"_s;
  QString msg;
  QString act_label;

  if (unknown_out_) {
    tone = u"danger"_s;
    msg = u"历史输出状态未知：请独立断电并在状态核对后人工恢复。"_s;
  } else if (!conn_available_) {
    tone = u"warning"_s;
    msg = u"尚未连接设备：请在上方连接串口或 CAN，或切换到「模拟」"_s;
  } else if (phase_ == guide::SpinPhase::Uncertain) {
    tone = u"warning"_s;
    msg = phase_detail_.isEmpty()
              ? u"指令或停机确认超时，输出状态未知，请读取状态或急停。"_s
              : phase_detail_;
    blocker_action_id_ = u"reprobe"_s;
    act_label = u"读取状态"_s;
  } else if (statusFaulted()) {
    tone = u"danger"_s;
    msg = phase_detail_.isEmpty()
              ? u"设备故障锁存，排查异常后可点击清除故障。"_s
              : phase_detail_;
    blocker_action_id_ = u"clear-fault"_s;
    act_label = u"清除故障"_s;
  } else if (isRemoteActive()) {
    msg = u"检测到远端正在控制输出：当前仅可监视遥测或触发急停。"_s;
  } else if (ext_busy_ && !quiet_operation_) {
    tone = u"warning"_s;
    msg = u"其他调试任务正在占用连接，请等待当前流程结束。"_s;
  } else if (openLoopUnsupported()) {
    tone = u"warning"_s;
    msg =
        u"当前固件不支持开环模式（需要固件协议 fw≥5），请升级固件或切换闭环模式。"_s;
  } else if (impedanceUnsupported()) {
    tone = u"warning"_s;
    msg =
        u"当前固件不支持串口阻抗控制（需要固件协议 fw≥5），请升级固件或切换控制模式。"_s;
  } else if (curveUnsupported()) {
    tone = u"warning"_s;
    msg =
        u"当前固件不支持板载参考曲线（需要固件协议 fw≥5），请升级固件或切回恒定/往复。"_s;
  } else if (mode_ != guide::SpinMode::OpenLoop && closedLoopBlocked(pre_imp)) {
    tone = u"warning"_s;
    const QString action =
        isImpedanceView() ? u"impedance"_s
                          : (mode_ == guide::SpinMode::Current ? u"current"_s
                                                               : u"position"_s);
    const QJsonObject entry = readiness_reply_.value(action).toObject();
    const bool fw_has_ready = !entry.isEmpty() && entry.contains(u"ready"_s) &&
                              entry.value(u"ready"_s).isBool();
    const bool fw_blocked = fw_has_ready && !entry.value(u"ready"_s).toBool();
    const QString reason =
        fw_blocked ? entry.value(u"reason"_s).toString() : QString{};
    const bool can_try_open =
        reason == u"commutation"_s || reason == u"phase_resistance"_s ||
        reason == u"phase_inductance"_s || reason == u"encoder_sample"_s;
    const bool calib_missing =
        can_try_open || !encoderValid() ||
        (applied_params_.contains(u"commutation_calibrated"_s) &&
         applied_params_.value(u"commutation_calibrated"_s).toInt() == 0);

    if (calib_missing) {
      msg = reason.isEmpty()
                ? (!encoderValid()
                       ? u"无编码器反馈：请查看设备详情，核对编码器采样状态。"_s
                       : u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s)
                : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
      blocker_action_id_ = can_try_open ? u"switch-open"_s : u"details"_s;
      act_label = can_try_open ? u"切到开环"_s : u"查看详情"_s;
    } else if (isImpedanceView()) {
      if (fw_blocked && reason == u"position_reference"_s) {
        msg =
            u"未建立机械参考 · 阻抗启动前须在空闲关桥态设置机械参考（reference）。"_s;
        blocker_action_id_ = u"imp-set-ref"_s;
        act_label = u"当前位置设 0 rad"_s;
      } else if (fw_blocked && !IsImpParamReason(reason) &&
                 reason != u"ready"_s) {
        msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
        blocker_action_id_ = u"details"_s;
        act_label = u"查看详情"_s;
      } else {
        bool missing_kt = false;
        const QStringList missing =
            (fw_blocked || !fw_has_ready)
                ? collectImpedanceMissingParams(
                      IsImpParamReason(reason) ? reason : QString{}, missing_kt)
                : QStringList{};
        if (!missing.isEmpty()) {
          msg = u"未就绪：缺 %1 项 · 阻抗需配置 %2，与位置/速度增益无关。"_s
                    .arg(missing.size())
                    .arg(missing.join(u"、"_s));
          if (missing_kt) {
            blocker_action_id_ = u"open-bench"_s;
            act_label = u"台架参数…"_s;
          }
        } else {
          const auto imp_val =
              pre_imp ? *pre_imp : currentImpedanceValidation();
          if (!imp_val.ok) {
            tone = u"danger"_s;
            msg =
                u"设定预检未通过：%1（不发送本条指令，保持上一合法目标）"_s.arg(
                    imp_val.message);
          } else if (!reason.isEmpty()) {
            msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
            blocker_action_id_ = u"details"_s;
            act_label = u"查看详情"_s;
          }
        }
      }
    } else if (mode_ == guide::SpinMode::Outer && outerViewMismatch()) {
      const QString current_label = deviceCascade() ? u"串联"_s : u"单环"_s;
      const QString target_label =
          effectiveOuterView() == OuterView::Cascade ? u"串联"_s : u"单环"_s;
      msg = u"设备当前使用%1 · 切换会重配轴控制器，原有机械参考失效。"_s.arg(
          current_label);
      blocker_action_id_ = u"switch-controller"_s;
      act_label = u"切换到%1"_s.arg(target_label);
    } else if (mode_ == guide::SpinMode::Outer && fw_blocked &&
               !IsOuterParamReason(reason)) {
      msg = reason.isEmpty()
                ? u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s
                : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
      blocker_action_id_ = u"details"_s;
      act_label = u"查看详情"_s;
    } else if (mode_ == guide::SpinMode::Outer) {
      bool missing_kt = false;
      const QStringList missing =
          (fw_blocked || !fw_has_ready)
              ? collectOuterMissingParams(
                    deviceCascade(), outer_cmd_,
                    IsOuterParamReason(reason) ? reason : QString{}, missing_kt)
              : QStringList{};
      if (!missing.isEmpty()) {
        msg =
            u"未就绪：缺 %1 项 · 需配置 %2，再写入 RAM。"_s.arg(missing.size())
                .arg(missing.join(u"、"_s));
        if (missing_kt) {
          blocker_action_id_ = u"open-bench"_s;
          act_label = u"台架参数…"_s;
        }
      } else if (isCurveModeActive()) {
        const QString cb = curveBlockerReason();
        const auto curve_val = currentCurveValidation();
        if (cb == u"trajectory_velocity_turns_s"_s && curve_val.ok) {
          msg =
              u"未就绪：移动限速 · 串联位移的移动限速须大于 0，且低于超速保护阈值。"_s;
        } else if (!curve_val.ok && cb != curve_val.code) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(cb));
        } else if (!curve_val.ok) {
          tone = u"danger"_s;
          msg = u"设定预检未通过：%1"_s.arg(curve_val.message);
        } else if (!cb.isEmpty()) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(cb));
        } else if (!reason.isEmpty()) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
          blocker_action_id_ = u"details"_s;
          act_label = u"查看详情"_s;
        } else {
          msg = u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s;
          blocker_action_id_ = u"details"_s;
          act_label = u"查看详情"_s;
        }
      } else {
        const QString cb = cascadeBlocker(outer_cmd_);
        if (cb == u"trajectory_velocity_turns_s"_s) {
          msg =
              u"未就绪：移动限速 · 串联位移的移动限速须大于 0，且低于超速保护阈值。"_s;
        } else if (cb == u"velocity_target"_s) {
          msg =
              u"定速目标超出范围 · 串联定速的目标速度绝对值须低于超速保护阈值。"_s;
        } else if (!cb.isEmpty()) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(cb));
        } else if (!reason.isEmpty()) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
          blocker_action_id_ = u"details"_s;
          act_label = u"查看详情"_s;
        } else {
          msg = u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s;
          blocker_action_id_ = u"details"_s;
          act_label = u"查看详情"_s;
        }
      }
    } else {
      msg = reason.isEmpty()
                ? u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s
                : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
      blocker_action_id_ = u"details"_s;
      act_label = u"查看详情"_s;
    }
  } else if (phase_ == guide::SpinPhase::Stopping) {
    tone = u"info"_s;
    msg = phase_detail_.isEmpty() ? u"正在停机并确认关桥…"_s : phase_detail_;
  } else if (mode_ == guide::SpinMode::OpenLoop && !encoderValid()) {
    tone = u"info"_s;
    msg = u"无编码器反馈：开环电压矢量仍可正常运行，仅转速与位置波形留空。"_s;
  }

  banner_tone_ = tone;
  banner_text_ = msg;
  banner_action_label_ = act_label;
  banner_action_enabled_ =
      blocker_action_id_ != u"clear-fault"_s ||
      (!isBusy() && !ext_busy_ && !write_pending_ && !isRemoteActive() &&
       (is_simulation_ || device::hasConfirmedProtection(status_reply_)) &&
       !TruthFlag(status_reply_, u"pwm"_s) &&
       !TruthFlag(status_reply_, u"armed"_s));
}

void GuideSpinViewModel::refreshButtons(
    const guide::ImpedanceValidation* pre_imp) {
  refreshStartButtonState(pre_imp);
}

void GuideSpinViewModel::refreshStartButtonState(
    const guide::ImpedanceValidation* pre_imp) {
  const bool busy = isBusy();
  const bool locked = !conn_available_ || ext_busy_ || write_pending_ ||
                      unknown_out_ || isRemoteActive();
  const bool status_blocks_start =
      !is_simulation_ && (!device::hasConfirmedProtection(status_reply_) ||
                          TruthFlag(status_reply_, u"pwm"_s) ||
                          TruthFlag(status_reply_, u"armed"_s));
  const bool blocked = busy || locked || statusUnknown() || statusFaulted() ||
                       status_blocks_start || closedLoopBlocked(pre_imp) ||
                       openLoopUnsupported() || impedanceUnsupported() ||
                       curveUnsupported() || outerViewMismatch();
  can_start_ = !blocked && confirm_checked_;
  can_estop_ = conn_available_ || phase_ == guide::SpinPhase::Running ||
               phase_ == guide::SpinPhase::Stopping;
}

void GuideSpinViewModel::refreshImpedanceUi(
    const guide::ImpedanceValidation* pre_imp) {
  const auto val = pre_imp ? *pre_imp : currentImpedanceValidation();
  for (int i = 0; i < static_cast<int>(kImpFieldSpecs.size()); ++i) {
    const auto& spec = kImpFieldSpecs[i];
    const bool negative = !spec.signed_field && imp_values_[i] < 0.0;
    const bool field_err =
        !val.ok && val.field == QString::fromLatin1(spec.key);
    imp_invalid_[i] = negative || field_err;
    imp_badges_[i] =
        negative ? u"→负值"_s : (field_err ? u"→超限"_s : QString{});
  }
  if (val.ok) {
    imp_pred_torque_text_ =
        u"τ %1 N·m"_s.arg(FormatSigned(val.predictedTorqueNm, 3));
    imp_pred_iq_text_ = u"Iq_cmd %1 A"_s.arg(FormatSigned(val.predictedIqA, 2));
  } else {
    imp_pred_torque_text_ = u"设定超限"_s;
    imp_pred_iq_text_ = u"不下发 · 保持上值"_s;
  }
  imp_wire_proto_text_ = link_text_.startsWith(u"CAN"_s) ? u"CAN"_s : u"UART"_s;
  imp_wire_text_ = val.wireText;
  imp_wire_pill_text_ =
      val.ok ? (val.torqueClamped ? u"预检通过 · 已限幅"_s : u"合法可发"_s)
             : u"拦截 · 保留上值"_s;
  imp_wire_pill_tone_ =
      val.ok ? (val.torqueClamped ? u"warn"_s : u"ok"_s) : u"danger"_s;

  const int timeout_ms = std::max(
      50, int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
  if (phase_ == guide::SpinPhase::Running && has_latest_telemetry_ &&
      latest_telemetry_.isImpedance) {
    imp_watchdog_text_ =
        u"余量 %1ms"_s.arg(latest_telemetry_.impedance.watchdogRemainMs);
  } else {
    imp_watchdog_text_ = u"超时 %1ms"_s.arg(timeout_ms);
  }
  updateImpFeedbackBar(val);
}

void GuideSpinViewModel::updateImpFeedbackBar(
    const guide::ImpedanceValidation& val) {
  if (!isImpedanceView()) return;
  const bool has_live = has_latest_telemetry_ && latest_telemetry_.isImpedance;
  imp_fb_transport_ =
      is_simulation_
          ? u"演练 · 5 Hz 仿真"_s
          : (link_text_.startsWith(u"CAN"_s)
                 ? u"CAN ISO-TP · %1Hz"_s.arg(imp_renew_hz_)
                 : (active_uart_stream_ && active_sample_rate_hz_ > 0
                        ? u"921600 · stream %1Hz"_s.arg(active_sample_rate_hz_)
                        : u"921600 · %1Hz 问答"_s.arg(imp_renew_hz_)));

  const bool accepted =
      has_live ? latest_telemetry_.impedance.accepted : val.ok;
  const bool q_ok =
      has_live ? latest_telemetry_.impedance.qValid : encoderValid();
  const bool w_ok =
      has_live ? latest_telemetry_.impedance.omegaValid : encoderValid();
  const bool iq_ok = has_live ? latest_telemetry_.impedance.iqValid : true;

  imp_fb_accept_text_ = accepted ? u"ok=true"_s : u"ok=false 拒收"_s;
  imp_fb_accept_tone_ = accepted ? u"ok"_s : u"danger"_s;
  imp_fb_q_text_ = q_ok ? u"q 有效"_s : u"q 无效"_s;
  imp_fb_q_tone_ = q_ok ? u"ok"_s : u"warn"_s;
  imp_fb_w_text_ = w_ok ? u"ω 有效"_s : u"ω 无效"_s;
  imp_fb_w_tone_ = w_ok ? u"ok"_s : u"warn"_s;
  imp_fb_iq_text_ = iq_ok ? u"Iq 有效"_s : u"Iq 无效"_s;
  imp_fb_iq_tone_ = iq_ok ? u"ok"_s : u"warn"_s;

  const double kt =
      std::max(0.01, appliedValue(u"torque_constant_nm_per_a"_s, 0.12));
  const double cmd_tau = has_live ? latest_telemetry_.impedance.commandTorqueNm
                                  : (val.ok ? val.predictedTorqueNm : 0.0);
  const double meas_tau = has_live ? latest_telemetry_.iqA * kt : 0.0;
  imp_fb_torque_text_ = u"τ_cmd %1 · Kt·Iq %2 N·m"_s.arg(
      FormatSigned(cmd_tau, 3), FormatSigned(meas_tau, 3));
}

void GuideSpinViewModel::syncRefCurveUi(bool sync_metadata) {
  const auto kind = guide::curveKindFromExcitation(excitation_)
                        .value_or(guide::RefCurveKind::Sine);
  const bool is_vel = outer_cmd_ == guide::SpinOuterCmd::Velocity;
  const bool is_chirp = kind == guide::RefCurveKind::Chirp;
  int count = 0;
  if (sync_metadata) {
    if (is_chirp && is_vel) {
      ref_roles_ = {RefFieldRole::VelAmp, RefFieldRole::ChirpStart,
                    RefFieldRole::ChirpEnd, RefFieldRole::VelBias};
      count = 4;
    } else if (is_chirp) {
      ref_roles_ = {RefFieldRole::PosAmp, RefFieldRole::ChirpStart,
                    RefFieldRole::ChirpEnd, RefFieldRole::None};
      count = 3;
    } else if (is_vel) {
      ref_roles_ = {RefFieldRole::VelAmp, RefFieldRole::Freq,
                    RefFieldRole::VelBias, RefFieldRole::None};
      count = 3;
    } else {
      ref_roles_ = {RefFieldRole::PosAmp, RefFieldRole::Freq,
                    RefFieldRole::None, RefFieldRole::None};
      count = 2;
    }
  } else {
    for (auto role : ref_roles_) {
      if (role != RefFieldRole::None) ++count;
    }
  }

  const auto val =
      guide::validateRefCurve(kind, is_vel, applied_params_, deviceCascade(),
                              duration_sec_, ref_curve_);
  for (int i = 0; i < 4; ++i) {
    const QString rkey =
        QString::fromLatin1(Impl::RefFieldRoleKey(ref_roles_[i]));
    ref_invalid_[i] = ref_roles_[i] != RefFieldRole::None && !val.ok &&
                      !rkey.isEmpty() && val.field == rkey;
  }

  ref_summary_visible_ = count < 3;
  if (ref_summary_visible_) {
    ref_peak_vel_text_ = u"v_pk %1 rev/s"_s.arg(val.peakVel, 0, 'f', 2);
    ref_peak_acc_text_ = u"a_pk %1 rev/s²"_s.arg(val.peakAcc, 0, 'f', 1);
  }
  ref_wire_text_ = val.commandText;
  if (!ref_summary_visible_) {
    ref_wire_peaks_text_ = u"v_pk %1 · a_pk %2"_s.arg(val.peakVel, 0, 'f', 1)
                               .arg(val.peakAcc, 0, 'f', 0);
  }
  ref_wire_pill_text_ =
      !val.ok ? u"拦截 · 超限"_s
              : (!val.warning.isEmpty() ? u"留意加速度"_s : u"合法可发"_s);
  ref_wire_pill_tooltip_ = val.ok ? val.warning : val.message;
  ref_wire_pill_tone_ =
      !val.ok ? u"danger"_s : (!val.warning.isEmpty() ? u"warn"_s : u"ok"_s);

  const auto presets = guide::refCurvePresetsFor(kind, is_vel, ref_curve_);
  QVariantList next_ref_presets;
  for (int i = 0; i < presets.size() && i < 3; ++i) {
    next_ref_presets.append(QVariantMap{
        {u"objectName"_s, u"spinRefPreset-%1"_s.arg(i)},
        {u"id"_s, presets[i].id},
        {u"label"_s, presets[i].label},
        {u"tooltip"_s, presets[i].tooltip},
        {u"active"_s, sync_metadata && presets[i].id == ref_preset_id_},
    });
  }
  if (next_ref_presets != ref_preset_list_) {
    ref_preset_list_ = std::move(next_ref_presets);
    emit refPresetsChanged();
  }
}

void GuideSpinViewModel::refreshCurveMetrics() {
  const bool show_bar = showsCurveMetricsBar();
  if (!show_bar) return;

  const bool use_run = isBusy() || has_run_trace_;
  const auto kind = use_run ? run_curve_kind_
                            : guide::curveKindFromExcitation(excitation_)
                                  .value_or(guide::RefCurveKind::Sine);
  const bool is_vel = use_run ? run_outer_cmd_vel_
                              : (outer_cmd_ == guide::SpinOuterCmd::Velocity);
  const double freq_hz = use_run ? run_curve_freq_hz_ : ref_curve_.freqHz;
  const QString type_name = kind == guide::RefCurveKind::Triangle ? u"三角"_s
                            : kind == guide::RefCurveKind::Chirp  ? u"扫频"_s
                                                                  : u"正弦"_s;
  const bool ff_on = use_run ? run_curve_feedforward_ : ref_curve_.feedforward;
  ref_tag_text_ =
      u"%1 · %2"_s.arg(type_name, ff_on ? u"前馈开"_s : u"纯反馈"_s);

  guide::RefCurveMetrics m;
  const auto& active_hist =
      scope_frozen_ ? d_->frozen_scope_history : d_->scope_history;
  if (use_run && !active_hist.isEmpty()) {
    const double win_span = scope_window_sec_;
    const double end_s = std::max(win_span, active_hist.last().t);
    const double start_s = std::max(0.0, end_s - win_span);
    const double sample_floor = std::max(start_s, run_metrics_start_sec_);
    constexpr double kFfToggleSettleSec = 0.25;
    const double steady_floor =
        run_metrics_start_sec_ > 0.0
            ? (run_metrics_start_sec_ + kFfToggleSettleSec)
            : ref_curve_.rampSec;
    const int first_sample = active_hist.lowerBoundTime(sample_floor - 1e-9);
    QVector<guide::RefCurveSample> samples;
    samples.reserve(std::max(0, active_hist.size() - first_sample));
    for (int i = first_sample; i < active_hist.size(); ++i) {
      const auto pt = active_hist.at(i);
      if (pt.t < sample_floor - 1e-9) continue;
      samples.push_back({pt.t, is_vel ? pt.spd : pt.pos,
                         is_vel ? pt.spd_ref : pt.pos_ref, pt.limited});
    }
    m = guide::computeRefCurveMetrics(samples, kind, freq_hz, steady_floor);
  }

  const QString unit = is_vel ? u"rev/s"_s : u"rev"_s;
  const int digits = is_vel ? 2 : 3;
  if (m.hasData) {
    ref_peak_text_ = u"Peak ±%1 %2"_s.arg(m.peakErr, 0, 'f', digits).arg(unit);
    ref_rms_text_ = u"RMS %1 %2"_s.arg(m.rmsErr, 0, 'f', digits).arg(unit);
    ref_sat_visible_ = m.saturated;
  } else {
    ref_peak_text_ = u"Peak --"_s;
    ref_rms_text_ = u"RMS --"_s;
    ref_sat_visible_ = false;
  }

  ref_is_sine_ = kind == guide::RefCurveKind::Sine;
  if (ref_is_sine_) {
    ref_lag_text_ =
        m.hasHarmonic && m.phaseLagDeg.has_value() && m.phaseLagMs.has_value()
            ? u"滞后 %1%2° (%3 ms)"_s
                  .arg(*m.phaseLagDeg >= 0 ? u"+"_s : QString{})
                  .arg(*m.phaseLagDeg, 0, 'f', 1)
                  .arg(*m.phaseLagMs, 0, 'f', 0)
            : u"滞后 --"_s;
    ref_amp_text_ = m.hasHarmonic && m.ampRatioPct.has_value()
                        ? u"幅比 %1%"_s.arg(*m.ampRatioPct, 0, 'f', 1)
                        : u"幅比 --"_s;
  }
}

void GuideSpinViewModel::refreshOpenLoopTargetLabels() {
  const int pp = activePolePairs();
  const double sr = ol_dir_ * ol_speed_rps_;
  ol_equiv_text_ =
      u"= %1 rev/s · %2 RPM · %3 eHz（%4 pp）"_s.arg(FormatSigned(sr, 1))
          .arg(int(std::lround(sr * 60.0)))
          .arg(FormatSigned(sr * pp, 1))
          .arg(pp);
}

void GuideSpinViewModel::refreshVelocityTargetLabels() {
  vel_equiv_text_ =
      u"= %1 rev/s · %2 RPM（超速保护阈值 %3 rev/s）"_s
          .arg(FormatSigned(vel_dir_ * vel_speed_rps_, 1))
          .arg(int(std::lround(vel_dir_ * vel_speed_rps_ * 60.0)))
          .arg(appliedValue(u"velocity_limit_turns_s"_s, 20.0), 0, 'f', 1);
}

void GuideSpinViewModel::refreshOperationalUi(
    const guide::ImpedanceValidation* pre_imp) {
  refreshBanner(pre_imp);
  refreshProtection();
  refreshParamBadges();
  refreshButtons(pre_imp);
  syncPresetLists();
}

void GuideSpinViewModel::refreshScopeSampleText() {
  const int win_sec = int(std::lround(scope_window_sec_));
  if (is_simulation_) {
    scope_sample_text_ = u"%1 s · 5 Hz 演练状态"_s.arg(win_sec);
  } else if (active_sample_rate_hz_ > 0) {
    scope_sample_text_ = active_uart_stream_
                             ? u"%1 s · %2 Hz 串口推流"_s.arg(win_sec).arg(
                                   active_sample_rate_hz_)
                             : u"%1 s · %2 Hz 阻抗问答"_s.arg(win_sec).arg(
                                   active_sample_rate_hz_);
  } else if (conn_available_ && canEditStreamRate()) {
    scope_sample_text_ =
        u"%1 s · %2 Hz 串口推流"_s.arg(win_sec).arg(stream_rate_hz_);
  } else {
    scope_sample_text_ = u"%1 s · 5 Hz 状态抽样"_s.arg(win_sec);
  }
}

void GuideSpinViewModel::refreshIdleStatus() {
  const bool imp = isImpedanceView();
  const auto imp_draft = impTargetDraft();
  const QString dur_sub =
      imp ? u"连续 %1 Hz 续期"_s.arg(imp_renew_hz_)
          : (duration_mode_ == guide::SpinDurationMode::Timed
                 ? u"%1 s 定时"_s.arg(QString::number(duration_sec_, 'g', 4))
                 : u"连续运行"_s);
  const QString iq_ref_sub =
      mode_ == guide::SpinMode::OpenLoop
          ? u"Vq %1 V"_s.arg(FormatSigned(ol_voltage_, 2))
      : mode_ == guide::SpinMode::Current
          ? u"参考 %1 A"_s.arg(FormatSigned(iq_target_, 2))
          : u"外环参考 0.00 A"_s;
  const QString pos_sub =
      imp ? u"参考 %1 rad"_s.arg(FormatSigned(imp_draft.qRefRad, 3))
          : (mode_ == guide::SpinMode::Outer &&
                     outer_cmd_ == guide::SpinOuterCmd::Position
                 ? u"目标 %1 rev"_s.arg(FormatSigned(pos_move_, 2))
                 : (conn_available_ ? u"多圈累计"_s : u"待机"_s));

  if (!conn_available_) {
    kpi_vals_ = {{u"--"_s, u"--"_s, u"--"_s, u"未连接"_s}};
    kpi_subs_ = {{iq_ref_sub, u"待机"_s, u"待机"_s, dur_sub}};
    axis_meta_text_ = u"状态 未连接"_s;
    bus_id_meta_text_ = u"母线/Id --"_s;
    link_meta_text_ = u"链路 %1 · 未连接"_s.arg(link_text_);
  } else {
    kpi_vals_[0] = u"0.00 A"_s;
    kpi_subs_[0] = iq_ref_sub;
    if (imp) {
      kpi_vals_[1] = encoderValid() ? u"0.00 rad/s"_s : u"无编码器"_s;
      kpi_subs_[1] =
          encoderValid()
              ? u"参考 %1 rad/s"_s.arg(FormatSigned(imp_draft.omegaRefRadS, 2))
              : u"无反馈"_s;
      kpi_vals_[2] = encoderValid() ? u"0.000 rad"_s : u"无编码器"_s;
      kpi_subs_[2] = encoderValid() ? pos_sub : u"无反馈"_s;
    } else {
      kpi_vals_[1] = encoderValid() ? u"0.0 rev/s"_s : u"无编码器"_s;
      kpi_subs_[1] = encoderValid() ? u"0 RPM"_s : u"无反馈"_s;
      kpi_vals_[2] = encoderValid() ? u"0.00 rev"_s : u"无编码器"_s;
      kpi_subs_[2] = encoderValid() ? pos_sub : u"无反馈"_s;
    }
    kpi_vals_[3] = phase_ == guide::SpinPhase::Fault       ? u"故障锁存"_s
                   : phase_ == guide::SpinPhase::Uncertain ? u"状态未知"_s
                                                           : u"待机"_s;
    kpi_subs_[3] = dur_sub;
    const QString st = status_reply_.value(u"state"_s).toString();
    const QString bridge = status_reply_.value(u"pwm_enabled"_s).toInt() != 0
                               ? u"已使能"_s
                               : u"已关桥"_s;
    axis_meta_text_ = u"状态 %1 · %2"_s.arg(
        st.isEmpty() || st == u"idle"_s ? u"待机"_s : st, bridge);
    const double vbus = appliedValue(u"bus_voltage_v"_s, 12.4);
    bus_id_meta_text_ = u"母线/Id %1 V · Id 0.00 A"_s.arg(vbus, 0, 'f', 1);
    link_meta_text_ = u"链路 %1 · %2"_s.arg(
        link_text_, encoderValid() ? u"编码有效"_s : u"无编码"_s);
  }
  if (!isBusy() && phase_ == guide::SpinPhase::Idle) {
    if (!write_confirmed_ && !write_message_.isEmpty() &&
        inlineWriteFeedback(activeParamKeys())) {
      progress_text_ = write_message_;
      return;
    }
    if (imp) {
      const int timeout_ms = std::max(
          50, int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
      progress_text_ =
          u"待机 · 连续续期 %1 Hz（看门狗 %2 ms）"_s.arg(imp_renew_hz_)
              .arg(timeout_ms);
    } else {
      progress_text_ = duration_mode_ == guide::SpinDurationMode::Timed
                           ? u"待机 · 定时 %1 s"_s.arg(
                                 QString::number(duration_sec_, 'g', 4))
                           : u"待机 · 连续运行"_s;
    }
  }
}

void GuideSpinViewModel::refreshAll(bool refresh_overlays) {
  const bool imp = isImpedanceView();
  params_title_ = mode_ == guide::SpinMode::OpenLoop           ? u"台架参数"_s
                  : mode_ == guide::SpinMode::Current          ? u"电流环参数"_s
                  : imp                                        ? u"阻抗边界"_s
                  : effectiveOuterView() == OuterView::Cascade ? u"串联参数"_s
                                                               : u"单环参数"_s;

  refreshImpedanceUi();
  syncRefCurveUi();
  if (refresh_overlays) refreshCurveMetrics();
  refreshOpenLoopTargetLabels();
  refreshVelocityTargetLabels();
  refreshOperationalUi();

  QString title = !conn_available_ ? (has_run_trace_ ? u"连接断开 · 保留记录"_s
                                                     : u"未连接"_s)
                  : unknown_out_ || phase_ == guide::SpinPhase::Uncertain
                      ? u"输出未知 · 保留记录"_s
                  : isBusy()       ? u"运行记录"_s
                  : has_run_trace_ ? u"上次运行"_s
                                   : u"待机预览"_s;
  if (scope_frozen_) title += u" · 已定格"_s;
  scope_title_ = title;
  run_progress_visible_ =
      !imp && duration_mode_ == guide::SpinDurationMode::Timed;
  refreshScopeSampleText();
  if (!isBusy() && !has_run_trace_) refreshIdleStatus();
  if (refresh_overlays) refreshScopeOverlays();
  show_offline_hint_ = !conn_available_ && !has_run_trace_ && !scope_frozen_ &&
                       d_->scope_history.isEmpty();

  emit stateChanged();
  emit telemetryChanged();
}
