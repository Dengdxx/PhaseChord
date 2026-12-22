/** @file guide_spin_view_model_impl.hpp
 *  @brief GuideSpinViewModel 内部共享常量、参数表、分块示波缓存与 Impl 定义。
 */

#pragma once

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

#include "device/status_readback.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"
#include "wave/wave_series.hpp"

namespace guide::spin_vm_detail {

using namespace Qt::StringLiterals;

inline constexpr int kMaxScopeSamples = 16000;
inline constexpr double kWindowSpanSec = 30.0;
inline constexpr int kUiRedrawIntervalMs = 33;
inline constexpr int kScopeRedrawIntervalMs = 15;
inline constexpr double kTwoPi = 2.0 * 3.14159265358979323846;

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

inline constexpr std::array<ParamFieldSpec, 5> kBenchSpecs{{
    {"bus_voltage_v", u"母线电压", u"V", 6.0, 60.0, 0.1, 4, 12.4},
    {"current_limit_a", u"运行限流", u"A", 0.2, 50.0, 0.1, 4, 2.0},
    {"trip_current_a", u"过流跳闸", u"A", 0.5, 60.0, 0.1, 4, 3.0},
    {"pole_pairs", u"极对数", u"pp", 1.0, 30.0, 1.0, 0, 7.0},
    {"torque_constant_nm_per_a", u"力矩常数 Kt", u"N·m/A", 0.0, 5.0, 0.01, 4,
     0.12},
}};

inline constexpr std::array<ParamFieldSpec, 4> kInnerSpecs{{
    {"current_bandwidth_hz", u"电流带宽", u"Hz", 20.0, 2000.0, 10.0, 4, 200.0},
    {"iq_slew_a_s", u"Iq 变化率", u"A/s", 0.0, 500.0, 5.0, 4, 0.0},
    {"deadtime_comp_v", u"死区补偿", u"V", 0.0, 2.0, 0.02, 4, 0.0},
    {"deadtime_blend_a", u"补偿过渡", u"A", 0.01, 2.0, 0.01, 4, 0.1},
}};

inline constexpr std::array<ParamFieldSpec, 4> kSingleSpecs{{
    {"position_kp", u"Kp", u"N·m/rev", 0.0, 100.0, 0.05, 4, 0.8},
    {"position_ki", u"Ki", u"N·m/(rev·s)", 0.0, 100.0, 0.05, 4, 0.0},
    {"position_kd", u"Kd", u"N·m/(rev/s)", 0.0, 20.0, 0.005, 4, 0.05},
    {"position_integral_limit_nm", u"积分上限", u"N·m", 0.0, 20.0, 0.05, 4,
     0.2},
}};

inline constexpr std::array<ParamFieldSpec, 4> kCascadeSpecs{{
    {"velocity_kp", u"速度 Kp", u"N·m/(rev/s)", 0.0, 50.0, 0.001, 4, 0.0},
    {"velocity_ki", u"速度 Ki", u"N·m/rev", 0.0, 50.0, 0.001, 4, 0.0},
    {"velocity_integral_limit_nm", u"积分限幅", u"N·m", 0.0, 20.0, 0.05, 4,
     0.0},
    {"cascade_position_kp", u"位置 Kp", u"s⁻¹", 0.0, 50.0, 0.1, 4, 0.0},
}};

inline constexpr std::array<ParamFieldSpec, 4> kSharedOuterSpecs{{
    {"trajectory_velocity_turns_s", u"移动限速", u"rev/s", 0.0, 200.0, 0.5, 4,
     20.0},
    {"trajectory_accel_turns_s2", u"轨迹加速度", u"rev/s²", 0.0, 500.0, 1.0, 4,
     40.0},
    {"torque_limit_nm", u"力矩上限", u"N·m", 0.0, 20.0, 0.05, 4, 0.6},
    {"velocity_limit_turns_s", u"超速保护阈值", u"rev/s", 0.0, 200.0, 0.5, 4,
     20.0},
}};

inline constexpr std::array<double, 3> kStepPeriods{{1.0, 2.0, 4.0}};
inline constexpr std::array<double, 4> kOlVoltagePresets{{0.8, 1.5, 2.5, 4.0}};
inline constexpr std::array<double, 6> kIqPresets{
    {-1.0, -0.5, 0.3, 0.5, 1.0, 1.5}};
inline constexpr std::array<const char*, 3> kFfKeys{
    {"resistance_feedforward_enabled", "inductance_feedforward_enabled",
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

inline constexpr std::array<ImpFieldSpec, 5> kImpFieldSpecs{{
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

inline constexpr std::array<ImpPresetSpec, 5> kImpPresets{{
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

inline bool SameValue(double a, double b) { return std::abs(a - b) <= 1e-6; }

inline bool TruthFlag(const QJsonObject& obj, const QString& key) {
  return device::statusFlagSet(obj.value(key));
}

inline QString FormatSigned(double val, int decimals) {
  if (!std::isfinite(val)) return u"--"_s;
  if (std::abs(val) < std::pow(10.0, -decimals) * 0.5) {
    return QString::number(0.0, 'f', decimals);
  }
  const QString body = QString::number(std::abs(val), 'f', decimals);
  return val > 0.0 ? u"+"_s + body : u"-"_s + body;
}

QString ReadinessMessage(const QString& reason);
QJsonObject DefaultSpinParameters();

inline bool IsOuterParamReason(const QString& reason) {
  return reason == u"torque_constant"_s || reason == u"torque_limit"_s ||
         reason == u"velocity_limit"_s || reason == u"position_kp"_s ||
         reason == u"velocity_kp"_s || reason == u"cascade_position_kp"_s;
}

inline bool IsImpParamReason(const QString& reason) {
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
  double id = std::numeric_limits<double>::quiet_NaN();
  double vq = std::numeric_limits<double>::quiet_NaN();
  bool current_limited = false;
  bool voltage_limited = false;
};

inline constexpr std::uint8_t kScopeFlagLimited = 1U << 0;
inline constexpr std::uint8_t kScopeFlagCurrentLimited = 1U << 1;
inline constexpr std::uint8_t kScopeFlagVoltageLimited = 1U << 2;

inline constexpr int kSpinBlockSize = 64;
inline constexpr int kSpinSignalCount = 8;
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
  std::array<double, kSpinBlockSize> id{};
  std::array<double, kSpinBlockSize> vq{};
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
    const std::uint8_t flags = block.limited[local];
    return {block.times[local],
            block.values[SigIq][local],
            block.values[SigIqRef][local],
            block.values[SigSpd][local],
            block.values[SigSpdRef][local],
            block.values[SigPos][local],
            block.values[SigPosRef][local],
            (flags & kScopeFlagLimited) != 0U,
            block.id[local],
            block.vq[local],
            (flags & kScopeFlagCurrentLimited) != 0U,
            (flags & kScopeFlagVoltageLimited) != 0U};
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
    block.id[local] = pt.id;
    block.vq[local] = pt.vq;
    block.limited[local] =
        (pt.limited ? kScopeFlagLimited : 0U) |
        (pt.current_limited ? kScopeFlagCurrentLimited : 0U) |
        (pt.voltage_limited ? kScopeFlagVoltageLimited : 0U);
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

inline bool SameScopeDouble(double a, double b) {
  return a == b || (std::isnan(a) && std::isnan(b));
}

inline bool SameScopePoint(const ScopePoint& a, const ScopePoint& b) {
  return a.t == b.t && SameScopeDouble(a.iq, b.iq) &&
         SameScopeDouble(a.iq_ref, b.iq_ref) && SameScopeDouble(a.spd, b.spd) &&
         SameScopeDouble(a.spd_ref, b.spd_ref) &&
         SameScopeDouble(a.pos, b.pos) && SameScopeDouble(a.pos_ref, b.pos_ref);
}

inline bool SameScopeHistory(const SpinScopeHistory& history,
                             const QVector<ScopePoint>& next) {
  if (history.size() != next.size()) return false;
  for (int i = 0; i < next.size(); ++i) {
    if (!SameScopePoint(history.at(i), next[i])) return false;
  }
  return true;
}

}  // namespace guide::spin_vm_detail

struct GuideSpinViewModel::Impl {
  guide::spin_vm_detail::SpinScopeHistory scope_history;
  guide::spin_vm_detail::SpinScopeHistory frozen_scope_history;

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
