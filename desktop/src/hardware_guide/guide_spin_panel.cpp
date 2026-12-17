/** @file guide_spin_panel.cpp
 *  @brief 实现电机试转界面布局、模式联动、停机态参数编辑及三轨同步波形更新。
 */

#include "hardware_guide/guide_spin_panel.hpp"

#include <QBoxLayout>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFocusEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QSet>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "appearance/appearance.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/guide_page_stack.hpp"
#include "hardware_guide/guide_ref_curve.hpp"
#include "hardware_guide/task_execution.hpp"
#include "shell/elided_label.hpp"
#include "wave/wave_plot.hpp"

using namespace Qt::StringLiterals;

namespace {

constexpr int kMaxScopeSamples = 7200;
constexpr double kWindowSpanSec = 30.0;
constexpr int kUiRedrawIntervalMs = 33;
constexpr double kTwoPi = 2.0 * 3.14159265358979323846;

struct ParamFieldSpec {
  const char* key;
  const char16_t* label;
  const char16_t* unit;
  double minVal;
  double maxVal;
  double step;
  int decimals;
  double defaultVal;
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

const std::array<double, 3> kStepPeriods{1.0, 2.0, 4.0};

struct ImpFieldSpec {
  const char* key;
  const char16_t* symbol;
  const char16_t* unit;
  const char16_t* name;
  double minVal;
  double maxVal;
  double step;
  int decimals;
  int sliderMin;
  int sliderMax;
  double sliderScale;
  bool signedField;
  double defaultVal;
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

enum class SpeedUnit { Rps, Rpm, Hz };
enum class OuterView { Cascade, Single, Impedance };
enum class RefFieldRole {
  None,
  PosAmp,
  VelAmp,
  Freq,
  ChirpStart,
  ChirpEnd,
  VelBias
};

constexpr std::array<int, 3> kScopeWindowsSec{{5, 10, 30}};

void PolishProp(QWidget* w, const char* name, const QVariant& value) {
  if (!w || w->property(name) == value) return;
  w->setProperty(name, value);
  w->style()->unpolish(w);
  w->style()->polish(w);
}

QLabel* MakeLabel(const QString& text = {}, const QString& name = {}) {
  auto* l = new QLabel(text);
  l->setObjectName(name);
  l->setTextFormat(Qt::PlainText);
  return l;
}

QFrame* MakeDivider() {
  auto* line = new QFrame;
  line->setObjectName(u"spinDivider"_s);
  line->setFrameShape(QFrame::HLine);
  line->setFixedHeight(1);
  return line;
}

QString FormatSigned(double val, int decimals) {
  if (!std::isfinite(val)) return u"--"_s;
  if (std::abs(val) < std::pow(10.0, -decimals) * 0.5) {
    return QString::number(0.0, 'f', decimals);
  }
  const QString body = QString::number(std::abs(val), 'f', decimals);
  return val > 0.0 ? u"+"_s + body : u"-"_s + body;
}

QJsonObject DefaultSpinParameters() {
  QJsonObject obj;
  for (const auto& s : kBenchSpecs)
    obj.insert(QString::fromLatin1(s.key), s.defaultVal);
  for (const auto& s : kInnerSpecs)
    obj.insert(QString::fromLatin1(s.key), s.defaultVal);
  for (const auto& s : kSingleSpecs)
    obj.insert(QString::fromLatin1(s.key), s.defaultVal);
  for (const auto& s : kCascadeSpecs)
    obj.insert(QString::fromLatin1(s.key), s.defaultVal);
  for (const auto& s : kSharedOuterSpecs)
    obj.insert(QString::fromLatin1(s.key), s.defaultVal);
  obj.insert(u"outer_loop_mode"_s, 1);
  obj.insert(u"resistance_feedforward_enabled"_s, 0);
  obj.insert(u"inductance_feedforward_enabled"_s, 0);
  obj.insert(u"back_emf_feedforward_enabled"_s, 0);
  obj.insert(u"stop_ramp_a_s"_s, 1.0);
  obj.insert(u"command_timeout_ms"_s, 500);
  obj.insert(u"min_duty"_s, 0.15);
  return obj;
}

// 去掉末尾无效零与步进箭头的数字框，视觉上与外框卡片和内嵌单位融为一体。
class NaturalDoubleSpinBox final : public QDoubleSpinBox {
 public:
  explicit NaturalDoubleSpinBox(QWidget* parent = nullptr)
      : QDoubleSpinBox(parent) {
    setButtonSymbols(QAbstractSpinBox::NoButtons);
    setAlignment(Qt::AlignRight);
  }

  void setCtrlFrame(QWidget* frame) { ctrlFrame_ = frame; }

  QString textFromValue(double value) const override {
    const double clean = std::abs(value) < 1e-12 ? 0.0 : value;
    QString text = QString::number(clean, 'f', decimals());
    if (decimals() > 0 && text.contains(QLatin1Char('.'))) {
      while (text.endsWith(QLatin1Char('0'))) text.chop(1);
      if (text.endsWith(QLatin1Char('.'))) text.chop(1);
    }
    return text == u"-0"_s ? u"0"_s : text;
  }

  double valueFromText(const QString& text) const override {
    bool ok = false;
    const double v = QLocale::c().toDouble(text.trimmed(), &ok);
    return ok ? v : QDoubleSpinBox::valueFromText(text);
  }

  bool event(QEvent* event) override {
    const bool handled = QDoubleSpinBox::event(event);
    switch (event->type()) {
      case QEvent::Resize:
      case QEvent::Show:
      case QEvent::StyleChange:
      case QEvent::FontChange:
      case QEvent::LayoutDirectionChange:
      case QEvent::Polish:
      case QEvent::LayoutRequest:
        fitEditField();
        break;
      default:
        break;
    }
    return handled;
  }

 protected:
  void focusInEvent(QFocusEvent* event) override {
    QDoubleSpinBox::focusInEvent(event);
    updateFrameFocus(true);
  }

  void focusOutEvent(QFocusEvent* event) override {
    QDoubleSpinBox::focusOutEvent(event);
    updateFrameFocus(false);
  }

 private:
  void fitEditField() {
    if (!lineEdit()) return;
    // Qt QStyleSheetStyle 在 NoButtons 与盒模型样式组合下会把内部编辑区裁成 1px
    // 宽，此处直接以控件内容区铺满文本框。
    const int padX = ctrlFrame_ ? 0 : 7;
    const int padY = ctrlFrame_ ? 0 : 3;
    const QRect inner = rect().adjusted(padX, padY, -padX, -padY);
    if (inner.isValid() && lineEdit()->geometry() != inner)
      lineEdit()->setGeometry(inner);
  }

  void updateFrameFocus(bool focused) {
    if (!ctrlFrame_ || ctrlFrame_->property("focused") == focused) return;
    ctrlFrame_->setProperty("focused", focused);
    ctrlFrame_->style()->unpolish(ctrlFrame_);
    ctrlFrame_->style()->polish(ctrlFrame_);
  }

  QWidget* ctrlFrame_ = nullptr;
};

// 示波器头部合并图例的短线条色标，避免插入多行独立 QwtLegend 挤压波形区域。
class LegendSwatch final : public QWidget {
 public:
  LegendSwatch(bool dashed, const QColor& initialColor,
               QWidget* parent = nullptr)
      : QWidget(parent), dashed_(dashed), color_(initialColor) {
    setFixedSize(16, 10);
  }

  void setColor(const QColor& color) {
    if (color_ == color) return;
    color_ = color;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(color_, std::max(1.5, width() * 0.12),
             dashed_ ? Qt::DashLine : Qt::SolidLine, Qt::RoundCap);
    p.setPen(pen);
    const qreal y = height() * 0.5;
    p.drawLine(QPointF(1.0, y), QPointF(width() - 1.0, y));
  }

 private:
  bool dashed_ = false;
  QColor color_;
};

bool SameValue(double a, double b) { return std::abs(a - b) <= 1e-6; }

QString ReadinessMessage(const QString& reason) {
  static const QJsonObject hints = [] {
    QFile file(u":/ready-hints.zh.json"_s);
    if (!file.open(QIODevice::ReadOnly)) return QJsonObject{};
    return QJsonDocument::fromJson(file.readAll()).object();
  }();
  const auto hint = hints.value(reason).toString();
  return hint.isEmpty() ? reason : u"%1 · %2"_s.arg(reason, hint);
}

bool TruthFlag(const QJsonObject& obj, const QString& key) {
  return device::statusFlagSet(obj.value(key));
}

QIcon MakeLiveDotIcon(const QColor& color) {
  QPixmap pm(16, 16);
  pm.setDevicePixelRatio(2.0);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setPen(Qt::NoPen);
  p.setBrush(color);
  p.drawEllipse(QRectF(1.0, 1.0, 6.0, 6.0));
  return QIcon(pm);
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

const char* RefFieldRoleKey(RefFieldRole role) {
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

const char* RefFieldSpinObjectName(RefFieldRole role, int slot) {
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

}  // namespace

struct GuideSpinPanel::Ui {
  struct ParamCellWidgets {
    ParamFieldSpec spec{};
    QDoubleSpinBox* spin = nullptr;
    QFrame* ctrlFrame = nullptr;
  };

  struct ScopePoint {
    double t = 0.0;
    double iq = 0.0;
    double iqRef = 0.0;
    double spd = 0.0;
    double spdRef = 0.0;
    double pos = 0.0;
    double posRef = 0.0;
    bool limited = false;
  };

  static constexpr int kSpinBlockSize = 64;
  static constexpr int kSpinSignalCount = 8;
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

  // 按固定块大小分块索引实时示波样点并缓存每块极值，供 Qwt 零拷贝读取。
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
      return blocks_[absolute / kSpinBlockSize]
          ->times[absolute % kSpinBlockSize];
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
      const double qNan = std::numeric_limits<double>::quiet_NaN();
      const std::array<double, kSpinSignalCount> sigVals{
          pt.iq,
          pt.iqRef,
          pt.spd,
          pt.spdRef,
          pt.pos,
          pt.posRef,
          (std::isfinite(pt.spd) && std::isfinite(pt.spdRef))
              ? (pt.spd - pt.spdRef)
              : qNan,
          (std::isfinite(pt.pos) && std::isfinite(pt.posRef))
              ? (pt.pos - pt.posRef)
              : qNan,
      };
      for (int sig = 0; sig < kSpinSignalCount; ++sig) {
        const double value = sigVals[sig];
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
      const int firstBlock = begin / kSpinBlockSize;
      const int lastBlock = (end - 1) / kSpinBlockSize;
      w->blocks.reserve(lastBlock - firstBlock + 1);
      for (int b = firstBlock; b <= lastBlock; ++b) {
        w->blocks.append(blocks_[b]);
      }
      return w;
    }

   private:
    std::deque<std::shared_ptr<SpinScopeBlock>> blocks_;
    int offset_ = 0;
    int count_ = 0;
  };

  struct RefFieldWidgets {
    QFrame* cell = nullptr;
    QLabel* title = nullptr;
    QLabel* unit = nullptr;
    QLabel* quant = nullptr;
    QFrame* ctrlFrame = nullptr;
    NaturalDoubleSpinBox* spin = nullptr;
    QSlider* slider = nullptr;
    RefFieldRole role = RefFieldRole::None;
    double sliderScale = 100.0;
  };

  explicit Ui(GuideSpinPanel* qPtr)
      : owner(qPtr),
        appliedParams(DefaultSpinParameters()),
        draftParams(appliedParams) {
    writeFeedbackTimer = new QTimer(owner);
    writeFeedbackTimer->setSingleShot(true);
    QObject::connect(writeFeedbackTimer, &QTimer::timeout, owner,
                     [this] { refreshParamBadges(); });
    redrawTimer = new QTimer(owner);
    redrawTimer->setSingleShot(true);
    QObject::connect(redrawTimer, &QTimer::timeout, owner, [this] {
      if (owner->isVisible()) flushTelemetryUi();
    });
    idlePreviewTimer = new QTimer(owner);
    idlePreviewTimer->setSingleShot(true);
    QObject::connect(idlePreviewTimer, &QTimer::timeout, owner,
                     [this] { flushIdleScopePreview(); });
    targetNotifyTimer = new QTimer(owner);
    targetNotifyTimer->setSingleShot(true);
    QObject::connect(targetNotifyTimer, &QTimer::timeout, owner,
                     [this] { flushTargetNotify(); });
    build();
    for (const auto& field : refFields)
      watchIdlePreviewEditor(field.spin, field.slider);
    for (size_t i = 0; i < impSpins.size(); ++i)
      watchIdlePreviewEditor(impSpins[i], impSliders[i]);
    watchIdlePreviewEditor(olVoltageSpin, olVoltageSlider);
    watchIdlePreviewEditor(olSpeedSpin, olSpeedSlider);
    watchIdlePreviewEditor(iqSpin, iqSlider);
    watchIdlePreviewEditor(posMoveSpin, posMoveSlider);
    watchIdlePreviewEditor(velSpeedSpin, velSpeedSlider);
    watchIdlePreviewEditor(durationSpin, nullptr);
    syncParamEditors();
    refreshTargetBounds();
    updateWavePlot(false);
    refreshAll(false);
  }

  double appliedValue(const QString& key, double fallback) const {
    const auto v = appliedParams.value(key);
    return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble()
                                                       : fallback;
  }

  double draftValue(const QString& key, double fallback) const {
    const auto v = draftParams.value(key);
    return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble()
                                                       : fallback;
  }

  int activePolePairs() const {
    return std::clamp(int(std::lround(appliedValue(u"pole_pairs"_s, 7.0))), 1,
                      30);
  }

  bool isBusy() const {
    return phase == guide::SpinPhase::Running ||
           phase == guide::SpinPhase::Stopping;
  }

  bool isRemoteActive() const {
    if (isBusy() || statusReply.isEmpty()) return false;
    const auto st = statusReply.value(u"state"_s).toString();
    return !st.isEmpty() && st != u"idle"_s && st != u"fault"_s;
  }

  bool statusFaulted() const {
    return phase == guide::SpinPhase::Fault || telemetryFaulted ||
           device::reportsFault(statusReply);
  }

  bool statusUnknown() const {
    return unknownOut || phase == guide::SpinPhase::Uncertain;
  }

  void refreshProtection() {
    protectMetaLbl->setText(!connAvailable || statusUnknown() ? u"保护 未知"_s
                            : statusFaulted()                 ? u"保护 故障"_s
                            : device::hasConfirmedProtection(statusReply)
                                ? u"保护 正常"_s
                                : u"保护 未知"_s);
  }

  void clearWriteFeedback() {
    writeFeedbackTimer->stop();
    writePending = false;
    if (!writeConfirmed && !writeMessage.isEmpty() &&
        progressLbl->fullText() == writeMessage)
      progressLbl->setFullText({});
    writeConfirmed = false;
    writeMessage.clear();
    writeUncertain = false;
  }

  bool canEditRam() const {
    if (phase != guide::SpinPhase::Idle || !connAvailable || extBusy ||
        writePending || statusUnknown() || statusFaulted() || isRemoteActive())
      return false;
    if (isSimulation && statusReply.isEmpty()) return true;
    return statusReply.value(u"state"_s) == u"idle"_s &&
           (isSimulation || device::hasConfirmedProtection(statusReply)) &&
           !TruthFlag(statusReply, u"pwm"_s) &&
           !TruthFlag(statusReply, u"armed"_s);
  }

  bool encoderValid() const {
    if (statusReply.isEmpty() || !statusReply.contains(u"encoder_valid"_s))
      return true;
    return TruthFlag(statusReply, u"encoder_valid"_s);
  }

  bool supportsCascade() const {
    return isSimulation || readbackKeys.contains(u"outer_loop_mode"_s);
  }

  bool deviceCascade() const {
    return supportsCascade() &&
           appliedParams.value(u"outer_loop_mode"_s).toInt() == 1;
  }

  OuterView effectiveOuterView() const {
    if (outerView == OuterView::Impedance) return OuterView::Impedance;
    return supportsCascade() ? outerView : OuterView::Single;
  }

  bool isImpedanceView() const {
    return mode == guide::SpinMode::Outer &&
           effectiveOuterView() == OuterView::Impedance;
  }

  bool isCurveModeActive() const {
    return mode == guide::SpinMode::Outer && !isImpedanceView() &&
           guide::isCurveExcitation(excitation);
  }

  bool showsCurveMetricsBar() const {
    return mode == guide::SpinMode::Outer && !isImpedanceView() &&
           (guide::isCurveExcitation(excitation) || lastRunWasCurve);
  }

  double activeWindowSpanSec() const { return scopeWindowSec; }

  bool curveUnsupported() const {
    return isCurveModeActive() && !isSimulation && !infoReply.isEmpty() &&
           infoReply.value(u"fw"_s).toInt(0) < 5;
  }

  guide::RefCurveValidation currentCurveValidation() const {
    const auto kind = guide::curveKindFromExcitation(excitation)
                          .value_or(guide::RefCurveKind::Sine);
    return guide::validateRefCurve(
        kind, outerCmd == guide::SpinOuterCmd::Velocity, appliedParams,
        deviceCascade(), durationSpin->value(), refCurve);
  }

  QString curveBlockerReason() const {
    if (!isCurveModeActive()) return {};
    const bool velCmd = outerCmd == guide::SpinOuterCmd::Velocity;
    if (deviceCascade()) {
      if ((isSimulation || readbackKeys.contains(u"velocity_kp"_s)) &&
          appliedValue(u"velocity_kp"_s, 0.0) <= 0.0) {
        return u"velocity_kp"_s;
      }
      if (!velCmd) {
        if ((isSimulation || readbackKeys.contains(u"cascade_position_kp"_s)) &&
            appliedValue(u"cascade_position_kp"_s, 0.0) <= 0.0) {
          return u"cascade_position_kp"_s;
        }
        const double traj = appliedValue(u"trajectory_velocity_turns_s"_s, 0.0);
        const double hard = appliedValue(u"velocity_limit_turns_s"_s, 0.0);
        if ((isSimulation ||
             readbackKeys.contains(u"trajectory_velocity_turns_s"_s)) &&
            (traj <= 0.0 || (hard > 0.0 && traj >= hard))) {
          return u"trajectory_velocity_turns_s"_s;
        }
      }
    }
    const auto v = currentCurveValidation();
    return v.ok ? QString{} : v.code;
  }

  bool outerViewMismatch() const {
    if (mode != guide::SpinMode::Outer || !supportsCascade()) return false;
    const auto view = effectiveOuterView();
    if (view == OuterView::Impedance) return false;
    return (view == OuterView::Cascade) != deviceCascade();
  }

  bool impedanceUnsupported() const {
    return isImpedanceView() && !isSimulation && !infoReply.isEmpty() &&
           infoReply.value(u"fw"_s).toInt(0) < 5;
  }

  guide::SpinImpedanceTarget impTargetDraft() const {
    guide::SpinImpedanceTarget imp;
    if (impSpins[0]) {
      imp.qRefRad = impSpins[0]->value();
      imp.omegaRefRadS = impSpins[1]->value();
      imp.kpNmPerRad = impSpins[2]->value();
      imp.kdNmSPerRad = impSpins[3]->value();
      imp.tauFfNm = impSpins[4]->value();
    }
    imp.renewHz = impRenewHz;
    return imp;
  }

  guide::ImpedanceValidation currentImpedanceValidation() const {
    const double posRad = hasLatestTelemetry && latestTelemetry.encoderValid
                              ? latestTelemetry.posTurns * kTwoPi
                              : 0.0;
    const double velRadS = hasLatestTelemetry && latestTelemetry.encoderValid
                               ? latestTelemetry.speedRps * kTwoPi
                               : 0.0;
    return guide::validateImpedanceTarget(impTargetDraft(), appliedParams,
                                          posRad, velRadS);
  }

  QStringList collectImpedanceMissingParams(const QString& fwReason,
                                            bool& missingKt) const {
    QStringList missing;
    missingKt = false;
    auto isMissing = [&](const QString& key, const QString& reasonName) {
      if (!fwReason.isEmpty() && fwReason == reasonName) return true;
      return (isSimulation || readbackKeys.contains(key)) &&
             appliedValue(key, 0.0) <= 0.0;
    };
    if (isMissing(u"torque_constant_nm_per_a"_s, u"torque_constant"_s)) {
      missing << u"力矩常数 Kt"_s;
      missingKt = true;
    }
    if (isMissing(u"torque_limit_nm"_s, u"torque_limit"_s)) {
      missing << u"力矩上限"_s;
    }
    if (isMissing(u"velocity_limit_turns_s"_s, u"velocity_limit"_s)) {
      missing << u"超速保护阈值"_s;
    }
    return missing;
  }

  bool impReadinessBlocked(
      const guide::ImpedanceValidation* preImp = nullptr) const {
    const auto entry = readinessReply.value(u"impedance"_s).toObject();
    if (!entry.isEmpty() && entry.contains(u"ready"_s)) {
      if (!entry.value(u"ready"_s).toBool()) return true;
    } else {
      if (appliedParams.contains(u"commutation_calibrated"_s) &&
          appliedParams.value(u"commutation_calibrated"_s).toInt() == 0) {
        return true;
      }
      if (!encoderValid()) return true;
      bool unusedKt = false;
      if (!collectImpedanceMissingParams({}, unusedKt).isEmpty()) return true;
    }
    return !(preImp ? preImp->ok : currentImpedanceValidation().ok);
  }

  QStringList collectOuterMissingParams(bool cascade, guide::SpinOuterCmd cmd,
                                        const QString& fwReason,
                                        bool& missingKt) const {
    QStringList missing;
    missingKt = false;
    auto isMissing = [&](const QString& key, const QString& reasonName) {
      if (!fwReason.isEmpty() && fwReason == reasonName) return true;
      return (isSimulation || readbackKeys.contains(key)) &&
             appliedValue(key, 0.0) <= 0.0;
    };
    if (isMissing(u"torque_constant_nm_per_a"_s, u"torque_constant"_s)) {
      missing << u"力矩常数 Kt"_s;
      missingKt = true;
    }
    if (isMissing(u"torque_limit_nm"_s, u"torque_limit"_s)) {
      missing << u"力矩上限"_s;
    }
    if (isMissing(u"velocity_limit_turns_s"_s, u"velocity_limit"_s)) {
      missing << u"超速保护阈值"_s;
    }
    if (cascade) {
      if (isMissing(u"velocity_kp"_s, u"velocity_kp"_s)) {
        missing << u"速度 Kp"_s;
      }
      if (cmd == guide::SpinOuterCmd::Position &&
          isMissing(u"cascade_position_kp"_s, u"cascade_position_kp"_s)) {
        missing << u"位置 Kp"_s;
      }
    } else if (isMissing(u"position_kp"_s, u"position_kp"_s)) {
      missing << u"Kp"_s;
    }
    return missing;
  }

  bool closedLoopBlocked(
      const guide::ImpedanceValidation* preImp = nullptr) const {
    if (mode == guide::SpinMode::OpenLoop) return false;
    if (isImpedanceView()) {
      return impedanceUnsupported() || impReadinessBlocked(preImp);
    }
    const QString key =
        mode == guide::SpinMode::Current ? u"current"_s : u"position"_s;
    const auto entry = readinessReply.value(key).toObject();
    if (mode == guide::SpinMode::Outer && outerViewMismatch()) return true;
    const QString blocker =
        isCurveModeActive() ? curveBlockerReason() : cascadeBlocker(outerCmd);
    if (!entry.isEmpty() && entry.contains(u"ready"_s)) {
      if (!entry.value(u"ready"_s).toBool()) return true;
      return !blocker.isEmpty();
    }
    if (appliedParams.contains(u"commutation_calibrated"_s) &&
        appliedParams.value(u"commutation_calibrated"_s).toInt() == 0) {
      return true;
    }
    if (!encoderValid()) return true;
    if (mode == guide::SpinMode::Outer) {
      bool unusedKt = false;
      if (!collectOuterMissingParams(deviceCascade(), outerCmd, {}, unusedKt)
               .isEmpty()) {
        return true;
      }
      return !blocker.isEmpty();
    }
    return false;
  }

  bool openLoopUnsupported() const {
    return mode == guide::SpinMode::OpenLoop && !infoReply.isEmpty() &&
           infoReply.value(u"fw"_s).toInt(0) < 5;
  }

  QString cascadeBlocker(guide::SpinOuterCmd command) const {
    if (mode != guide::SpinMode::Outer || !deviceCascade()) return {};
    const auto unconfigured = [this](const QString& key) {
      return (isSimulation || readbackKeys.contains(key)) &&
             appliedValue(key, 0.0) <= 0.0;
    };
    if (unconfigured(u"velocity_kp"_s)) return u"velocity_kp"_s;
    QJsonObject motion;
    for (const auto& key :
         {u"velocity_limit_turns_s"_s, u"trajectory_velocity_turns_s"_s,
          u"cascade_position_kp"_s}) {
      if (isSimulation || readbackKeys.contains(key))
        motion.insert(key, appliedParams.value(key));
    }
    return guide::cascadeMotionBlocker(command, velSpeedRps, motion);
  }

  QString blockerActionTag() const { return blockerActionId; }

  QStringList activeParamKeys() const {
    QStringList keys;
    if (mode == guide::SpinMode::OpenLoop) {
      for (const auto& s : kBenchSpecs) keys << QString::fromLatin1(s.key);
    } else if (mode == guide::SpinMode::Current) {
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
      for (const auto& s : kSharedOuterSpecs)
        keys << QString::fromLatin1(s.key);
    }
    return keys;
  }

  QJsonObject dirtyValues(const QStringList& keys) const {
    QJsonObject diff;
    for (const auto& key : keys) {
      const double d = draftValue(key, 0.0);
      const double a = appliedValue(key, d);
      if (!SameValue(d, a)) diff.insert(key, d);
    }
    return diff;
  }

  bool inlineWriteFeedback(const QStringList& keys) const {
    return !writeFromBench && writeOriginKeys == keys;
  }

  QString parameterReadbackLabel(const QStringList& keys, bool dirty,
                                 bool writeHere) const {
    if (statusUnknown()) return u"输出状态未知"_s;
    if (connAvailable && statusFaulted()) return u"设备故障"_s;
    if (writeHere) {
      if (writePending && !writeFeedbackTimer->isActive()) return u"写入中…"_s;
      if (!writeConfirmed && !writeMessage.isEmpty())
        return writeUncertain ? u"读回未确认"_s : u"写入失败"_s;
      if (writeConfirmed && !dirty) return u"已写入 RAM"_s;
    }
    if (dirty) return u"待写入 RAM"_s;
    const bool complete = std::all_of(
        keys.begin(), keys.end(),
        [this](const QString& key) { return readbackKeys.contains(key); });
    return complete ? u"RAM 已读回"_s : u"未读回"_s;
  }

  double speedRpsFromUnit(double displayVal, SpeedUnit unit) const {
    if (unit == SpeedUnit::Rpm) return displayVal / 60.0;
    if (unit == SpeedUnit::Hz) return displayVal / activePolePairs();
    return displayVal;
  }

  double speedToUnit(double rps, SpeedUnit unit) const {
    if (unit == SpeedUnit::Rpm) return rps * 60.0;
    if (unit == SpeedUnit::Hz) return rps * activePolePairs();
    return rps;
  }

  guide::SpinTarget buildTarget() const {
    guide::SpinTarget t;
    t.mode = mode;
    t.outerLoop = isImpedanceView() ? guide::SpinOuterLoop::Impedance
                                    : guide::SpinOuterLoop::Position;
    t.outerCmd = outerCmd;
    t.excitation = excitation;
    t.stepPeriodSec = stepPeriodSec;
    t.durationMode =
        isImpedanceView() ? guide::SpinDurationMode::Continuous : durationMode;
    t.durationSec = durationSpin->value();
    t.iqTargetA = iqSpin->value();
    t.olVoltageV = olVoltageSpin->value();
    t.olDir = olDir;
    t.olUseElecHz = (olUnit == SpeedUnit::Hz);
    t.olSpeedRps = olSpeedRps;
    t.olElecHz = speedToUnit(olSpeedRps, SpeedUnit::Hz);
    t.velDir = velDir;
    t.velSpeedRps = velSpeedRps;
    t.posMoveTurns = posMoveSpin->value();
    t.refCurve = refCurve;
    t.impedance = impTargetDraft();
    t.parameters = appliedParams;
    if (!supportsCascade()) {
      t.parameters.remove(u"outer_loop_mode"_s);
      for (const auto& s : kCascadeSpecs)
        t.parameters.remove(QString::fromLatin1(s.key));
    }
    return t;
  }

  void appendScopePoint(double t, double iq, double iqRef, double spd,
                        double spdRef, double pos, double posRef,
                        bool limited = false) {
    ScopePoint pt{t, iq, iqRef, spd, spdRef, pos, posRef, limited};
    if (!scopeHistory.isEmpty()) {
      const double lastT = scopeHistory.last().t;
      if (pt.t <= lastT) pt.t = lastT + 1e-4;
    }
    scopeHistory.appendRaw(pt);
    scopeHistory.trimToWindow();
  }

  ScopePoint idleScopePoint() const {
    const double qNan = std::numeric_limits<double>::quiet_NaN();
    const bool imp = isImpedanceView();
    const auto impDraft = impTargetDraft();
    const double iqRef =
        mode == guide::SpinMode::Current ? iqSpin->value() : qNan;
    const double spdRef =
        mode == guide::SpinMode::OpenLoop ? olDir * olSpeedRps
        : imp ? impDraft.omegaRefRadS / kTwoPi
              : (mode == guide::SpinMode::Outer &&
                         outerCmd == guide::SpinOuterCmd::Velocity
                     ? velDir * velSpeedRps
                     : qNan);
    const double posRef = imp ? impDraft.qRefRad / kTwoPi
                              : ((mode == guide::SpinMode::Outer &&
                                  outerCmd == guide::SpinOuterCmd::Position)
                                     ? posMoveSpin->value()
                                     : qNan);
    const bool enc = encoderValid();
    return {0.0,
            0.0,
            iqRef,
            enc ? 0.0 : qNan,
            enc ? spdRef : qNan,
            enc ? 0.0 : qNan,
            enc ? posRef : qNan,
            false};
  }

  QVector<ScopePoint> buildIdleCurveHistory() const {
    const double span = activeWindowSpanSec();
    const double qNan = std::numeric_limits<double>::quiet_NaN();
    const auto kind = guide::curveKindFromExcitation(excitation)
                          .value_or(guide::RefCurveKind::Sine);
    const bool isVel = outerCmd == guide::SpinOuterCmd::Velocity;
    const bool enc = encoderValid();
    const double dur = durationSpin->value();
    const double peakHz =
        kind == guide::RefCurveKind::Chirp
            ? std::max({0.05, refCurve.chirpStartHz, refCurve.chirpEndHz})
            : std::max(0.05, refCurve.freqHz);
    // 按最高频率每周期至少 32 点生成待机预览，防止高频正弦折线欠采样拍频。
    const int count = std::clamp(int(std::ceil(span * peakHz * 32.0)) + 1, 240,
                                 kMaxScopeSamples);
    QVector<ScopePoint> pts;
    pts.reserve(count);
    for (int i = 0; i < count; ++i) {
      const double t = (span * i) / (count - 1);
      const auto ref = guide::evaluateRefCurve(kind, isVel, t, dur, refCurve);
      pts.push_back({t, 0.0, qNan, enc ? 0.0 : qNan, enc ? ref.velRps : qNan,
                     enc ? 0.0 : qNan,
                     (enc && ref.posTurns.has_value()) ? *ref.posTurns : qNan,
                     false});
    }
    return pts;
  }

  void clearFreezeState() {
    scopeFrozen = false;
    frozenScopeHistory.clear();
    if (scopeFreezeBtn) {
      const QSignalBlocker b(scopeFreezeBtn);
      scopeFreezeBtn->setChecked(false);
      scopeFreezeBtn->setText(u"定格"_s);
    }
  }

  void updateScopeMetricsLayout(int availableScopeWidth) {
    if (!refMetGrid || !refTagBox || !refValBox || !errTrackToggleBtn) return;
    const bool singleRow = availableScopeWidth >= 610;
    if (singleRow == refMetricsSingleRow) return;
    refMetricsSingleRow = singleRow;
    refMetGrid->removeWidget(refTagBox);
    refMetGrid->removeWidget(refValBox);
    refMetGrid->removeWidget(errTrackToggleBtn);
    if (singleRow) {
      refMetGrid->addWidget(refTagBox, 0, 0);
      refMetGrid->addWidget(refValBox, 0, 1);
      refMetGrid->addWidget(errTrackToggleBtn, 0, 3);
    } else {
      refMetGrid->addWidget(refTagBox, 0, 0, 1, 2);
      refMetGrid->addWidget(errTrackToggleBtn, 0, 3);
      refMetGrid->addWidget(refValBox, 1, 0, 1, 4);
    }
  }

  void watchIdlePreviewEditor(QDoubleSpinBox* spin, QSlider* slider) {
    QObject::connect(spin, &QDoubleSpinBox::editingFinished, owner, [this] {
      flushIdleScopePreview();
      flushTargetNotify();
    });
    if (slider)
      QObject::connect(slider, &QSlider::sliderReleased, owner, [this] {
        flushIdleScopePreview();
        flushTargetNotify();
      });
  }

  void requestIdleScopePreview(QDoubleSpinBox* spin, QSlider* slider) {
    if (isBusy() || hasRunTrace) return;
    if ((slider && slider->isSliderDown()) || spin->hasFocus()) {
      // 目标与预检已即时更新，仅把连续编辑产生的预览合并到显示节奏。
      pendingIdlePreview = true;
      if (!idlePreviewTimer->isActive())
        idlePreviewTimer->start(kUiRedrawIntervalMs);
    } else {
      resetIdleScopePreview();
    }
  }

  void flushIdleScopePreview() {
    if (!pendingIdlePreview) return;
    idlePreviewTimer->stop();
    pendingIdlePreview = false;
    if (!isBusy() && !hasRunTrace) resetIdleScopePreview();
  }

  QVector<ScopePoint> buildIdleStepHistory() const {
    const double span = activeWindowSpanSec();
    const double qNan = std::numeric_limits<double>::quiet_NaN();
    const double period = std::max(0.5, stepPeriodSec);
    const double half = period * 0.5;
    const bool enc = encoderValid();
    const bool imp = isImpedanceView();
    const auto impDraft = impTargetDraft();
    const double iqBase =
        mode == guide::SpinMode::Current ? iqSpin->value() : qNan;
    const double spdBase =
        mode == guide::SpinMode::OpenLoop ? olDir * olSpeedRps
        : imp ? impDraft.omegaRefRadS / kTwoPi
              : (mode == guide::SpinMode::Outer &&
                         outerCmd == guide::SpinOuterCmd::Velocity
                     ? velDir * velSpeedRps
                     : qNan);
    const double posBase = imp ? impDraft.qRefRad / kTwoPi
                               : ((mode == guide::SpinMode::Outer &&
                                   outerCmd == guide::SpinOuterCmd::Position)
                                      ? posMoveSpin->value()
                                      : qNan);
    // 生成方波阶跃角点，使切换往复激励与周期时在示波器上立即呈现阶跃虚线预览。
    QVector<ScopePoint> pts;
    const int steps = std::min(128, int(std::ceil(span / half)));
    const double eps = 1e-4;
    for (int k = 0; k < steps; ++k) {
      const double t0 = k * half;
      if (t0 > span) break;
      const double t1 = std::min(span, (k + 1) * half);
      const double sign = (k % 2 == 0) ? 1.0 : -1.0;
      const double iqR = std::isfinite(iqBase) ? iqBase * sign : qNan;
      const double spdR = enc && std::isfinite(spdBase) ? spdBase * sign : qNan;
      const double posR = enc && std::isfinite(posBase) ? posBase * sign : qNan;
      if (k > 0 && t0 > 0.0) {
        pts.push_back({t0 - eps, 0.0, iqR, enc ? 0.0 : qNan, spdR,
                       enc ? 0.0 : qNan, posR, false});
      }
      pts.push_back({t0, 0.0, iqR, enc ? 0.0 : qNan, spdR, enc ? 0.0 : qNan,
                     posR, false});
      if (t1 > t0 + eps) {
        pts.push_back({t1 - eps, 0.0, iqR, enc ? 0.0 : qNan, spdR,
                       enc ? 0.0 : qNan, posR, false});
      }
    }
    return pts;
  }

  void resetIdleScopePreview() {
    idlePreviewTimer->stop();
    pendingIdlePreview = false;
    if (!connAvailable && !hasRunTrace && !scopeFrozen) {
      scopeHistory.clear();
    } else if (isCurveModeActive()) {
      scopeHistory.assign(buildIdleCurveHistory());
    } else if (excitation == guide::SpinExcitation::Step) {
      scopeHistory.assign(buildIdleStepHistory());
    } else {
      scopeHistory.assign({idleScopePoint()});
    }
    updateWavePlot(false);
  }

  void refreshIdleScopePreview() {
    if (isBusy() || hasRunTrace || scopeFrozen) return;
    if (!connAvailable) {
      if (!scopeHistory.isEmpty()) {
        scopeHistory.clear();
      }
      updateWavePlot(false);
      return;
    }
    const auto same = [](double a, double b) {
      return a == b || (std::isnan(a) && std::isnan(b));
    };
    const auto samePoint = [&](const ScopePoint& a, const ScopePoint& b) {
      return a.t == b.t && same(a.iq, b.iq) && same(a.iqRef, b.iqRef) &&
             same(a.spd, b.spd) && same(a.spdRef, b.spdRef) &&
             same(a.pos, b.pos) && same(a.posRef, b.posRef);
    };
    if (isCurveModeActive() || excitation == guide::SpinExcitation::Step) {
      const auto next = isCurveModeActive() ? buildIdleCurveHistory()
                                            : buildIdleStepHistory();
      if (scopeHistory.size() == next.size()) {
        bool equal = true;
        for (int i = 0; i < scopeHistory.size(); ++i) {
          if (!samePoint(scopeHistory.at(i), next[i])) {
            equal = false;
            break;
          }
        }
        if (equal) {
          updateOfflineHint();
          return;
        }
      }
      scopeHistory.assign(next);
      updateWavePlot(false);
      return;
    }
    const auto next = idleScopePoint();
    if (scopeHistory.size() == 1 && samePoint(scopeHistory.front(), next)) {
      updateOfflineHint();
      return;
    }
    scopeHistory.assign({next});
    updateWavePlot(false);
  }

  void updateOfflineHint() {
    if (!scopeOfflineHint || !wavePlot) return;
    const bool show = !connAvailable && !hasRunTrace && !scopeFrozen &&
                      scopeHistory.isEmpty();
    scopeOfflineHint->setVisible(show);
    if (show) {
      scopeOfflineHint->adjustSize();
      const QSize hintSize = scopeOfflineHint->sizeHint();
      const int x = std::max(8, (wavePlot->width() - hintSize.width()) / 2);
      const int y = std::max(8, (wavePlot->height() - hintSize.height()) / 2);
      scopeOfflineHint->move(x, y);
      scopeOfflineHint->raise();
    }
  }

  void updateWavePlot(bool running) {
    const auto& renderHistory = scopeFrozen ? frozenScopeHistory : scopeHistory;
    const bool renderRunning = running && !scopeFrozen;
    const bool imp = isImpedanceView();
    const double spdScale = imp ? kTwoPi : 1.0;
    const double posScale = imp ? kTwoPi : 1.0;
    const QString spdUnit = imp ? u"rad/s"_s : u"rev/s"_s;
    const QString posUnit = imp ? u"rad"_s : u"rev"_s;
    const bool curveBarVisible = showsCurveMetricsBar();
    const bool showErr = curveBarVisible && showErrorTrack;
    const bool errVel = (isBusy() || hasRunTrace)
                            ? runOuterCmdVel
                            : (outerCmd == guide::SpinOuterCmd::Velocity);
    const double winSpan = activeWindowSpanSec();
    const double endS = renderHistory.isEmpty()
                            ? winSpan
                            : std::max(winSpan, renderHistory.last().t);
    const double startS = std::max(0.0, endS - winSpan);
    int firstIndex = 0;
    if (renderRunning) {
      firstIndex =
          renderHistory.lowerBoundTime(wavePlot->liveDataStart(startS, endS));
      // 按画布线宽保留裁剪边界及前邻点；停机仍展开完整历史供回看。
      if (firstIndex > 0) --firstIndex;
    }
    // 统一由分块窗口零拷贝暴露各信号，运行期仅按 O(块数) 计算完整历史纵轴极值。
    auto win = renderHistory.window(firstIndex, renderHistory.size());
    const auto makeChannel =
        [&](const QString& name, const QString& unit, int sig, double scale,
            int colorIdx, bool reference, const QString& trackGroup = {}) {
          WavePlotChannel ch;
          ch.name = name;
          ch.unit = unit;
          ch.colorIndex = colorIdx;
          ch.reference = reference;
          ch.trackGroup = trackGroup;
          if (!reference || showRefTraces) {
            ch.liveSeries = std::make_shared<SpinLiveSeries>(win, sig, scale);
            if (renderRunning) {
              ch.liveBounds = renderHistory.fullBounds(sig, scale);
            }
          }
          return ch;
        };
    QVector<WavePlotChannel> channels{
        makeChannel(u"电流 Iq"_s, u"A"_s, SigIq, 1.0, 4, false),
        makeChannel(u"电流参考"_s, u"A"_s, SigIqRef, 1.0, 4, true),
        makeChannel(u"实测转速"_s, spdUnit, SigSpd, spdScale, 3, false),
        makeChannel(u"目标转速"_s, spdUnit, SigSpdRef, spdScale, 3, true),
        makeChannel(u"实测位置"_s, posUnit, SigPos, posScale, 6, false),
        makeChannel(u"参考位置"_s, posUnit, SigPosRef, posScale, 6, true),
    };
    if (showErr) {
      channels.append(makeChannel(
          errVel ? u"速度误差"_s : u"位置误差"_s, errVel ? spdUnit : posUnit,
          errVel ? SigSpdErr : SigPosErr, 1.0, 5, false, u"error"_s));
    }
    if (errLegendWidget) errLegendWidget->setVisible(showErr);
    refreshScopeOverlays(false);
    // 运行中将基频解调与误差指标刷新节流到 10 Hz，避免 30 Hz
    // 重绘下重复扫描长缓冲。
    constexpr qint64 kLiveMetricsIntervalMs = 100;
    if (!running || !curveMetricsTimer.isValid() ||
        curveMetricsTimer.elapsed() >= kLiveMetricsIntervalMs) {
      refreshCurveMetrics();
      curveMetricsTimer.start();
    }
    wavePlot->setLiveWindow(std::move(channels), startS, endS, renderRunning);
    updateOfflineHint();
  }

  void refreshScopeOverlays(bool replot = true) {
    const auto& renderHistory = scopeFrozen ? frozenScopeHistory : scopeHistory;
    const std::optional<ScopePoint> latest =
        renderHistory.isEmpty()
            ? std::nullopt
            : std::optional<ScopePoint>(renderHistory.last());
    const bool valid = (connAvailable || scopeFrozen) && latest.has_value();
    const bool imp = isImpedanceView();
    const QString iqReadout = valid && std::isfinite(latest->iq)
                                  ? u"%1 A"_s.arg(latest->iq, 0, 'f', 2)
                                  : u"--"_s;
    const QString spdReadout =
        valid && std::isfinite(latest->spd)
            ? (imp ? u"%1 rad/s"_s.arg(latest->spd * kTwoPi, 0, 'f', 2)
                   : u"%1 rev/s"_s.arg(latest->spd, 0, 'f', 1))
            : u"--"_s;
    const QString posReadout =
        valid && std::isfinite(latest->pos)
            ? (imp ? u"%1 rad"_s.arg(latest->pos * kTwoPi, 0, 'f', 3)
                   : u"%1 rev"_s.arg(latest->pos, 0, 'f', 2))
            : u"--"_s;
    QVector<WavePlotTrackOverlay> overlays{
        {u"电流 Iq / 参考 (A)"_s, iqReadout, 4},
        {imp ? u"转速 (rad/s)"_s : u"转速 (rev/s)"_s, spdReadout, 3},
        {imp ? u"位置 (rad)"_s : u"位置 (rev)"_s, posReadout, 6},
    };
    if (showsCurveMetricsBar() && showErrorTrack) {
      const bool errVel = (isBusy() || hasRunTrace)
                              ? runOuterCmdVel
                              : (outerCmd == guide::SpinOuterCmd::Velocity);
      double errVal = std::numeric_limits<double>::quiet_NaN();
      if (valid) {
        const double v = errVel ? latest->spd : latest->pos;
        const double r = errVel ? latest->spdRef : latest->posRef;
        if (std::isfinite(v) && std::isfinite(r)) errVal = v - r;
      }
      const QString errReadout =
          std::isfinite(errVal)
              ? (errVel ? u"%1 rev/s"_s.arg(FormatSigned(errVal, 2))
                        : u"%1 rev"_s.arg(FormatSigned(errVal, 3)))
              : u"--"_s;
      overlays.append({errVel ? u"速度误差 (rev/s)"_s : u"位置误差 (rev)"_s,
                       errReadout, 5});
    }
    wavePlot->setTrackOverlays(overlays, replot);
  }

  QWidget* addParamCell(QGridLayout* grid, int row, int col,
                        const ParamFieldSpec& spec,
                        std::vector<ParamCellWidgets>& list,
                        const QString& namePrefix = u"spinParam-"_s,
                        bool unitInHeader = false) {
    auto* cell = new QWidget;
    cell->setObjectName(u"spinParamCell"_s);
    auto* box = new QVBoxLayout(cell);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(1);
    auto* nameLbl =
        MakeLabel(QString::fromUtf16(spec.label), u"spinCellLabel"_s);
    const QString unitText = QString::fromUtf16(spec.unit);
    if (unitInHeader && !unitText.isEmpty()) {
      auto* headRow = new QHBoxLayout;
      headRow->setContentsMargins(0, 0, 0, 0);
      headRow->setSpacing(2);
      headRow->addWidget(nameLbl);
      headRow->addStretch();
      headRow->addWidget(MakeLabel(unitText, u"spinCellUnit"_s));
      box->addLayout(headRow);
    } else {
      box->addWidget(nameLbl);
    }

    auto* ctrlFrame = new QFrame;
    ctrlFrame->setObjectName(u"spinCellCtrl"_s);
    ctrlFrame->setProperty("focused", false);
    ctrlFrame->setProperty("disabledCell", false);
    auto* ctrl = new QHBoxLayout(ctrlFrame);
    ctrl->setContentsMargins(unitInHeader ? 6 : 8, 1, unitInHeader ? 6 : 8, 1);
    ctrl->setSpacing(unitInHeader ? 4 : 6);
    auto* spin = new NaturalDoubleSpinBox;
    spin->setCtrlFrame(ctrlFrame);
    spin->setObjectName(namePrefix + QString::fromLatin1(spec.key));
    spin->setAccessibleName(QString::fromUtf16(spec.label));
    spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    spin->setRange(spec.minVal, spec.maxVal);
    spin->setSingleStep(spec.step);
    spin->setDecimals(spec.decimals);
    spin->setValue(spec.defaultVal);
    ctrl->addWidget(spin, 1);
    if (!unitInHeader && !unitText.isEmpty()) {
      ctrl->addWidget(MakeLabel(unitText, u"spinCellUnit"_s));
    }
    box->addWidget(ctrlFrame);

    const QString key = QString::fromLatin1(spec.key);
    QObject::connect(spin, &QDoubleSpinBox::valueChanged, owner,
                     [this, key](double val) {
                       if (updatingEditors) return;
                       clearWriteFeedback();
                       draftParams.insert(key, val);
                       syncMatchingEditors(key, val);
                       refreshParamBadges();
                     });
    grid->addWidget(cell, row, col);
    list.push_back({spec, spin, ctrlFrame});
    return cell;
  }

  void syncMatchingEditors(const QString& key, double val) {
    QSignalBlocker guard(owner);
    updatingEditors = true;
    auto updateList = [&](std::vector<ParamCellWidgets>& list) {
      for (auto& w : list) {
        if (QString::fromLatin1(w.spec.key) == key) {
          const QSignalBlocker b(w.spin);
          w.spin->setValue(val);
        }
      }
    };
    updateList(paramWidgets);
    updateList(dialogParamWidgets);
    updatingEditors = false;
  }

  void syncParamEditors() {
    updatingEditors = true;
    auto applyList = [&](std::vector<ParamCellWidgets>& list) {
      for (auto& w : list) {
        const QSignalBlocker b(w.spin);
        const QString key = QString::fromLatin1(w.spec.key);
        w.spin->setValue(draftValue(key, w.spec.defaultVal));
      }
    };
    applyList(paramWidgets);
    applyList(dialogParamWidgets);
    for (int i = 0; i < 3; ++i) {
      const QString k = ffKeys[i];
      const QSignalBlocker b(ffButtons[i]);
      ffButtons[i]->setChecked(int(std::lround(draftValue(k, 0.0))) != 0);
    }
    updatingEditors = false;
  }

  void build() {
    rootLayout = new QBoxLayout(QBoxLayout::LeftToRight, owner);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(16);

    // ── 左栏：控件自然排列，剩余高度留在启停栏之前 ──
    ctrlCard = new QFrame;
    ctrlCard->setObjectName(u"spinControlCard"_s);
    auto* ctrlLayout = new QVBoxLayout(ctrlCard);
    ctrlLayout->setContentsMargins(0, 0, 0, 0);
    ctrlLayout->setSpacing(0);

    // 1. 模式分段条
    auto* modeBar = new QFrame;
    modeBar->setObjectName(u"spinModeBar"_s);
    auto* modeRow = new QHBoxLayout(modeBar);
    modeRow->setContentsMargins(16, 4, 16, 4);
    modeRow->setSpacing(8);
    auto* modeTrack = new QFrame;
    modeTrack->setObjectName(u"spinModeTrack"_s);
    auto* trackRow = new QHBoxLayout(modeTrack);
    trackRow->setContentsMargins(3, 3, 3, 3);
    trackRow->setSpacing(3);
    modeGroup = new QButtonGroup(owner);
    const std::array<std::pair<const char*, const char16_t*>, 3> modeDefs{{
        {"spinModeOpen", u"开环"},
        {"spinModeCurrent", u"电流"},
        {"spinModeOuter", u"外环"},
    }};
    for (int i = 0; i < 3; ++i) {
      auto* btn = new QPushButton(QString::fromUtf16(modeDefs[i].second));
      btn->setObjectName(QString::fromLatin1(modeDefs[i].first));
      btn->setProperty("spinSegment", true);
      btn->setCheckable(true);
      btn->setChecked(i == 1);
      modeGroup->addButton(btn, i);
      trackRow->addWidget(btn, 1);
    }
    modeRow->addWidget(modeTrack, 1);
    modeTag = MakeLabel(u"电流内环"_s, u"spinModeTag"_s);
    modeRow->addWidget(modeTag);

    outerImplTrack = new QFrame;
    outerImplTrack->setObjectName(u"spinOuterImplTrack"_s);
    auto* implRow = new QHBoxLayout(outerImplTrack);
    implRow->setContentsMargins(3, 3, 3, 3);
    implRow->setSpacing(3);
    outerViewGroup = new QButtonGroup(owner);
    outerCascadeBtn = new QPushButton(u"串联"_s);
    outerCascadeBtn->setObjectName(u"spinOuterViewCascade"_s);
    outerCascadeBtn->setProperty("spinOuterImpl", true);
    outerCascadeBtn->setCheckable(true);
    outerCascadeBtn->setChecked(true);
    outerCascadeBtn->setIconSize(QSize(8, 8));
    outerSingleBtn = new QPushButton(u"单环"_s);
    outerSingleBtn->setObjectName(u"spinOuterViewSingle"_s);
    outerSingleBtn->setProperty("spinOuterImpl", true);
    outerSingleBtn->setCheckable(true);
    outerSingleBtn->setIconSize(QSize(8, 8));
    outerImpedanceBtn = new QPushButton(u"阻抗"_s);
    outerImpedanceBtn->setObjectName(u"spinOuterViewImpedance"_s);
    outerImpedanceBtn->setProperty("spinOuterImpl", true);
    outerImpedanceBtn->setCheckable(true);
    outerViewGroup->addButton(outerCascadeBtn, 0);
    outerViewGroup->addButton(outerSingleBtn, 1);
    outerViewGroup->addButton(outerImpedanceBtn, 2);
    implRow->addWidget(outerCascadeBtn);
    implRow->addWidget(outerSingleBtn);
    implRow->addWidget(outerImpedanceBtn);
    outerImplTrack->hide();
    modeRow->addWidget(outerImplTrack);
    ctrlLayout->addWidget(modeBar);
    ctrlLayout->addWidget(MakeDivider());

    // 2. 条件状态阻断/提示条
    banner = new QFrame;
    banner->setObjectName(u"spinBanner"_s);
    banner->setProperty("tone", u"info"_s);
    auto* bannerRow = new QHBoxLayout(banner);
    bannerRow->setContentsMargins(14, 5, 14, 5);
    bannerRow->setSpacing(8);
    bannerText = MakeLabel({}, u"spinBannerText"_s);
    bannerText->setWordWrap(true);
    bannerActionBtn = new QPushButton;
    bannerActionBtn->setObjectName(u"spinBannerAction"_s);
    bannerRow->addWidget(bannerText, 1);
    bannerRow->addWidget(bannerActionBtn);
    banner->hide();
    ctrlLayout->addWidget(banner);

    // 3. 目标给定区
    auto* heroBand = new QWidget;
    heroBand->setObjectName(u"spinHeroBand"_s);
    auto* heroLayout = new QVBoxLayout(heroBand);
    heroLayout->setContentsMargins(16, 4, 16, 4);
    heroLayout->setSpacing(2);
    targetStack = new GuidePageStack;
    targetStack->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);

    // 3a. 开环页
    auto* openPage = new QWidget;
    auto* openCol = new QVBoxLayout(openPage);
    openCol->setContentsMargins(0, 0, 0, 0);
    openCol->setSpacing(6);
    auto* olVRow = new QHBoxLayout;
    olVRow->addWidget(MakeLabel(u"电压"_s, u"spinZoneTitle"_s));
    const std::array<double, 4> vPresets{0.8, 1.5, 2.5, 4.0};
    for (double vp : vPresets) {
      auto* b = new QPushButton(u"%1 V"_s.arg(vp, 0, 'f', 1));
      b->setProperty("spinPreset", true);
      olVPresetBtns.append({vp, b});
      olVRow->addWidget(b);
      QObject::connect(b, &QPushButton::clicked, owner,
                       [this, vp] { olVoltageSpin->setValue(vp); });
    }
    olVRow->addStretch();
    olVoltageSpin = new NaturalDoubleSpinBox;
    olVoltageSpin->setObjectName(u"spinOlVoltageSpin"_s);
    olVoltageSpin->setRange(0.0, 12.0);
    olVoltageSpin->setSingleStep(0.1);
    olVoltageSpin->setDecimals(4);
    olVoltageSpin->setValue(1.5);
    olVRow->addWidget(olVoltageSpin);
    olVRow->addWidget(MakeLabel(u"V"_s, u"spinUnit"_s));
    openCol->addLayout(olVRow);

    olVoltageSlider = new QSlider(Qt::Horizontal);
    olVoltageSlider->setObjectName(u"spinOlVoltageSlider"_s);
    olVoltageSlider->setRange(0, 120);
    olVoltageSlider->setValue(15);
    openCol->addWidget(olVoltageSlider);

    auto* olSRow = new QHBoxLayout;
    olSRow->addWidget(MakeLabel(u"速度"_s, u"spinZoneTitle"_s));
    olUnitGroup = new QButtonGroup(owner);
    const std::array<const char16_t*, 3> olUnitLabels{u"rev/s", u"RPM", u"eHz"};
    for (int i = 0; i < 3; ++i) {
      auto* b = new QPushButton(QString::fromUtf16(olUnitLabels[i]));
      b->setProperty("spinMiniSeg", true);
      b->setCheckable(true);
      b->setChecked(i == 0);
      olUnitGroup->addButton(b, i);
      olSRow->addWidget(b);
    }
    olSRow->addStretch();
    olDirBtn = new QPushButton(u"正转"_s);
    olDirBtn->setObjectName(u"spinOlDirBtn"_s);
    olSRow->addWidget(olDirBtn);
    olSpeedSpin = new NaturalDoubleSpinBox;
    olSpeedSpin->setObjectName(u"spinOlSpeedSpin"_s);
    olSpeedSpin->setRange(0.5, 50.0);
    olSpeedSpin->setSingleStep(0.5);
    olSpeedSpin->setDecimals(4);
    olSpeedSpin->setValue(6.0);
    olSRow->addWidget(olSpeedSpin);
    olSpeedUnitLbl = MakeLabel(u"rev/s"_s, u"spinUnit"_s);
    olSRow->addWidget(olSpeedUnitLbl);
    openCol->addLayout(olSRow);

    olSpeedSlider = new QSlider(Qt::Horizontal);
    olSpeedSlider->setObjectName(u"spinOlSpeedSlider"_s);
    olSpeedSlider->setRange(5, 500);
    olSpeedSlider->setValue(60);
    openCol->addWidget(olSpeedSlider);
    olEquivLabel = MakeLabel({}, u"spinSubNote"_s);
    openCol->addWidget(olEquivLabel);
    targetStack->addWidget(openPage);

    // 3b. 电流页
    auto* curPage = new QWidget;
    auto* curCol = new QVBoxLayout(curPage);
    curCol->setContentsMargins(0, 0, 0, 0);
    curCol->setSpacing(6);
    auto* iqTop = new QHBoxLayout;
    iqTop->addWidget(MakeLabel(u"目标电流 Iq"_s, u"spinZoneTitle"_s), 1);
    iqSpin = new NaturalDoubleSpinBox;
    iqSpin->setObjectName(u"spinIqSpin"_s);
    iqSpin->setRange(-2.0, 2.0);
    iqSpin->setSingleStep(0.05);
    iqSpin->setDecimals(4);
    iqSpin->setValue(0.5);
    iqTop->addWidget(iqSpin);
    iqTop->addWidget(MakeLabel(u"A"_s, u"spinUnit"_s));
    curCol->addLayout(iqTop);

    auto* iqPresetRow = new QHBoxLayout;
    for (double val : {-1.0, -0.5, 0.3, 0.5, 1.0, 1.5}) {
      auto* b = new QPushButton(
          u"%1 A"_s.arg(val > 0 ? u"+"_s + QString::number(val, 'f', 1)
                                : QString::number(val, 'f', 1)));
      b->setProperty("spinPreset", true);
      iqPresetBtns.append({val, b});
      iqPresetRow->addWidget(b);
      QObject::connect(b, &QPushButton::clicked, owner,
                       [this, val] { iqSpin->setValue(val); });
    }
    iqPresetRow->addStretch();
    curCol->addLayout(iqPresetRow);

    iqSlider = new QSlider(Qt::Horizontal);
    iqSlider->setObjectName(u"spinIqSlider"_s);
    iqSlider->setRange(-200, 200);
    iqSlider->setValue(50);
    curCol->addWidget(iqSlider);

    auto* iqScale = new QHBoxLayout;
    iqMinLbl = MakeLabel(u"-2.0 A"_s, u"spinScaleNote"_s);
    iqMaxLbl = MakeLabel(u"+2.0 A"_s, u"spinScaleNote"_s);
    iqScale->addWidget(iqMinLbl);
    iqScale->addStretch();
    iqScale->addWidget(MakeLabel(u"0 A"_s, u"spinScaleNote"_s));
    iqScale->addStretch();
    iqScale->addWidget(iqMaxLbl);
    curCol->addLayout(iqScale);
    targetStack->addWidget(curPage);

    // 3c. 外环页
    auto* outerPage = new QWidget;
    auto* outerCol = new QVBoxLayout(outerPage);
    outerCol->setContentsMargins(0, 0, 0, 0);
    outerCol->setSpacing(2);

    refExciteRowWidget = new QWidget;
    refExciteRowWidget->setObjectName(u"spinRefExciteRow"_s);
    auto* outerExciteRow = new QHBoxLayout(refExciteRowWidget);
    outerExciteRow->setContentsMargins(0, 0, 0, 0);
    outerExciteRow->setSpacing(4);
    outerExciteRow->addWidget(MakeLabel(u"激励"_s, u"spinZoneTitle"_s));
    outerExciteGroup = new QButtonGroup(owner);
    struct OuterExciteDef {
      const char* objName;
      const char16_t* text;
      const char16_t* tip;
    };
    const std::array<OuterExciteDef, 5> outerExciteDefs{{
        {"spinOuterExciteConst", u"恒定", u"单次阶跃或定速给定"},
        {"spinOuterExciteStep", u"往复", u"按固定节拍正反切换给定"},
        {"spinOuterExciteSine", u"正弦",
         u"板载 1 kHz 正弦曲线跟踪（含 0.4 s 软起振）"},
        {"spinOuterExciteTri", u"三角", u"板载 1 kHz 等速拐角平滑三角波跟踪"},
        {"spinOuterExciteChirp", u"扫频",
         u"板载 1 kHz 线性扫频，观察外环闭环带宽"},
    }};
    for (int i = 0; i < 5; ++i) {
      auto* btn = new QPushButton(QString::fromUtf16(outerExciteDefs[i].text));
      btn->setObjectName(QString::fromLatin1(outerExciteDefs[i].objName));
      btn->setProperty("spinMiniSeg", true);
      btn->setCheckable(true);
      btn->setChecked(i == 0);
      btn->setToolTip(QString::fromUtf16(outerExciteDefs[i].tip));
      outerExciteGroup->addButton(btn, i);
      outerExciteBtns[i] = btn;
      outerExciteRow->addWidget(btn);
    }
    outerExciteRow->addStretch();
    outerStepPeriodBtn = new QPushButton(u"2s"_s);
    outerStepPeriodBtn->setObjectName(u"spinOuterStepPeriodBtn"_s);
    outerStepPeriodBtn->setProperty("spinPreset", true);
    outerExciteRow->addWidget(outerStepPeriodBtn);
    refFfBtn = new QPushButton(u"v/a 前馈"_s);
    refFfBtn->setObjectName(u"spinRefFfBtn"_s);
    refFfBtn->setCheckable(true);
    refFfBtn->setChecked(true);
    refFfBtn->setToolTip(
        u"在线切换速度与加速度前馈；可在运行过程中随时开关对照"_s);
    outerExciteRow->addWidget(refFfBtn);
    outerCol->addWidget(refExciteRowWidget);

    auto* outerHead = new QHBoxLayout;
    outerHead->addWidget(MakeLabel(u"给定"_s, u"spinZoneTitle"_s));
    outerCmdGroup = new QButtonGroup(owner);
    outerPosBtn = new QPushButton(u"位移"_s);
    outerPosBtn->setObjectName(u"spinOuterPosBtn"_s);
    outerPosBtn->setProperty("spinMiniSeg", true);
    outerPosBtn->setCheckable(true);
    outerPosBtn->setChecked(true);
    outerVelBtn = new QPushButton(u"定速"_s);
    outerVelBtn->setObjectName(u"spinOuterVelBtn"_s);
    outerVelBtn->setProperty("spinMiniSeg", true);
    outerVelBtn->setCheckable(true);
    outerCmdGroup->addButton(outerPosBtn, 0);
    outerCmdGroup->addButton(outerVelBtn, 1);
    outerHead->addWidget(outerPosBtn);
    outerHead->addWidget(outerVelBtn);

    velUnitGroup = new QButtonGroup(owner);
    velRpsBtn = new QPushButton(u"rev/s"_s);
    velRpsBtn->setProperty("spinMiniSeg", true);
    velRpsBtn->setCheckable(true);
    velRpsBtn->setChecked(true);
    velRpmBtn = new QPushButton(u"RPM"_s);
    velRpmBtn->setProperty("spinMiniSeg", true);
    velRpmBtn->setCheckable(true);
    velUnitGroup->addButton(velRpsBtn, 0);
    velUnitGroup->addButton(velRpmBtn, 1);
    outerHead->addWidget(velRpsBtn);
    outerHead->addWidget(velRpmBtn);

    refPresetRow = new QWidget;
    auto* refPresetLayout = new QHBoxLayout(refPresetRow);
    refPresetLayout->setContentsMargins(0, 0, 0, 0);
    refPresetLayout->setSpacing(3);
    for (int i = 0; i < 3; ++i) {
      auto* pb = new QPushButton;
      pb->setObjectName(u"spinRefPreset-%1"_s.arg(i));
      pb->setProperty("spinPreset", true);
      refPresetBtns[i] = pb;
      refPresetLayout->addWidget(pb);
    }
    refPresetRow->hide();
    outerHead->addWidget(refPresetRow);
    outerHead->addStretch();

    posMoveSpin = new NaturalDoubleSpinBox;
    posMoveSpin->setObjectName(u"spinPosMoveSpin"_s);
    posMoveSpin->setRange(-20.0, 20.0);
    posMoveSpin->setSingleStep(0.1);
    posMoveSpin->setDecimals(4);
    posMoveSpin->setValue(1.0);
    posMoveUnitLbl = MakeLabel(u"rev"_s, u"spinUnit"_s);
    sendMoveBtn = new QPushButton(u"发送"_s);
    sendMoveBtn->setObjectName(u"spinSendMoveBtn"_s);
    outerHead->addWidget(posMoveSpin);
    outerHead->addWidget(posMoveUnitLbl);
    outerHead->addWidget(sendMoveBtn);

    velDirBtn = new QPushButton(u"正转"_s);
    velDirBtn->setObjectName(u"spinVelDirBtn"_s);
    velSpeedSpin = new NaturalDoubleSpinBox;
    velSpeedSpin->setObjectName(u"spinVelSpeedSpin"_s);
    velSpeedSpin->setRange(0.5, 50.0);
    velSpeedSpin->setSingleStep(0.5);
    velSpeedSpin->setDecimals(4);
    velSpeedSpin->setValue(6.0);
    velUnitLbl = MakeLabel(u"rev/s"_s, u"spinUnit"_s);
    outerHead->addWidget(velDirBtn);
    outerHead->addWidget(velSpeedSpin);
    outerHead->addWidget(velUnitLbl);
    outerCol->addLayout(outerHead);

    outerInputStack = new GuidePageStack;
    outerInputStack->setSizePolicy(QSizePolicy::Preferred,
                                   QSizePolicy::Maximum);
    auto* posBody = new QWidget;
    auto* posBodyLayout = new QVBoxLayout(posBody);
    posBodyLayout->setContentsMargins(0, 0, 0, 0);
    posBodyLayout->setSpacing(4);
    posMoveSlider = new QSlider(Qt::Horizontal);
    posMoveSlider->setObjectName(u"spinPosMoveSlider"_s);
    posMoveSlider->setRange(-500, 500);
    posMoveSlider->setValue(100);
    posBodyLayout->addWidget(posMoveSlider);
    auto* posScale = new QHBoxLayout;
    posScale->addWidget(MakeLabel(u"-5 rev"_s, u"spinScaleNote"_s));
    posScale->addStretch();
    posScale->addWidget(MakeLabel(u"起点 0"_s, u"spinScaleNote"_s));
    posScale->addStretch();
    posScale->addWidget(MakeLabel(u"+5 rev"_s, u"spinScaleNote"_s));
    posBodyLayout->addLayout(posScale);
    outerInputStack->addWidget(posBody);

    auto* velBody = new QWidget;
    auto* velBodyLayout = new QVBoxLayout(velBody);
    velBodyLayout->setContentsMargins(0, 0, 0, 0);
    velBodyLayout->setSpacing(4);
    velSpeedSlider = new QSlider(Qt::Horizontal);
    velSpeedSlider->setObjectName(u"spinVelSpeedSlider"_s);
    velSpeedSlider->setRange(5, 500);
    velSpeedSlider->setValue(60);
    velBodyLayout->addWidget(velSpeedSlider);
    velEquivLabel = MakeLabel({}, u"spinSubNote"_s);
    velBodyLayout->addWidget(velEquivLabel);
    outerInputStack->addWidget(velBody);

    refCurveBody = new QWidget;
    auto* refBodyLayout = new QVBoxLayout(refCurveBody);
    refBodyLayout->setContentsMargins(0, 0, 0, 0);
    refBodyLayout->setSpacing(2);
    refCardsRow = new QHBoxLayout;
    refCardsRow->setContentsMargins(0, 0, 0, 0);
    refCardsRow->setSpacing(6);
    for (int i = 0; i < 4; ++i) {
      RefFieldWidgets& rf = refFields[i];
      rf.cell = new QFrame;
      rf.cell->setObjectName(u"spinRefCell"_s);
      rf.cell->setProperty("invalid", false);
      auto* cellBox = new QVBoxLayout(rf.cell);
      cellBox->setContentsMargins(6, 2, 6, 2);
      cellBox->setSpacing(1);

      auto* headRow = new QHBoxLayout;
      headRow->setSpacing(3);
      rf.title = MakeLabel({}, u"spinImpSymbol"_s);
      rf.unit = MakeLabel({}, u"spinCellUnit"_s);
      rf.quant = MakeLabel({}, u"spinImpQuant"_s);
      rf.quant->hide();
      headRow->addWidget(rf.title);
      headRow->addStretch();
      headRow->addWidget(rf.unit);
      headRow->addWidget(rf.quant);
      cellBox->addLayout(headRow);

      rf.ctrlFrame = new QFrame;
      rf.ctrlFrame->setObjectName(u"spinCellCtrl"_s);
      rf.ctrlFrame->setProperty("focused", false);
      rf.ctrlFrame->setProperty("disabledCell", false);
      auto* ctrlRow = new QHBoxLayout(rf.ctrlFrame);
      ctrlRow->setContentsMargins(6, 1, 6, 1);
      ctrlRow->setSpacing(4);
      rf.spin = new NaturalDoubleSpinBox;
      rf.spin->setCtrlFrame(rf.ctrlFrame);
      rf.spin->setObjectName(u"spinRefUnused%1"_s.arg(i));
      rf.spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
      rf.spin->setDecimals(3);
      ctrlRow->addWidget(rf.spin, 1);
      cellBox->addWidget(rf.ctrlFrame);

      rf.slider = new QSlider(Qt::Horizontal);
      rf.slider->setObjectName(u"spinRefSlider-%1"_s.arg(i));
      rf.slider->setFixedHeight(14);
      cellBox->addWidget(rf.slider);
      refCardsRow->addWidget(rf.cell, 1);
    }

    refSummaryCard = new QFrame;
    refSummaryCard->setObjectName(u"spinRefSummaryCard"_s);
    auto* refSumBox = new QVBoxLayout(refSummaryCard);
    refSumBox->setContentsMargins(8, 3, 8, 3);
    refSumBox->setSpacing(2);
    auto* refSumHead = new QHBoxLayout;
    refSumHead->setSpacing(4);
    refSumHead->addWidget(MakeLabel(u"曲线包络"_s, u"spinImpSymbol"_s));
    refSumHead->addStretch();
    refSumHead->addWidget(MakeLabel(u"峰值"_s, u"spinCellUnit"_s));
    refSumBox->addLayout(refSumHead);
    refPeakVelLbl = MakeLabel(u"v_pk -- rev/s"_s, u"spinImpPredTorque"_s);
    refPeakAccLbl = MakeLabel(u"a_pk -- rev/s²"_s, u"spinSubNote"_s);
    refSumBox->addWidget(refPeakVelLbl);
    refSumBox->addWidget(refPeakAccLbl);
    refSumBox->addStretch();
    refCardsRow->addWidget(refSummaryCard, 1);
    refBodyLayout->addLayout(refCardsRow);

    auto* refWireBar = new QFrame;
    refWireBar->setObjectName(u"spinRefWireBar"_s);
    refWireBar->setToolTip(u"板载 1 kHz 参考发生器指令与边界预检"_s);
    auto* refWireRow = new QHBoxLayout(refWireBar);
    refWireRow->setContentsMargins(8, 2, 8, 2);
    refWireRow->setSpacing(6);
    refWireProtoLbl = MakeLabel(u"1kHz 板载"_s, u"spinRefWireProto"_s);
    refWireTextLbl = MakeLabel({}, u"spinRefWireText"_s);
    refWirePeaksLbl = MakeLabel({}, u"spinRefWirePeaks"_s);
    refWirePillLbl = MakeLabel(u"合法可发"_s, u"spinRefWirePill"_s);
    refWirePillLbl->setProperty("tone", u"ok"_s);
    refWireRow->addWidget(refWireProtoLbl);
    refWireRow->addWidget(refWireTextLbl, 1);
    refWireRow->addWidget(refWirePeaksLbl);
    refWireRow->addWidget(refWirePillLbl);
    refBodyLayout->addWidget(refWireBar);
    outerInputStack->addWidget(refCurveBody);

    outerCol->addWidget(outerInputStack);
    targetStack->addWidget(outerPage);

    // 3d. 单轴阻抗页（作为外环的第三互斥子模式：串联 | 单环 | 阻抗）
    auto* impPage = new QWidget;
    impPage->setObjectName(u"spinImpedanceHero"_s);
    auto* impCol = new QVBoxLayout(impPage);
    impCol->setContentsMargins(0, 0, 0, 0);
    impCol->setSpacing(4);

    auto* impPresetRow = new QHBoxLayout;
    impPresetRow->setSpacing(4);
    for (int i = 0; i < int(kImpPresets.size()); ++i) {
      const auto& p = kImpPresets[i];
      auto* b = new QPushButton(QString::fromUtf16(p.label));
      b->setObjectName(u"spinImpPreset-"_s + QString::fromLatin1(p.id));
      b->setProperty("spinPreset", true);
      b->setProperty("impActive", QString::fromLatin1(p.id) == impPresetId);
      b->setToolTip(QString::fromUtf16(p.tip));
      impPresetBtns[i] = b;
      impPresetRow->addWidget(b);
    }
    impPresetRow->addStretch();
    impAlignBtn = new QPushButton(u"对齐 q"_s);
    impAlignBtn->setObjectName(u"spinImpAlignBtn"_s);
    impAlignBtn->setProperty("spinPreset", true);
    impAlignBtn->setToolTip(u"把 q_ref 设为当前实测位置，避免带偏置跃动"_s);
    impPokeBtn = new QPushButton(u"拨动转轴"_s);
    impPokeBtn->setObjectName(u"spinImpPokeBtn"_s);
    impPokeBtn->setProperty("spinPreset", true);
    impPokeBtn->setToolTip(u"模拟外力轻拨转轴 0.4 s，观察柔顺回中与阻尼抑振"_s);
    impPresetRow->addWidget(impAlignBtn);
    impPresetRow->addWidget(impPokeBtn);
    impCol->addLayout(impPresetRow);

    auto* impGrid = new QGridLayout;
    impGrid->setHorizontalSpacing(8);
    impGrid->setVerticalSpacing(4);
    for (int i = 0; i < int(kImpFieldSpecs.size()); ++i) {
      const auto& spec = kImpFieldSpecs[i];
      auto* cell = new QFrame;
      cell->setObjectName(u"spinImpCell"_s);
      cell->setProperty("invalid", false);
      impCells[i] = cell;
      auto* cellBox = new QVBoxLayout(cell);
      cellBox->setContentsMargins(7, 3, 7, 3);
      cellBox->setSpacing(2);

      auto* headRow = new QHBoxLayout;
      headRow->setSpacing(4);
      headRow->addWidget(
          MakeLabel(QString::fromUtf16(spec.symbol), u"spinImpSymbol"_s));
      headRow->addWidget(
          MakeLabel(QString::fromUtf16(spec.unit), u"spinCellUnit"_s));
      headRow->addStretch();
      impQuants[i] = MakeLabel({}, u"spinImpQuant"_s);
      impQuants[i]->hide();
      headRow->addWidget(impQuants[i]);
      cellBox->addLayout(headRow);

      auto* ctrlFrame = new QFrame;
      ctrlFrame->setObjectName(u"spinCellCtrl"_s);
      ctrlFrame->setProperty("focused", false);
      ctrlFrame->setProperty("disabledCell", false);
      impCtrlFrames[i] = ctrlFrame;
      auto* ctrlRow = new QHBoxLayout(ctrlFrame);
      ctrlRow->setContentsMargins(6, 1, 6, 1);
      ctrlRow->setSpacing(4);
      auto* spin = new NaturalDoubleSpinBox;
      spin->setCtrlFrame(ctrlFrame);
      spin->setObjectName(u"spinImp-"_s + QString::fromLatin1(spec.key));
      spin->setAccessibleName(QString::fromUtf16(spec.name));
      spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
      spin->setRange(spec.minVal, spec.maxVal);
      spin->setSingleStep(spec.step);
      spin->setDecimals(spec.decimals);
      spin->setValue(spec.defaultVal);
      impSpins[i] = spin;
      ctrlRow->addWidget(spin, 1);
      cellBox->addWidget(ctrlFrame);

      auto* slider = new QSlider(Qt::Horizontal);
      slider->setObjectName(u"spinImpSlider-"_s +
                            QString::fromLatin1(spec.key));
      slider->setFixedHeight(14);
      slider->setRange(spec.sliderMin, spec.sliderMax);
      slider->setValue(int(std::lround(spec.defaultVal * spec.sliderScale)));
      impSliders[i] = slider;
      cellBox->addWidget(slider);
      impGrid->addWidget(cell, i / 3, i % 3);
    }

    auto* impSummaryCard = new QFrame;
    impSummaryCard->setObjectName(u"spinImpSummaryCard"_s);
    auto* sumBox = new QVBoxLayout(impSummaryCard);
    sumBox->setContentsMargins(8, 4, 8, 4);
    sumBox->setSpacing(2);
    auto* sumHead = new QHBoxLayout;
    sumHead->addWidget(MakeLabel(u"理论输出"_s, u"spinImpSymbol"_s));
    sumHead->addStretch();
    sumHead->addWidget(MakeLabel(u"τ / Iq"_s, u"spinCellUnit"_s));
    sumBox->addLayout(sumHead);
    impPredTorqueLbl = MakeLabel(u"τ +0.000 N·m"_s, u"spinImpPredTorque"_s);
    impPredIqLbl = MakeLabel(u"Iq_cmd +0.00 A"_s, u"spinSubNote"_s);
    sumBox->addWidget(impPredTorqueLbl);
    sumBox->addWidget(impPredIqLbl);
    sumBox->addStretch();
    impGrid->addWidget(impSummaryCard, 1, 2);
    for (int col = 0; col < 3; ++col) impGrid->setColumnStretch(col, 1);
    impCol->addLayout(impGrid);

    auto* wireBar = new QFrame;
    wireBar->setObjectName(u"spinImpWireBar"_s);
    auto* wireRow = new QHBoxLayout(wireBar);
    wireRow->setContentsMargins(8, 3, 8, 3);
    wireRow->setSpacing(6);
    impWireProtoLbl = MakeLabel(u"UART"_s, u"spinImpWireProto"_s);
    impWireTextLbl = MakeLabel({}, u"spinImpWireText"_s);
    impWireTextLbl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    impWirePillLbl = MakeLabel(u"合法可发"_s, u"spinImpWirePill"_s);
    impWirePillLbl->setProperty("tone", u"ok"_s);
    wireRow->addWidget(impWireProtoLbl);
    wireRow->addWidget(impWireTextLbl, 1);
    wireRow->addWidget(impWirePillLbl);
    impCol->addWidget(wireBar);

    auto* impCadenceRow = new QHBoxLayout;
    impCadenceRow->setSpacing(6);
    impCadenceRow->addWidget(MakeLabel(u"续期"_s, u"spinZoneTitle"_s));
    impHzGroup = new QButtonGroup(owner);
    for (int hz : {20, 50, 100}) {
      auto* b = new QPushButton(u"%1Hz"_s.arg(hz));
      b->setObjectName(u"spinImpHz%1"_s.arg(hz));
      b->setProperty("spinMiniSeg", true);
      b->setCheckable(true);
      b->setChecked(hz == impRenewHz);
      impHzGroup->addButton(b, hz);
      impCadenceRow->addWidget(b);
    }
    impWatchdogLbl = MakeLabel(u"超时 500ms"_s, u"spinImpWatchdog"_s);
    impCadenceRow->addWidget(impWatchdogLbl);
    impCadenceRow->addStretch();
    impCadenceRow->addWidget(MakeLabel(u"激励"_s, u"spinZoneTitle"_s));
    impExciteGroup = new QButtonGroup(owner);
    impExciteConstBtn = new QPushButton(u"恒定"_s);
    impExciteConstBtn->setObjectName(u"spinImpExciteConstBtn"_s);
    impExciteConstBtn->setProperty("spinMiniSeg", true);
    impExciteConstBtn->setCheckable(true);
    impExciteConstBtn->setChecked(true);
    impExciteStepBtn = new QPushButton(u"往复"_s);
    impExciteStepBtn->setObjectName(u"spinImpExciteStepBtn"_s);
    impExciteStepBtn->setProperty("spinMiniSeg", true);
    impExciteStepBtn->setCheckable(true);
    impExciteGroup->addButton(impExciteConstBtn, 0);
    impExciteGroup->addButton(impExciteStepBtn, 1);
    impStepPeriodBtn = new QPushButton(u"2s"_s);
    impStepPeriodBtn->setObjectName(u"spinImpStepPeriodBtn"_s);
    impStepPeriodBtn->setProperty("spinPreset", true);
    impCadenceRow->addWidget(impExciteConstBtn);
    impCadenceRow->addWidget(impExciteStepBtn);
    impCadenceRow->addWidget(impStepPeriodBtn);
    impCol->addLayout(impCadenceRow);

    targetStack->addWidget(impPage);

    targetStack->setCurrentIndex(1);
    heroLayout->addWidget(targetStack);

    // 共享时长 + 激励条（阻抗模式采用连续指令续期，隐藏此条以节省高度）
    durRowWidget = new QWidget;
    auto* durRow = new QHBoxLayout(durRowWidget);
    durRow->setContentsMargins(0, 0, 0, 0);
    durRow->setSpacing(6);
    durRow->addWidget(MakeLabel(u"时长"_s, u"spinZoneTitle"_s));
    durModeGroup = new QButtonGroup(owner);
    durTimedBtn = new QPushButton(u"定时"_s);
    durTimedBtn->setObjectName(u"spinDurTimedBtn"_s);
    durTimedBtn->setProperty("spinMiniSeg", true);
    durTimedBtn->setCheckable(true);
    durTimedBtn->setChecked(true);
    durContBtn = new QPushButton(u"连续"_s);
    durContBtn->setObjectName(u"spinDurContBtn"_s);
    durContBtn->setProperty("spinMiniSeg", true);
    durContBtn->setCheckable(true);
    durModeGroup->addButton(durTimedBtn, 0);
    durModeGroup->addButton(durContBtn, 1);
    durRow->addWidget(durTimedBtn);
    durRow->addWidget(durContBtn);
    durationSpin = new NaturalDoubleSpinBox;
    durationSpin->setObjectName(u"spinDurationSpin"_s);
    durationSpin->setRange(0.5, 60.0);
    durationSpin->setSingleStep(0.5);
    durationSpin->setDecimals(4);
    durationSpin->setValue(5.0);
    durationUnitLbl = MakeLabel(u"s"_s, u"spinUnit"_s);
    contHeartbeatLbl = MakeLabel(u"心跳 75 ms"_s, u"spinWarnTag"_s);
    durRow->addWidget(durationSpin);
    durRow->addWidget(durationUnitLbl);
    durRow->addWidget(contHeartbeatLbl);
    durRow->addStretch();

    durExciteLabel = MakeLabel(u"激励"_s, u"spinZoneTitle"_s);
    durRow->addWidget(durExciteLabel);
    exciteGroup = new QButtonGroup(owner);
    exciteConstBtn = new QPushButton(u"恒定"_s);
    exciteConstBtn->setObjectName(u"spinExciteConstBtn"_s);
    exciteConstBtn->setProperty("spinMiniSeg", true);
    exciteConstBtn->setCheckable(true);
    exciteConstBtn->setChecked(true);
    exciteStepBtn = new QPushButton(u"往复"_s);
    exciteStepBtn->setObjectName(u"spinExciteStepBtn"_s);
    exciteStepBtn->setProperty("spinMiniSeg", true);
    exciteStepBtn->setCheckable(true);
    exciteGroup->addButton(exciteConstBtn, 0);
    exciteGroup->addButton(exciteStepBtn, 1);
    stepPeriodBtn = new QPushButton(u"2s"_s);
    stepPeriodBtn->setObjectName(u"spinStepPeriodBtn"_s);
    stepPeriodBtn->setProperty("spinPreset", true);
    refSoftStartNote =
        MakeLabel(u"软起振 0.4 s · C² 无冲击"_s, u"spinSubNote"_s);
    refSoftStartNote->hide();
    durRow->addWidget(exciteConstBtn);
    durRow->addWidget(exciteStepBtn);
    durRow->addWidget(stepPeriodBtn);
    durRow->addWidget(refSoftStartNote);
    heroLayout->addWidget(durRowWidget);

    ctrlLayout->addWidget(heroBand);
    ctrlLayout->addWidget(MakeDivider());

    // 4. 双裕量仪条
    auto* metersBand = new QFrame;
    metersBand->setObjectName(u"spinMetersBand"_s);
    auto* mGrid = new QGridLayout(metersBand);
    mGrid->setContentsMargins(16, 4, 16, 4);
    mGrid->setHorizontalSpacing(14);
    mGrid->setVerticalSpacing(2);
    iqMeterVal = MakeLabel(u"0.00 / 2.0 A"_s, u"spinMeterVal"_s);
    auxMeterLabel = MakeLabel(u"调制深度"_s, u"spinMeterLabel"_s);
    auxMeterVal = MakeLabel(u"0% · 0.0 V"_s, u"spinMeterVal"_s);
    iqMeterBar = new QProgressBar;
    iqMeterBar->setObjectName(u"spinIqMeter"_s);
    iqMeterBar->setTextVisible(false);
    iqMeterBar->setFixedHeight(6);
    iqMeterBar->setRange(0, 1000);
    auxMeterBar = new QProgressBar;
    auxMeterBar->setObjectName(u"spinAuxMeter"_s);
    auxMeterBar->setTextVisible(false);
    auxMeterBar->setFixedHeight(6);
    auxMeterBar->setRange(0, 1000);
    mGrid->addWidget(MakeLabel(u"电流裕量"_s, u"spinMeterLabel"_s), 0, 0);
    mGrid->addWidget(iqMeterVal, 0, 1, Qt::AlignRight);
    mGrid->addWidget(auxMeterLabel, 0, 2);
    mGrid->addWidget(auxMeterVal, 0, 3, Qt::AlignRight);
    mGrid->addWidget(iqMeterBar, 1, 0, 1, 2);
    mGrid->addWidget(auxMeterBar, 1, 2, 1, 2);
    ctrlLayout->addWidget(metersBand);
    ctrlLayout->addWidget(MakeDivider());

    // 5. 停机态 RAM 参数账本（无运行期热调）
    auto* paramsZone = new QFrame;
    paramsZone->setObjectName(u"spinParamsZone"_s);
    auto* pLayout = new QVBoxLayout(paramsZone);
    pLayout->setContentsMargins(16, 4, 16, 4);
    pLayout->setSpacing(3);
    auto* pHead = new QHBoxLayout;
    pHead->setSpacing(6);
    paramsTitleLbl = MakeLabel(u"电流环参数"_s, u"spinZoneTitle"_s);
    paramsSyncLbl = MakeLabel(u"已写入 RAM"_s, u"spinParamsSync"_s);
    paramsSyncLbl->setMinimumWidth(paramsSyncLbl->sizeHint().width());
    resetParamsBtn = new QPushButton(u"重置"_s);
    resetParamsBtn->setObjectName(u"spinResetParams"_s);
    applyParamsBtn = new QPushButton(u"写入 RAM"_s);
    applyParamsBtn->setObjectName(u"spinApplyParams"_s);
    saveFlashBtn = new QPushButton(u"保存到 Flash"_s);
    saveFlashBtn->setObjectName(u"spinSaveFlash"_s);
    pHead->addWidget(paramsTitleLbl);
    pHead->addWidget(paramsSyncLbl);
    pHead->addStretch();
    pHead->addWidget(resetParamsBtn);
    pHead->addWidget(applyParamsBtn);
    pHead->addWidget(saveFlashBtn);
    pLayout->addLayout(pHead);

    paramsStack = new GuidePageStack;
    paramsStack->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);

    // 5a. 开环参数页（4 列排布保证台架含 Kt 后仍维持 2 行高度）
    auto* pOpen = new QWidget;
    auto* pOpenGrid = new QGridLayout(pOpen);
    pOpenGrid->setContentsMargins(0, 0, 0, 0);
    pOpenGrid->setHorizontalSpacing(10);
    pOpenGrid->setVerticalSpacing(8);
    for (int i = 0; i < 4; ++i) {
      addParamCell(pOpenGrid, 0, i, kBenchSpecs[i], paramWidgets);
    }
    auto* openKtCell =
        addParamCell(pOpenGrid, 1, 0, kBenchSpecs[4], paramWidgets);
    pOpenGrid->addWidget(openKtCell, 1, 0, 1, 2);
    auto makeReadonlyCell = [](const QString& title, QLabel*& valueOut) {
      auto* cell = new QFrame;
      cell->setObjectName(u"spinParamReadonly"_s);
      auto* box = new QVBoxLayout(cell);
      box->setContentsMargins(7, 5, 7, 5);
      box->setSpacing(2);
      box->addWidget(MakeLabel(title, u"spinCellLabel"_s));
      valueOut = MakeLabel({}, u"spinCellReadonlyVal"_s);
      box->addWidget(valueOut);
      return cell;
    };
    pOpenGrid->addWidget(makeReadonlyCell(u"停机斜坡"_s, readonlyRampLbl), 1,
                         2);
    pOpenGrid->addWidget(makeReadonlyCell(u"看门狗"_s, readonlyWatchdogLbl), 1,
                         3);
    for (int col = 0; col < 4; ++col) pOpenGrid->setColumnStretch(col, 1);
    paramsStack->addWidget(pOpen);

    // 5b. 电流环参数页
    auto* pCur = new QWidget;
    auto* pCurGrid = new QGridLayout(pCur);
    pCurGrid->setContentsMargins(0, 0, 0, 0);
    pCurGrid->setSpacing(14);
    for (int i = 0; i < int(kInnerSpecs.size()); ++i) {
      addParamCell(pCurGrid, i / 3, i % 3, kInnerSpecs[i], paramWidgets);
    }
    addParamCell(pCurGrid, 1, 1, kBenchSpecs[1], paramWidgets);
    auto* ffCell = new QWidget;
    ffCell->setObjectName(u"spinParamCell"_s);
    auto* ffBox = new QVBoxLayout(ffCell);
    ffBox->setContentsMargins(0, 0, 0, 0);
    ffBox->setSpacing(2);
    ffBox->addWidget(MakeLabel(u"电压前馈"_s, u"spinCellLabel"_s));
    auto* ffRow = new QHBoxLayout;
    ffRow->setSpacing(3);
    const std::array<const char16_t*, 3> ffNames{u"R", u"L", u"反电势"};
    const std::array<const char*, 3> ffObjNames{"spinFfR", "spinFfL",
                                                "spinFfBemf"};
    for (int i = 0; i < 3; ++i) {
      auto* btn = new QPushButton(QString::fromUtf16(ffNames[i]));
      btn->setObjectName(QString::fromLatin1(ffObjNames[i]));
      btn->setProperty("spinMiniSeg", true);
      btn->setCheckable(true);
      ffButtons[i] = btn;
      ffRow->addWidget(btn);
      const QString fk = ffKeys[i];
      QObject::connect(btn, &QPushButton::toggled, owner,
                       [this, fk](bool checked) {
                         if (updatingEditors) return;
                         clearWriteFeedback();
                         draftParams.insert(fk, checked ? 1 : 0);
                         refreshParamBadges();
                       });
    }
    ffBox->addLayout(ffRow);
    pCurGrid->addWidget(ffCell, 1, 2);
    paramsStack->addWidget(pCur);

    // 5c. 外环参数页（串联：速度环 + 位置环 + 共用；单环：位置 PID + 共用）
    outerParamPage = new QWidget;
    auto* pOuter = outerParamPage;
    auto* pOuterGroups = new QVBoxLayout(pOuter);
    pOuterGroups->setContentsMargins(0, 0, 0, 0);
    pOuterGroups->setSpacing(3);
    auto addOuterGroup = [&](const QString& id, const QString& title,
                             const QString& tip = {}) {
      auto* group = new QWidget;
      group->setObjectName(u"spinParamGroup"_s);
      group->setProperty("group", id);
      group->setProperty("inactive", false);
      auto* groupBox = new QHBoxLayout(group);
      groupBox->setContentsMargins(0, 0, 0, 0);
      groupBox->setSpacing(12);
      auto* groupTitle = MakeLabel(title, u"spinParamGroupTitle"_s);
      groupTitle->setFixedWidth(64);
      if (!tip.isEmpty()) groupTitle->setToolTip(tip);
      groupBox->addWidget(groupTitle, 0, Qt::AlignTop);
      auto* grid = new QGridLayout;
      grid->setHorizontalSpacing(10);
      grid->setVerticalSpacing(4);
      groupBox->addLayout(grid, 1);
      pOuterGroups->addWidget(group);
      return std::pair<QWidget*, QGridLayout*>{group, grid};
    };

    auto [cvGroup, cvGrid] = addOuterGroup(u"cascade-vel"_s, u"速度环"_s);
    cascadeVelGroup = cvGroup;
    for (int col = 0; col < 3; ++col) {
      auto* cell =
          addParamCell(cvGrid, 0, col, kCascadeSpecs[col], paramWidgets);
      if (col == 2) {
        cell->setToolTip(
            u"0 表示沿用力矩上限；大于 0 时取它与力矩上限中较小者"_s);
      }
    }
    cvGrid->setColumnStretch(0, 12);
    cvGrid->setColumnStretch(1, 10);
    cvGrid->setColumnStretch(2, 9);

    auto [cpGroup, cpGrid] = addOuterGroup(u"cascade-pos"_s, u"位置环"_s);
    cascadePosGroup = cpGroup;
    addParamCell(cpGrid, 0, 0, kCascadeSpecs[3], paramWidgets);
    cascadePosNote = MakeLabel(u"定速时不经过位置环"_s, u"spinParamNote"_s);
    cpGrid->addWidget(cascadePosNote, 0, 1, 1, 2, Qt::AlignVCenter);
    cpGrid->setColumnStretch(0, 12);
    cpGrid->setColumnStretch(1, 10);
    cpGrid->setColumnStretch(2, 9);

    auto [spGroup, spGrid] = addOuterGroup(u"single-pid"_s, u"位置 PID"_s);
    singlePidGroup = spGroup;
    for (int i = 0; i < int(kSingleSpecs.size()); ++i) {
      addParamCell(spGrid, i / 2, i % 2, kSingleSpecs[i], paramWidgets);
    }
    spGrid->setColumnStretch(0, 1);
    spGrid->setColumnStretch(1, 1);

    auto [shGroup, shGrid] =
        addOuterGroup(u"shared"_s, u"共用"_s, u"两种外环共用这组固件字段"_s);
    sharedOuterGroup = shGroup;
    if (auto* shTitle = shGroup->findChild<QLabel*>(u"spinParamGroupTitle"_s)) {
      shTitle->setFixedWidth(44);
    }
    if (auto* shBox = qobject_cast<QHBoxLayout*>(shGroup->layout())) {
      shBox->setSpacing(6);
    }
    shGrid->setHorizontalSpacing(6);
    for (int i = 0; i < int(kSharedOuterSpecs.size()); ++i) {
      addParamCell(shGrid, 0, i, kSharedOuterSpecs[i], paramWidgets,
                   u"spinParam-"_s, true);
      shGrid->setColumnStretch(i, 1);
    }

    paramsStack->addWidget(pOuter);

    // 5d.
    // 单轴阻抗边界参数页（仅编辑力矩上限与超速保护阈值，与串联/单环增益完全隔离）
    impParamPage = new QWidget;
    impParamPage->setObjectName(u"spinImpParamPage"_s);
    auto* pImpBox = new QVBoxLayout(impParamPage);
    pImpBox->setContentsMargins(0, 0, 0, 0);
    pImpBox->setSpacing(4);
    auto* pImpGrid = new QGridLayout;
    pImpGrid->setContentsMargins(0, 0, 0, 0);
    pImpGrid->setHorizontalSpacing(10);
    addParamCell(pImpGrid, 0, 0, kSharedOuterSpecs[2], paramWidgets,
                 u"spinImpParam-"_s);
    addParamCell(pImpGrid, 0, 1, kSharedOuterSpecs[3], paramWidgets,
                 u"spinImpParam-"_s);
    pImpGrid->setColumnStretch(0, 1);
    pImpGrid->setColumnStretch(1, 1);
    pImpBox->addLayout(pImpGrid);
    impIsoNoteLbl = MakeLabel(
        u"独立于串联/单环 · 关齿槽与积分 · 浮点按板端限值校验 · 合法指令续期"_s,
        u"spinImpIsoNote"_s);
    impIsoNoteLbl->setWordWrap(true);
    pImpBox->addWidget(impIsoNoteLbl);
    paramsStack->addWidget(impParamPage);

    paramsStack->setCurrentIndex(1);
    pLayout->addWidget(paramsStack);

    benchFooter = new QWidget;
    auto* bFootRow = new QHBoxLayout(benchFooter);
    bFootRow->setContentsMargins(0, 0, 0, 0);
    benchSummaryLbl = MakeLabel({}, u"spinSubNote"_s);
    openBenchBtn = new QPushButton(u"台架参数…"_s);
    openBenchBtn->setObjectName(u"spinOpenBenchBtn"_s);
    bFootRow->addWidget(benchSummaryLbl, 1);
    bFootRow->addWidget(openBenchBtn);
    pLayout->addWidget(benchFooter);
    ctrlLayout->addWidget(paramsZone);
    ctrlLayout->addStretch();

    // 6. 确认与启停动作坞
    auto* dock = new QFrame;
    dock->setObjectName(u"spinDock"_s);
    auto* dockCol = new QVBoxLayout(dock);
    dockCol->setContentsMargins(16, 5, 16, 5);
    dockCol->setSpacing(4);
    confirmCheck = new QCheckBox(u"转轴无卡阻，可随时断电"_s);
    confirmCheck->setObjectName(u"spinConfirmCheck"_s);
    confirmCheck->setChecked(false);
    dockCol->addWidget(confirmCheck);

    auto* btnRow = new QHBoxLayout;
    btnRow->setSpacing(8);
    startBtn = new QPushButton(u"开始试转"_s);
    startBtn->setObjectName(u"spinStartButton"_s);
    startBtn->setProperty("guidePrimary", true);
    stopBtn = new QPushButton(u"停止"_s);
    stopBtn->setObjectName(u"spinStopButton"_s);
    estopBtn = new QPushButton(u"急停"_s);
    estopBtn->setObjectName(u"spinEstopButton"_s);
    estopBtn->setProperty("spinDanger", true);
    btnRow->addWidget(startBtn);
    btnRow->addWidget(stopBtn);
    btnRow->addStretch();
    btnRow->addWidget(estopBtn);
    dockCol->addLayout(btnRow);
    ctrlLayout->addWidget(dock);

    for (auto* part : {modeBar, banner, metersBand, paramsZone, dock})
      part->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    heroBand->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    rootLayout->addWidget(ctrlCard, 46);

    // ── 右栏：4-KPI 栏 + WavePlot 三轨同步示波器 + 底部状态条 ──
    scopePane = new QWidget;
    scopePane->setObjectName(u"spinScopePane"_s);
    auto* scopeCol = new QVBoxLayout(scopePane);
    scopeCol->setContentsMargins(0, 0, 0, 0);
    scopeCol->setSpacing(8);

    auto* kpiCard = new QFrame;
    kpiCard->setObjectName(u"spinKpiBar"_s);
    auto* kpiGrid = new QGridLayout(kpiCard);
    kpiGrid->setContentsMargins(14, 6, 14, 6);
    kpiGrid->setHorizontalSpacing(14);
    kpiGrid->setVerticalSpacing(2);
    const std::array<const char16_t*, 4> kpiNames{u"电流 Iq", u"转速", u"位置",
                                                  u"输出与计时"};
    for (int i = 0; i < 4; ++i) {
      kpiGrid->addWidget(
          MakeLabel(QString::fromUtf16(kpiNames[i]), u"summaryLabel"_s), 0, i);
      kpiVals[i] = MakeLabel(u"—"_s, u"summaryValue"_s);
      kpiSubs[i] = MakeLabel(u"待机"_s, u"spinSubNote"_s);
      kpiGrid->addWidget(kpiVals[i], 1, i);
      kpiGrid->addWidget(kpiSubs[i], 2, i);
    }
    runProgressBar = new QProgressBar;
    runProgressBar->setObjectName(u"spinProgressBar"_s);
    runProgressBar->setTextVisible(false);
    runProgressBar->setFixedHeight(3);
    runProgressBar->setRange(0, 1000);
    kpiGrid->addWidget(runProgressBar, 3, 3);
    scopeCol->addWidget(kpiCard);

    auto* scopeCard = new QFrame;
    scopeCard->setObjectName(u"spinScopeCard"_s);
    auto* scopeLayout = new QVBoxLayout(scopeCard);
    scopeLayout->setContentsMargins(0, 0, 0, 0);
    scopeLayout->setSpacing(2);
    auto* scopeHead = new QFrame;
    scopeHead->setObjectName(u"spinScopeHead"_s);
    auto* scopeHeadRow = new QHBoxLayout(scopeHead);
    scopeHeadRow->setContentsMargins(10, 4, 10, 4);
    scopeHeadRow->setSpacing(6);
    liveDot = new QFrame;
    liveDot->setObjectName(u"spinLiveDot"_s);
    liveDot->setFixedSize(7, 7);
    liveDot->setProperty("live", false);
    scopeTitle = MakeLabel(u"未连接"_s, u"spinScopeTitle"_s);
    scopeSample = MakeLabel({}, u"spinScopeSample"_s);
    scopeHeadRow->addWidget(liveDot);
    scopeHeadRow->addWidget(scopeTitle);
    scopeHeadRow->addWidget(scopeSample);
    scopeHeadRow->addStretch();

    auto* winBox = new QHBoxLayout;
    winBox->setContentsMargins(0, 0, 0, 0);
    winBox->setSpacing(2);
    refWinGroup = new QButtonGroup(owner);
    for (int i = 0; i < 3; ++i) {
      const int sec = kScopeWindowsSec[i];
      auto* wb = new QPushButton(u"%1s"_s.arg(sec));
      wb->setObjectName(u"spinRefWin%1"_s.arg(sec));
      wb->setProperty("spinMiniSeg", true);
      wb->setProperty("spinScopeBtn", true);
      wb->setCheckable(true);
      wb->setChecked(sec == 30);
      refWinGroup->addButton(wb, sec);
      refWinBtns[i] = wb;
      winBox->addWidget(wb);
    }
    scopeHeadRow->addLayout(winBox);

    auto* actionBox = new QHBoxLayout;
    actionBox->setContentsMargins(0, 0, 0, 0);
    actionBox->setSpacing(3);
    scopeRefBtn = new QPushButton(u"参考线"_s);
    scopeRefBtn->setObjectName(u"spinScopeRefBtn"_s);
    scopeRefBtn->setProperty("spinMiniSeg", true);
    scopeRefBtn->setProperty("spinScopeBtn", true);
    scopeRefBtn->setCheckable(true);
    scopeRefBtn->setChecked(true);
    scopeRefBtn->setToolTip(u"显示或隐藏虚线参考轨迹"_s);
    scopeFreezeBtn = new QPushButton(u"定格"_s);
    scopeFreezeBtn->setObjectName(u"spinScopeFreezeBtn"_s);
    scopeFreezeBtn->setProperty("spinMiniSeg", true);
    scopeFreezeBtn->setProperty("spinScopeBtn", true);
    scopeFreezeBtn->setCheckable(true);
    scopeFreezeBtn->setChecked(false);
    scopeFreezeBtn->setToolTip(u"冻结当前波形画面以便查验细节，后台采集继续"_s);
    scopeClearBtn = new QPushButton(u"清空"_s);
    scopeClearBtn->setObjectName(u"spinScopeClearBtn"_s);
    scopeClearBtn->setProperty("spinMiniSeg", true);
    scopeClearBtn->setProperty("spinScopeBtn", true);
    scopeClearBtn->setEnabled(false);
    scopeClearBtn->setToolTip(u"清空保留的试转波形记录并恢复预览"_s);
    actionBox->addWidget(scopeRefBtn);
    actionBox->addWidget(scopeFreezeBtn);
    actionBox->addWidget(scopeClearBtn);
    scopeHeadRow->addLayout(actionBox);
    scopeLayout->addWidget(scopeHead);

    impFeedbackBar = new QFrame;
    impFeedbackBar->setObjectName(u"spinImpFeedbackBar"_s);
    auto* fbRow = new QHBoxLayout(impFeedbackBar);
    fbRow->setContentsMargins(12, 4, 12, 4);
    fbRow->setSpacing(6);
    impFbTransportLbl =
        MakeLabel(u"921600 · stream 200Hz"_s, u"spinImpFbTransport"_s);
    auto makeFbPill = [](const QString& name, const QString& text) {
      auto* p = MakeLabel(text, u"spinImpFbPill"_s);
      p->setAccessibleName(name);
      p->setProperty("tone", u"ok"_s);
      return p;
    };
    impFbAcceptPill = makeFbPill(u"spinImpFbAccept"_s, u"ok=true"_s);
    impFbQValidPill = makeFbPill(u"spinImpFbQValid"_s, u"q 有效"_s);
    impFbWValidPill = makeFbPill(u"spinImpFbWValid"_s, u"ω 有效"_s);
    impFbIqValidPill = makeFbPill(u"spinImpFbIqValid"_s, u"Iq 有效"_s);
    impFbTorqueLbl =
        MakeLabel(u"τ_cmd +0.000 · Kt·Iq +0.000 N·m"_s, u"spinImpFbTorque"_s);
    fbRow->addWidget(impFbTransportLbl);
    fbRow->addWidget(impFbAcceptPill);
    fbRow->addWidget(impFbQValidPill);
    fbRow->addWidget(impFbWValidPill);
    fbRow->addWidget(impFbIqValidPill);
    fbRow->addStretch();
    fbRow->addWidget(impFbTorqueLbl);
    impFeedbackBar->hide();
    scopeLayout->addWidget(impFeedbackBar);

    refMetricsBar = new QFrame;
    refMetricsBar->setObjectName(u"spinRefMetricsBar"_s);
    refMetGrid = new QGridLayout(refMetricsBar);
    refMetGrid->setContentsMargins(10, 3, 10, 3);
    refMetGrid->setHorizontalSpacing(6);
    refMetGrid->setVerticalSpacing(2);

    refTagBox = new QWidget;
    auto* tagRow = new QHBoxLayout(refTagBox);
    tagRow->setContentsMargins(0, 0, 0, 0);
    tagRow->setSpacing(5);
    refTagLbl = MakeLabel(u"正弦 · 前馈开"_s, u"spinRefTag"_s);
    refSatPill = MakeLabel(u"触及限幅"_s, u"spinImpFbPill"_s);
    refSatPill->setProperty("tone", u"warn"_s);
    refSatPill->hide();
    tagRow->addWidget(refTagLbl);
    tagRow->addWidget(refSatPill);

    refValBox = new QWidget;
    auto* valRow = new QHBoxLayout(refValBox);
    valRow->setContentsMargins(0, 0, 0, 0);
    valRow->setSpacing(8);
    refPeakLbl = MakeLabel(u"Peak --"_s, u"spinRefMetricPill"_s);
    refPeakLbl->setToolTip(u"稳态段绝对跟随误差峰值"_s);
    refRmsLbl = MakeLabel(u"RMS --"_s, u"spinRefMetricPill"_s);
    refRmsLbl->setToolTip(u"稳态段跟随误差均方根"_s);
    refLagLbl = MakeLabel(u"滞后 --"_s, u"spinRefMetricPill"_s);
    refLagLbl->setToolTip(u"实测相对参考的基频相位滞后"_s);
    refAmpLbl = MakeLabel(u"幅比 --"_s, u"spinRefMetricPill"_s);
    refAmpLbl->setToolTip(u"实测相对参考的基频幅值比"_s);
    valRow->addWidget(refPeakLbl);
    valRow->addWidget(refRmsLbl);
    valRow->addWidget(refLagLbl);
    valRow->addWidget(refAmpLbl);

    errTrackToggleBtn = new QPushButton(u"误差轨"_s);
    errTrackToggleBtn->setObjectName(u"spinScopeErrBtn"_s);
    errTrackToggleBtn->setCheckable(true);
    errTrackToggleBtn->setChecked(false);
    errTrackToggleBtn->setToolTip(u"在底部叠加第 4 轨实时跟随误差放大图"_s);

    refMetGrid->addWidget(refTagBox, 0, 0);
    refMetGrid->addWidget(refValBox, 0, 1);
    refMetGrid->setColumnStretch(2, 1);
    refMetGrid->addWidget(errTrackToggleBtn, 0, 3);
    refMetricsSingleRow = true;
    refMetricsBar->hide();
    scopeLayout->addWidget(refMetricsBar);

    wavePlot = new WavePlot;
    wavePlot->setObjectName(u"spinWavePlot"_s);
    wavePlot->setCompact(true);
    wavePlot->setShowLegend(false);
    wavePlot->setMinimumHeight(328);
    scopeOfflineHint = new QLabel(
        u"未连接设备 · 请连接串口 / CAN 或切换到「模拟」显示波形与目标预览"_s,
        wavePlot);
    scopeOfflineHint->setObjectName(u"spinScopeOfflineHint"_s);
    scopeOfflineHint->setAlignment(Qt::AlignCenter);
    scopeOfflineHint->setWordWrap(true);
    scopeOfflineHint->setAttribute(Qt::WA_TransparentForMouseEvents);
    scopeLayout->addWidget(wavePlot, 1);

    auto* scopeFoot = new QFrame;
    scopeFoot->setObjectName(u"spinScopeFoot"_s);
    auto* footRow = new QHBoxLayout(scopeFoot);
    footRow->setContentsMargins(10, 4, 10, 4);
    footRow->setSpacing(8);
    progressLbl = new ElidedLabel(Qt::ElideRight);
    progressLbl->setObjectName(u"spinSubNote"_s);
    progressLbl->setFullText(u"待机 · 定时 5 s"_s);
    footRow->addWidget(progressLbl, 1);

    auto* legendBox = new QWidget;
    legendBox->setObjectName(u"spinScopeLegend"_s);
    auto* legendRow = new QHBoxLayout(legendBox);
    legendRow->setContentsMargins(0, 0, 0, 0);
    legendRow->setSpacing(6);
    struct LegendSpec {
      const char16_t* text;
      int colorIndex;
      bool dashed;
      const char16_t* tip;
    };
    const std::array<LegendSpec, 4> legendSpecs{{
        {u"电流", 4, false, u""},
        {u"转速", 3, false, u""},
        {u"位置", 6, false, u""},
        {u"参考", -1, true, u"虚线表示设定参考或目标轨迹"},
    }};
    for (qsizetype i = 0; i < qsizetype(legendSpecs.size()); ++i) {
      const auto& spec = legendSpecs[i];
      auto* itemRow = new QHBoxLayout;
      itemRow->setContentsMargins(0, 0, 0, 0);
      itemRow->setSpacing(4);
      const QColor initColor = spec.colorIndex >= 0
                                   ? wavePlotChannelColor(spec.colorIndex)
                                   : QColor("#716456");
      auto* swatch = new LegendSwatch(spec.dashed, initColor);
      legendSwatches[i] = {spec.colorIndex, spec.dashed, swatch};
      auto* lbl = MakeLabel(QString::fromUtf16(spec.text), u"spinLegendText"_s);
      if (spec.tip && spec.tip[0] != u'\0') {
        lbl->setToolTip(QString::fromUtf16(spec.tip));
      }
      itemRow->addWidget(swatch);
      itemRow->addWidget(lbl);
      legendRow->addLayout(itemRow);
    }
    errLegendWidget = new QWidget;
    auto* errItemRow = new QHBoxLayout(errLegendWidget);
    errItemRow->setContentsMargins(0, 0, 0, 0);
    errItemRow->setSpacing(4);
    auto* errSwatch = new LegendSwatch(false, wavePlotChannelColor(5));
    legendSwatches[4] = {5, false, errSwatch};
    errItemRow->addWidget(errSwatch);
    errItemRow->addWidget(MakeLabel(u"误差"_s, u"spinLegendErrorText"_s));
    errLegendWidget->hide();
    legendRow->addWidget(errLegendWidget);
    footRow->addWidget(legendBox);

    limitMetaLbl = MakeLabel(u"2 A 限流 / 3 A 跳闸"_s, u"spinSubNote"_s);
    footRow->addWidget(limitMetaLbl);
    scopeLayout->addWidget(scopeFoot);
    scopeCol->addWidget(scopeCard, 1);

    auto* metaCard = new QFrame;
    metaCard->setObjectName(u"spinMetaBar"_s);
    auto* metaRow = new QHBoxLayout(metaCard);
    metaRow->setContentsMargins(4, 2, 4, 2);
    metaRow->setSpacing(10);
    axisMetaLbl = MakeLabel(u"状态 未连接"_s, u"spinSubNote"_s);
    busIdMetaLbl = MakeLabel(u"母线/Id --"_s, u"spinSubNote"_s);
    protectMetaLbl = MakeLabel(u"保护 未知"_s, u"spinSubNote"_s);
    linkMetaLbl = new ElidedLabel(Qt::ElideRight);
    linkMetaLbl->setObjectName(u"spinSubNote"_s);
    linkMetaLbl->setFullText(u"链路 串口 · 未连接"_s);
    detailsBtn = new QPushButton(u"设备详情…"_s);
    detailsBtn->setObjectName(u"spinDetailsBtn"_s);
    metaRow->addWidget(axisMetaLbl);
    metaRow->addWidget(busIdMetaLbl);
    metaRow->addWidget(protectMetaLbl);
    metaRow->addWidget(linkMetaLbl, 1);
    metaRow->addWidget(detailsBtn);
    scopeCol->addWidget(metaCard);

    rootLayout->addWidget(scopePane, 54);
    updateResponsiveLayout(owner->width());

    // ── 台架参数模态弹窗（电流 / 外环模式下停机编辑） ──
    benchDialog = new QDialog(owner);
    benchDialog->setObjectName(u"spinBenchDialog"_s);
    benchDialog->setWindowTitle(u"台架参数"_s);
    benchDialog->resize(460, 310);
    auto* dlgLayout = new QVBoxLayout(benchDialog);
    dialogNote = new ElidedLabel(Qt::ElideRight);
    dialogNote->setObjectName(u"muted"_s);
    dlgLayout->addWidget(dialogNote);
    auto* dlgGrid = new QGridLayout;
    for (int i = 0; i < int(kBenchSpecs.size()); ++i) {
      addParamCell(dlgGrid, i / 2, i % 2, kBenchSpecs[i], dialogParamWidgets);
    }
    dlgGrid->setColumnStretch(0, 1);
    dlgGrid->setColumnStretch(1, 1);
    dlgLayout->addLayout(dlgGrid);
    auto* dlgFoot = new QHBoxLayout;
    dialogSyncLbl = MakeLabel(u"已写入 RAM"_s, u"spinParamsSync"_s);
    dialogSyncLbl->setMinimumWidth(dialogSyncLbl->sizeHint().width());
    dialogApplyBtn = new QPushButton(u"写入 RAM"_s);
    dialogApplyBtn->setObjectName(u"spinDialogApplyRam"_s);
    dialogApplyBtn->setProperty("guidePrimary", true);
    auto* dlgClose = new QPushButton(u"关闭"_s);
    dlgFoot->addWidget(dialogSyncLbl);
    dlgFoot->addStretch();
    dlgFoot->addWidget(dialogApplyBtn);
    dlgFoot->addWidget(dlgClose);
    dlgLayout->addLayout(dlgFoot);

    for (auto* spin : owner->findChildren<QDoubleSpinBox*>()) {
      spin->setAlignment(Qt::AlignRight);
      if (!spin->objectName().startsWith(u"spinParam-"_s) &&
          !spin->objectName().startsWith(u"spinImp"_s) &&
          !spin->objectName().startsWith(u"spinRef"_s) && spin != durationSpin)
        spin->setMinimumWidth(104);
    }
    wireSignals(dlgClose);
  }

  void wireSignals(QPushButton* dlgClose) {
    QObject::connect(modeGroup, &QButtonGroup::idClicked, owner,
                     [this](int id) {
                       if (isBusy()) return;
                       const auto next = static_cast<guide::SpinMode>(id);
                       if (next == mode) return;
                       mode = next;
                       hasRunTrace = false;
                       lastRunWasCurve = false;
                       clearFreezeState();
                       if (mode != guide::SpinMode::Outer &&
                           guide::isCurveExcitation(excitation)) {
                         excitation = guide::SpinExcitation::Constant;
                       }
                       {
                         const QSignalBlocker b(confirmCheck);
                         confirmCheck->setChecked(false);
                       }
                       resetIdleScopePreview();
                       refreshAll(false);
                     });

    QObject::connect(outerCmdGroup, &QButtonGroup::idClicked, owner,
                     [this](int id) {
                       if (isBusy() && isCurveModeActive()) return;
                       outerCmd = id == 0 ? guide::SpinOuterCmd::Position
                                          : guide::SpinOuterCmd::Velocity;
                       const bool plotUpdated = !isBusy() && !hasRunTrace;
                       if (plotUpdated) resetIdleScopePreview();
                       refreshAll(!plotUpdated);
                       notifyTargetChange();
                     });

    QObject::connect(
        outerExciteGroup, &QButtonGroup::idClicked, owner, [this](int id) {
          if (isBusy()) return;
          static constexpr std::array<guide::SpinExcitation, 5> kOrder{{
              guide::SpinExcitation::Constant,
              guide::SpinExcitation::Step,
              guide::SpinExcitation::Sine,
              guide::SpinExcitation::Triangle,
              guide::SpinExcitation::Chirp,
          }};
          if (id < 0 || id >= int(kOrder.size())) return;
          const auto next = kOrder[id];
          if (next == excitation) return;
          const bool wasCurve = guide::isCurveExcitation(excitation);
          const bool willCurve = guide::isCurveExcitation(next);
          excitation = next;
          hasRunTrace = false;
          if (!willCurve) lastRunWasCurve = false;
          if (!wasCurve && willCurve) {
            scopeWindowSec = 10.0;
            if (durationSpin->value() < 8.0) {
              const QSignalBlocker b(durationSpin);
              durationSpin->setValue(
                  next == guide::SpinExcitation::Chirp ? 10.0 : 8.0);
            }
          } else if (next == guide::SpinExcitation::Chirp &&
                     durationSpin->value() < 8.0) {
            const QSignalBlocker b(durationSpin);
            durationSpin->setValue(10.0);
          }
          if (next == guide::SpinExcitation::Chirp && refPresetId != u"std"_s &&
              refPresetId != u"wide"_s) {
            const auto presets = guide::refCurvePresetsFor(
                guide::RefCurveKind::Chirp,
                outerCmd == guide::SpinOuterCmd::Velocity, refCurve);
            if (!presets.isEmpty()) {
              refPresetId = presets.front().id;
              const bool keepFf = refCurve.feedforward;
              refCurve = presets.front().values;
              refCurve.feedforward = keepFf;
            }
          }
          resetIdleScopePreview();
          refreshAll(false);
        });

    QObject::connect(outerStepPeriodBtn, &QPushButton::clicked, owner, [this] {
      if (isBusy()) return;
      auto it =
          std::find(kStepPeriods.begin(), kStepPeriods.end(), stepPeriodSec);
      const size_t next =
          it == kStepPeriods.end()
              ? 0
              : size_t((it - kStepPeriods.begin() + 1) % kStepPeriods.size());
      stepPeriodSec = kStepPeriods[next];
      const bool plotUpdated = !isBusy() && !hasRunTrace && !scopeFrozen;
      if (plotUpdated) resetIdleScopePreview();
      refreshAll(!plotUpdated);
    });

    QObject::connect(refFfBtn, &QPushButton::toggled, owner, [this](bool on) {
      if (syncingControls) return;
      refCurve.feedforward = on;
      if (isBusy() && runWasCurve) {
        runCurveFeedforward = on;
        // 从当前末尾之后重新统计指标，保留切换前的波形但排除切换前样本。
        runMetricsStartSec =
            scopeHistory.isEmpty() ? 0.0 : (scopeHistory.last().t + 1e-6);
      }
      curveMetricsTimer.invalidate();
      syncRefCurveUi();
      refreshCurveMetrics();
      notifyTargetChange();
    });

    for (int i = 0; i < 3; ++i) {
      QObject::connect(
          refPresetBtns[i], &QPushButton::clicked, owner, [this, i] {
            if (isBusy()) return;
            const auto kind = guide::curveKindFromExcitation(excitation);
            if (!kind) return;
            const auto presets = guide::refCurvePresetsFor(
                *kind, outerCmd == guide::SpinOuterCmd::Velocity, refCurve);
            if (i >= presets.size()) return;
            refPresetId = presets[i].id;
            const bool keepFf = refCurve.feedforward;
            refCurve = presets[i].values;
            refCurve.feedforward = keepFf;
            if (!hasRunTrace) resetIdleScopePreview();
            refreshAll(hasRunTrace);
          });
    }

    for (int i = 0; i < 4; ++i) {
      QObject::connect(
          refFields[i].spin, &QDoubleSpinBox::valueChanged, owner,
          [this, i](double val) {
            if (syncingControls) return;
            switch (refFields[i].role) {
              case RefFieldRole::PosAmp:
                refCurve.posAmpTurns = val;
                break;
              case RefFieldRole::VelAmp:
                refCurve.velAmpRps = val;
                break;
              case RefFieldRole::Freq:
                refCurve.freqHz = val;
                break;
              case RefFieldRole::ChirpStart:
                refCurve.chirpStartHz = val;
                break;
              case RefFieldRole::ChirpEnd:
                refCurve.chirpEndHz = val;
                break;
              case RefFieldRole::VelBias:
                refCurve.velBiasRps = val;
                break;
              case RefFieldRole::None:
                return;
            }
            refPresetId.clear();
            syncingControls = true;
            const auto& rf = refFields[i];
            rf.slider->setValue(
                std::clamp(int(std::lround(val * rf.sliderScale)),
                           rf.slider->minimum(), rf.slider->maximum()));
            syncingControls = false;
            syncRefCurveUi(false);
            requestIdleScopePreview(refFields[i].spin, refFields[i].slider);
            refreshBanner();
            refreshStartButtonState();
          });
      QObject::connect(
          refFields[i].slider, &QSlider::valueChanged, owner,
          [this, i](int tick) {
            if (syncingControls || refFields[i].role == RefFieldRole::None) {
              return;
            }
            refPresetId.clear();
            refFields[i].spin->setValue(tick / refFields[i].sliderScale);
          });
    }

    QObject::connect(durationSpin, &QDoubleSpinBox::valueChanged, owner,
                     [this](double) {
                       if (syncingControls) return;
                       if (isCurveModeActive()) {
                         syncRefCurveUi();
                         requestIdleScopePreview(durationSpin, nullptr);
                         refreshOperationalUi();
                       } else if (!isBusy() && !hasRunTrace) {
                         refreshIdleStatus();
                       }
                     });

    QObject::connect(refWinGroup, &QButtonGroup::idClicked, owner,
                     [this](int sec) {
                       if (sec != 5 && sec != 10 && sec != 30) return;
                       scopeWindowSec = double(sec);
                       curveMetricsTimer.invalidate();
                       refreshScopeSampleText();
                       if (!isBusy() && !hasRunTrace && !scopeFrozen &&
                           (isCurveModeActive() ||
                            excitation == guide::SpinExcitation::Step)) {
                         resetIdleScopePreview();
                       } else {
                         updateWavePlot(isBusy());
                       }
                     });

    QObject::connect(scopeRefBtn, &QPushButton::toggled, owner,
                     [this](bool checked) {
                       showRefTraces = checked;
                       updateWavePlot(isBusy());
                     });

    QObject::connect(scopeFreezeBtn, &QPushButton::toggled, owner,
                     [this](bool checked) {
                       if (checked) {
                         scopeFrozen = true;
                         frozenScopeHistory = scopeHistory;
                         scopeFreezeBtn->setText(u"继续"_s);
                       } else {
                         scopeFrozen = false;
                         frozenScopeHistory.clear();
                         scopeFreezeBtn->setText(u"定格"_s);
                       }
                       refreshAll();
                       updateWavePlot(isBusy());
                     });

    QObject::connect(scopeClearBtn, &QPushButton::clicked, owner, [this] {
      if (isBusy()) return;
      hasRunTrace = false;
      lastRunWasCurve = false;
      clearFreezeState();
      resetIdleScopePreview();
      refreshAll(false);
    });

    QObject::connect(errTrackToggleBtn, &QPushButton::toggled, owner,
                     [this](bool checked) {
                       showErrorTrack = checked;
                       updateWavePlot(isBusy());
                     });

    QObject::connect(
        exciteGroup, &QButtonGroup::idClicked, owner, [this](int id) {
          if (isBusy()) return;
          excitation = id == 0 ? guide::SpinExcitation::Constant
                               : guide::SpinExcitation::Step;
          const bool plotUpdated = !isBusy() && !hasRunTrace && !scopeFrozen;
          if (plotUpdated) resetIdleScopePreview();
          refreshAll(!plotUpdated);
        });

    QObject::connect(stepPeriodBtn, &QPushButton::clicked, owner, [this] {
      if (isBusy()) return;
      auto it =
          std::find(kStepPeriods.begin(), kStepPeriods.end(), stepPeriodSec);
      const size_t next =
          it == kStepPeriods.end()
              ? 0
              : size_t((it - kStepPeriods.begin() + 1) % kStepPeriods.size());
      stepPeriodSec = kStepPeriods[next];
      const bool plotUpdated = !isBusy() && !hasRunTrace && !scopeFrozen;
      if (plotUpdated) resetIdleScopePreview();
      refreshAll(!plotUpdated);
    });

    QObject::connect(
        durModeGroup, &QButtonGroup::idClicked, owner, [this](int id) {
          if (isBusy()) return;
          durationMode = id == 0 ? guide::SpinDurationMode::Timed
                                 : guide::SpinDurationMode::Continuous;
          refreshAll();
        });

    QObject::connect(olUnitGroup, &QButtonGroup::idClicked, owner,
                     [this](int id) {
                       olUnit = static_cast<SpeedUnit>(id);
                       refreshTargetBounds();
                       refreshAll();
                     });

    QObject::connect(velUnitGroup, &QButtonGroup::idClicked, owner,
                     [this](int id) {
                       velUnit = id == 0 ? SpeedUnit::Rps : SpeedUnit::Rpm;
                       refreshTargetBounds();
                       refreshAll();
                     });

    QObject::connect(olDirBtn, &QPushButton::clicked, owner, [this] {
      if (phase == guide::SpinPhase::Stopping) return;
      olDir = olDir > 0 ? -1 : 1;
      if (!isBusy() && !hasRunTrace) resetIdleScopePreview();
      refreshOpenLoopTargetLabels();
      notifyTargetChange();
    });

    QObject::connect(velDirBtn, &QPushButton::clicked, owner, [this] {
      if (phase == guide::SpinPhase::Stopping) return;
      velDir = velDir > 0 ? -1 : 1;
      if (!isBusy() && !hasRunTrace) resetIdleScopePreview();
      refreshVelocityTargetLabels();
      notifyTargetChange();
    });

    QObject::connect(olVoltageSpin, &QDoubleSpinBox::valueChanged, owner,
                     [this](double v) {
                       if (syncingControls) return;
                       syncingControls = true;
                       olVoltageSlider->setValue(int(std::lround(v * 10.0)));
                       syncingControls = false;
                       if (!isBusy() && !hasRunTrace) refreshIdleStatus();
                       notifyTargetChange();
                     });
    QObject::connect(olVoltageSlider, &QSlider::valueChanged, owner,
                     [this](int v) {
                       if (syncingControls) return;
                       olVoltageSpin->setValue(v / 10.0);
                     });

    QObject::connect(
        olSpeedSpin, &QDoubleSpinBox::valueChanged, owner, [this](double disp) {
          if (syncingControls) return;
          olSpeedRps = std::clamp(speedRpsFromUnit(disp, olUnit), 0.1, 200.0);
          syncSlidersFromState();
          requestIdleScopePreview(olSpeedSpin, olSpeedSlider);
          refreshOpenLoopTargetLabels();
          notifyTargetChange();
        });
    QObject::connect(
        olSpeedSlider, &QSlider::valueChanged, owner, [this](int tick) {
          if (syncingControls) return;
          const double scale = olUnit == SpeedUnit::Rps ? 0.1 : 1.0;
          olSpeedSpin->setValue(tick * scale);
        });

    QObject::connect(iqSpin, &QDoubleSpinBox::valueChanged, owner,
                     [this](double v) {
                       if (syncingControls) return;
                       syncSlidersFromState();
                       if (!isBusy() && !hasRunTrace) {
                         requestIdleScopePreview(iqSpin, iqSlider);
                         refreshIdleStatus();
                       }
                       notifyTargetChange();
                     });
    QObject::connect(iqSlider, &QSlider::valueChanged, owner, [this](int v) {
      if (syncingControls) return;
      iqSpin->setValue(v / 100.0);
    });

    QObject::connect(posMoveSpin, &QDoubleSpinBox::valueChanged, owner,
                     [this](double) {
                       if (syncingControls) return;
                       syncSlidersFromState();
                       requestIdleScopePreview(posMoveSpin, posMoveSlider);
                     });
    QObject::connect(posMoveSlider, &QSlider::valueChanged, owner,
                     [this](int v) {
                       if (syncingControls) return;
                       posMoveSpin->setValue(v / 100.0);
                     });
    QObject::connect(sendMoveBtn, &QPushButton::clicked, owner, [this] {
      if (phase == guide::SpinPhase::Running)
        emit owner->relativeMoveRequested(posMoveSpin->value());
    });

    QObject::connect(velSpeedSpin, &QDoubleSpinBox::valueChanged, owner,
                     [this](double disp) {
                       if (syncingControls) return;
                       const auto previousBlocker =
                           cascadeBlocker(guide::SpinOuterCmd::Velocity);
                       velSpeedRps = speedRpsFromUnit(disp, velUnit);
                       syncSlidersFromState();
                       requestIdleScopePreview(velSpeedSpin, velSpeedSlider);
                       refreshVelocityTargetLabels();
                       // 目标跨过超速保护阈值时，才需重新判断定速是否可用。
                       if (cascadeBlocker(guide::SpinOuterCmd::Velocity) !=
                           previousBlocker) {
                         refreshBanner();
                         refreshButtons();
                       }
                       notifyTargetChange();
                     });
    QObject::connect(
        velSpeedSlider, &QSlider::valueChanged, owner, [this](int tick) {
          if (syncingControls) return;
          velSpeedSpin->setValue(tick *
                                 (velUnit == SpeedUnit::Rps ? 0.1 : 1.0));
        });

    QObject::connect(confirmCheck, &QCheckBox::toggled, owner,
                     [this] { refreshButtons(); });

    QObject::connect(startBtn, &QPushButton::clicked, owner,
                     [this] { emit owner->startSpinRequested(buildTarget()); });
    QObject::connect(stopBtn, &QPushButton::clicked, owner,
                     &GuideSpinPanel::stopSpinRequested);
    QObject::connect(estopBtn, &QPushButton::clicked, owner,
                     &GuideSpinPanel::emergencyStopRequested);

    QObject::connect(resetParamsBtn, &QPushButton::clicked, owner, [this] {
      if (!canEditRam()) return;
      clearWriteFeedback();
      for (const auto& k : activeParamKeys()) {
        draftParams.insert(k, appliedParams.value(k));
      }
      syncParamEditors();
      refreshAll();
    });
    QObject::connect(applyParamsBtn, &QPushButton::clicked, owner, [this] {
      if (!canEditRam()) return;
      const auto diff = dirtyValues(activeParamKeys());
      if (!diff.isEmpty()) emit owner->writeParametersRequested(diff);
    });
    QObject::connect(saveFlashBtn, &QPushButton::clicked, owner, [this] {
      QStringList benchKeys;
      for (const auto& s : kBenchSpecs) benchKeys << QString::fromLatin1(s.key);
      if (!canEditRam() || !dirtyValues(activeParamKeys()).isEmpty() ||
          !dirtyValues(benchKeys).isEmpty()) {
        return;
      }
      if (QMessageBox::question(
              owner, u"保存到 Flash"_s,
              u"将当前设备 RAM 的全部配置参数和两张补偿表保存到 Flash，掉电重启后继续生效。"_s,
              QMessageBox::Ok | QMessageBox::Cancel,
              QMessageBox::Cancel) == QMessageBox::Ok) {
        emit owner->saveToFlashRequested();
      }
    });
    QObject::connect(
        outerViewGroup, &QButtonGroup::idClicked, owner, [this](int id) {
          if (isBusy()) return;
          OuterView next = OuterView::Single;
          if (id == 0 && supportsCascade()) {
            next = OuterView::Cascade;
          } else if (id == 2) {
            next = OuterView::Impedance;
          }
          if (next == outerView) return;
          outerView = next;
          if (next == OuterView::Impedance) {
            lastRunWasCurve = false;
            if (guide::isCurveExcitation(excitation)) {
              excitation = guide::SpinExcitation::Constant;
            }
          }
          {
            const QSignalBlocker b(confirmCheck);
            confirmCheck->setChecked(false);
          }
          refreshTargetBounds();
          if (!hasRunTrace) {
            resetIdleScopePreview();
          } else {
            updateWavePlot(false);
          }
          refreshAll(false);
        });

    for (int i = 0; i < int(kImpPresets.size()); ++i) {
      QObject::connect(impPresetBtns[i], &QPushButton::clicked, owner,
                       [this, i] {
                         if (phase == guide::SpinPhase::Stopping) return;
                         applyImpedancePreset(i);
                       });
    }
    QObject::connect(impAlignBtn, &QPushButton::clicked, owner, [this] {
      if (phase == guide::SpinPhase::Stopping) return;
      const double measQ = hasLatestTelemetry && latestTelemetry.encoderValid
                               ? latestTelemetry.posTurns * kTwoPi
                               : 0.0;
      impPresetId.clear();
      impSpins[0]->setValue(std::round(measQ * 10000.0) / 10000.0);
    });
    QObject::connect(impPokeBtn, &QPushButton::clicked, owner, [this] {
      if (isSimulation && phase == guide::SpinPhase::Running) {
        emit owner->simulationDisturbanceRequested(0.08);
      }
    });
    for (int i = 0; i < int(kImpFieldSpecs.size()); ++i) {
      const double scale = kImpFieldSpecs[i].sliderScale;
      QObject::connect(impSpins[i], &QDoubleSpinBox::valueChanged, owner,
                       [this, i, scale](double v) {
                         if (syncingControls) return;
                         if (!applyingImpPreset) impPresetId.clear();
                         syncingControls = true;
                         const int sVal =
                             std::clamp(int(std::lround(v * scale)),
                                        impSliders[i]->minimum(),
                                        impSliders[i]->maximum());
                         impSliders[i]->setValue(sVal);
                         syncingControls = false;
                         requestIdleScopePreview(impSpins[i], impSliders[i]);
                         const auto val = currentImpedanceValidation();
                         refreshImpedanceUi(&val);
                         refreshBanner(&val);
                         refreshStartButtonState(&val);
                         if (!isBusy() && !hasRunTrace) refreshIdleStatus();
                         requestTargetChange(impSliders[i], &val);
                       });
      QObject::connect(impSliders[i], &QSlider::valueChanged, owner,
                       [this, i, scale](int tick) {
                         if (syncingControls) return;
                         impPresetId.clear();
                         impSpins[i]->setValue(tick / scale);
                       });
    }
    QObject::connect(impHzGroup, &QButtonGroup::idClicked, owner,
                     [this](int hz) {
                       if (phase == guide::SpinPhase::Stopping) return;
                       impRenewHz = std::clamp(hz, 20, 100);
                       refreshAll();
                       notifyTargetChange();
                     });
    QObject::connect(
        impExciteGroup, &QButtonGroup::idClicked, owner, [this](int id) {
          if (isBusy()) return;
          excitation = id == 0 ? guide::SpinExcitation::Constant
                               : guide::SpinExcitation::Step;
          const bool plotUpdated = !isBusy() && !hasRunTrace && !scopeFrozen;
          if (plotUpdated) resetIdleScopePreview();
          refreshAll(!plotUpdated);
        });
    QObject::connect(impStepPeriodBtn, &QPushButton::clicked, owner, [this] {
      if (isBusy()) return;
      auto it =
          std::find(kStepPeriods.begin(), kStepPeriods.end(), stepPeriodSec);
      const size_t next =
          it == kStepPeriods.end()
              ? 0
              : size_t((it - kStepPeriods.begin() + 1) % kStepPeriods.size());
      stepPeriodSec = kStepPeriods[next];
      const bool plotUpdated = !isBusy() && !hasRunTrace && !scopeFrozen;
      if (plotUpdated) resetIdleScopePreview();
      refreshAll(!plotUpdated);
    });
    QObject::connect(openBenchBtn, &QPushButton::clicked, owner, [this] {
      if (benchDialog) benchDialog->open();
    });
    QObject::connect(dlgClose, &QPushButton::clicked, benchDialog,
                     &QDialog::accept);
    QObject::connect(dialogApplyBtn, &QPushButton::clicked, owner, [this] {
      if (!canEditRam()) return;
      QStringList benchKeys;
      for (const auto& s : kBenchSpecs) benchKeys << QString::fromLatin1(s.key);
      const auto diff = dirtyValues(benchKeys);
      if (!diff.isEmpty()) emit owner->writeParametersRequested(diff);
    });

    QObject::connect(bannerActionBtn, &QPushButton::clicked, owner, [this] {
      const auto act = blockerActionTag();
      if (act == u"switch-open"_s) {
        if (!isBusy()) {
          mode = guide::SpinMode::OpenLoop;
          hasRunTrace = false;
          modeGroup->button(0)->setChecked(true);
          {
            const QSignalBlocker b(confirmCheck);
            confirmCheck->setChecked(false);
          }
          resetIdleScopePreview();
          refreshAll(false);
        }
      } else if (act == u"switch-controller"_s) {
        if (!canEditRam() || !supportsCascade()) return;
        {
          const QSignalBlocker b(confirmCheck);
          confirmCheck->setChecked(false);
        }
        const int targetCtrl =
            effectiveOuterView() == OuterView::Cascade ? 1 : 0;
        emit owner->writeParametersRequested(
            {{u"outer_loop_mode"_s, targetCtrl}});
      } else if (act == u"open-bench"_s) {
        if (benchDialog) benchDialog->open();
      } else if (act == u"imp-set-ref"_s) {
        if (canEditRam()) emit owner->setPositionReferenceRequested(0.0);
      } else if (act == u"clear-fault"_s) {
        emit owner->clearFaultRequested();
      } else if (act == u"reprobe"_s) {
        emit owner->reprobeRequested();
      } else if (act == u"details"_s) {
        emit owner->statusDetailsRequested();
      }
    });

    QObject::connect(detailsBtn, &QPushButton::clicked, owner,
                     &GuideSpinPanel::statusDetailsRequested);
  }

  void notifyTargetChange(const guide::ImpedanceValidation* preImp = nullptr) {
    if (phase == guide::SpinPhase::Running) {
      if (isImpedanceView() &&
          !(preImp ? preImp->ok : currentImpedanceValidation().ok)) {
        return;
      }
      if (isCurveModeActive() && !currentCurveValidation().ok) {
        return;
      }
      emit owner->targetUpdated(buildTarget());
    }
  }

  void requestTargetChange(QSlider* slider,
                           const guide::ImpedanceValidation* preImp = nullptr) {
    if (phase != guide::SpinPhase::Running) return;
    if (slider && slider->isSliderDown()) {
      // 拖动滑条期间将高开销的目标校验与下发合并到 30 Hz，松手时立即补发。
      pendingTargetNotify = true;
      if (!targetNotifyTimer->isActive()) {
        targetNotifyTimer->start(kUiRedrawIntervalMs);
      }
      return;
    }
    pendingTargetNotify = false;
    targetNotifyTimer->stop();
    notifyTargetChange(preImp);
  }

  void flushTargetNotify() {
    if (!pendingTargetNotify) return;
    targetNotifyTimer->stop();
    pendingTargetNotify = false;
    notifyTargetChange();
  }

  void applyImpedancePreset(int index) {
    if (index < 0 || index >= int(kImpPresets.size())) return;
    const auto& preset = kImpPresets[index];
    applyingImpPreset = true;
    impPresetId = QString::fromLatin1(preset.id);
    if (!isBusy()) {
      excitation = preset.excitation;
    }
    for (int i = 0; i < int(kImpFieldSpecs.size()); ++i) {
      const QSignalBlocker b(impSpins[i]);
      impSpins[i]->setValue(preset.values[i]);
    }
    applyingImpPreset = false;
    syncSlidersFromState();
    const bool plotUpdated = !isBusy() && !hasRunTrace;
    if (plotUpdated) resetIdleScopePreview();
    refreshAll(!plotUpdated);
    notifyTargetChange();
  }

  void syncSlidersFromState() {
    syncingControls = true;
    olVoltageSlider->setValue(int(std::lround(olVoltageSpin->value() * 10.0)));
    olSpeedSlider->setValue(
        int(std::lround(speedToUnit(olSpeedRps, olUnit) *
                        (olUnit == SpeedUnit::Rps ? 10.0 : 1.0))));
    iqSlider->setValue(int(std::lround(iqSpin->value() * 100.0)));
    posMoveSlider->setValue(int(std::lround(posMoveSpin->value() * 100.0)));
    velSpeedSlider->setValue(
        int(std::lround(speedToUnit(velSpeedRps, velUnit) *
                        (velUnit == SpeedUnit::Rps ? 10.0 : 1.0))));
    for (int i = 0; i < int(kImpFieldSpecs.size()); ++i) {
      if (!impSliders[i] || !impSpins[i]) continue;
      impSliders[i]->setValue(
          std::clamp(int(std::lround(impSpins[i]->value() *
                                     kImpFieldSpecs[i].sliderScale)),
                     impSliders[i]->minimum(), impSliders[i]->maximum()));
    }
    syncingControls = false;
  }

  void refreshTargetBounds() {
    syncingControls = true;
    const double vbus = std::max(6.0, appliedValue(u"bus_voltage_v"_s, 12.4));
    const double minDuty =
        std::clamp(appliedValue(u"min_duty"_s, 0.15), 0.0001, 0.49);
    const double vMax =
        std::max(0.5, (1.0 - 2.0 * minDuty) * vbus / std::sqrt(3.0));
    olVoltageSpin->setRange(0.0, vMax);
    olVoltageSlider->setRange(0, int(std::floor(vMax * 10.0)));
    for (const auto& pair : olVPresetBtns)
      pair.second->setEnabled(pair.first <= vMax + 1e-4);

    const double iLim = std::max(0.2, appliedValue(u"current_limit_a"_s, 2.0));
    iqSpin->setRange(-iLim, iLim);
    iqSlider->setRange(-int(std::floor(iLim * 100.0)),
                       int(std::floor(iLim * 100.0)));
    iqMinLbl->setText(u"-%1 A"_s.arg(iLim, 0, 'f', 1));
    iqMaxLbl->setText(u"+%1 A"_s.arg(iLim, 0, 'f', 1));
    for (const auto& pair : iqPresetBtns)
      pair.second->setVisible(std::abs(pair.first) <= iLim + 1e-4);

    const int pp = activePolePairs();
    if (olUnit == SpeedUnit::Rpm) {
      olSpeedSpin->setRange(30.0, 3000.0);
      olSpeedSpin->setSingleStep(30.0);
      olSpeedSpin->setDecimals(4);
      olSpeedSlider->setRange(30, 3000);
      olSpeedUnitLbl->setText(u"RPM"_s);
    } else if (olUnit == SpeedUnit::Hz) {
      olSpeedSpin->setRange(1.0, 50.0 * pp);
      olSpeedSpin->setSingleStep(1.0);
      olSpeedSpin->setDecimals(4);
      olSpeedSlider->setRange(1, 50 * pp);
      olSpeedUnitLbl->setText(u"eHz"_s);
    } else {
      olSpeedSpin->setRange(0.5, 50.0);
      olSpeedSpin->setSingleStep(0.5);
      olSpeedSpin->setDecimals(4);
      olSpeedSlider->setRange(5, 500);
      olSpeedUnitLbl->setText(u"rev/s"_s);
    }
    olSpeedSpin->setValue(speedToUnit(olSpeedRps, olUnit));

    const double maxSpd = appliedValue(u"velocity_limit_turns_s"_s, 20.0);
    const double minSpd = deviceCascade() ? 0.0 : std::min(0.2, maxSpd);
    if (velUnit == SpeedUnit::Rpm) {
      velSpeedSpin->setRange(minSpd * 60.0, maxSpd * 60.0);
      velSpeedSpin->setSingleStep(30.0);
      velSpeedSpin->setDecimals(4);
      velSpeedSlider->setRange(int(std::ceil(minSpd * 60.0)),
                               int(std::floor(maxSpd * 60.0)));
      velUnitLbl->setText(u"RPM"_s);
    } else {
      velSpeedSpin->setRange(minSpd, maxSpd);
      velSpeedSpin->setSingleStep(0.5);
      velSpeedSpin->setDecimals(4);
      velSpeedSlider->setRange(int(std::ceil(minSpd * 10.0)),
                               int(std::floor(maxSpd * 10.0)));
      velUnitLbl->setText(u"rev/s"_s);
    }
    velSpeedSpin->setValue(std::clamp(speedToUnit(velSpeedRps, velUnit),
                                      velSpeedSpin->minimum(),
                                      velSpeedSpin->maximum()));
    velSpeedRps = speedRpsFromUnit(velSpeedSpin->value(), velUnit);

    if (impSliders[4]) {
      const double ffBound =
          std::clamp(appliedValue(u"torque_limit_nm"_s, 0.6), 0.1, 5.0);
      const int tickMax = int(std::floor(ffBound * 1000.0));
      impSliders[4]->setRange(-tickMax, tickMax);
    }

    syncingControls = false;
    syncSlidersFromState();
  }

  void refreshParamBadges() {
    const auto activeKeys = activeParamKeys();
    const bool hasDirty = !dirtyValues(activeKeys).isEmpty();
    const bool inlineWrite = inlineWriteFeedback(activeKeys);
    const auto refreshBadge = [this](QLabel* badge, const QStringList& keys,
                                     bool dirty, bool writeHere) {
      badge->setText(parameterReadbackLabel(keys, dirty, writeHere));
      const bool attention =
          dirty || (writeHere && !writeConfirmed && !writeMessage.isEmpty());
      if (badge->property("dirty") != attention) {
        badge->setProperty("dirty", attention);
        badge->style()->unpolish(badge);
        badge->style()->polish(badge);
      }
      badge->setToolTip(writeHere ? writeMessage : QString{});
    };
    refreshBadge(paramsSyncLbl, activeKeys, hasDirty, inlineWrite);

    QStringList benchKeys;
    for (const auto& s : kBenchSpecs) benchKeys << QString::fromLatin1(s.key);
    const bool benchDirty = !dirtyValues(benchKeys).isEmpty();
    refreshBadge(dialogSyncLbl, benchKeys, benchDirty, writeFromBench);
    const auto benchError =
        writeFromBench && !writeConfirmed ? writeMessage : QString{};
    dialogNote->setFullText(
        benchError.isEmpty()
            ? u"停机状态下可写入 RAM 调参；停机斜坡与看门狗为固件保护项。"_s
            : benchError);
    if (!inlineWrite && !writeConfirmed && !writeMessage.isEmpty() &&
        progressLbl->fullText() == writeMessage)
      progressLbl->setFullText({});
    dialogApplyBtn->setEnabled(canEditRam() && benchDirty);

    const bool lockAllParams = !canEditRam();
    const bool anyDirty = hasDirty || benchDirty;
    applyParamsBtn->setEnabled(!lockAllParams && hasDirty);
    resetParamsBtn->setEnabled(!lockAllParams);
    saveFlashBtn->setEnabled(!lockAllParams && !anyDirty);
    saveFlashBtn->setToolTip(
        anyDirty ? u"存在待写入 RAM 的修改，请先写入 RAM 后再保存到 Flash。"_s
                 : u"将当前设备 RAM 的全部配置和补偿表保存到 Flash。"_s);
    const bool velDirect = mode == guide::SpinMode::Outer &&
                           outerCmd == guide::SpinOuterCmd::Velocity;
    for (const auto& w : paramWidgets) {
      const QString key = QString::fromLatin1(w.spec.key);
      const bool cellLocked =
          lockAllParams ||
          (velDirect && (key == u"cascade_position_kp"_s ||
                         key == u"trajectory_velocity_turns_s"_s));
      w.spin->setEnabled(!cellLocked);
      if (w.ctrlFrame && w.ctrlFrame->property("disabledCell") != cellLocked) {
        w.ctrlFrame->setProperty("disabledCell", cellLocked);
        w.ctrlFrame->style()->unpolish(w.ctrlFrame);
        w.ctrlFrame->style()->polish(w.ctrlFrame);
      }
    }
    for (const auto& w : dialogParamWidgets) {
      w.spin->setEnabled(!lockAllParams);
      if (w.ctrlFrame &&
          w.ctrlFrame->property("disabledCell") != lockAllParams) {
        w.ctrlFrame->setProperty("disabledCell", lockAllParams);
        w.ctrlFrame->style()->unpolish(w.ctrlFrame);
        w.ctrlFrame->style()->polish(w.ctrlFrame);
      }
    }
    for (auto* b : ffButtons) b->setEnabled(!lockAllParams);

    const double vbus = appliedValue(u"bus_voltage_v"_s, 12.4);
    const double iLim = appliedValue(u"current_limit_a"_s, 2.0);
    const double iTrip = appliedValue(u"trip_current_a"_s, 3.0);
    const double kt = appliedValue(u"torque_constant_nm_per_a"_s, 0.12);
    const QString suffix = benchDirty ? u"（待写入）"_s : QString{};
    if (mode == guide::SpinMode::Current) {
      benchSummaryLbl->setText(
          u"台架 %1 V · 跳闸 %2 A · %3 pp%4"_s.arg(vbus, 0, 'f', 1)
              .arg(iTrip, 0, 'f', 1)
              .arg(activePolePairs())
              .arg(suffix));
    } else {
      benchSummaryLbl->setText(
          u"台架 %1 V · 限流 %2 A · 跳闸 %3 A · %4 pp · Kt %5 N·m/A%6"_s
              .arg(vbus, 0, 'f', 1)
              .arg(iLim, 0, 'f', 1)
              .arg(iTrip, 0, 'f', 1)
              .arg(activePolePairs())
              .arg(QString::number(kt, 'g', 4))
              .arg(suffix));
    }
    limitMetaLbl->setText(u"%1 A 限流 / %2 A 跳闸"_s.arg(
        QString::number(iLim, 'g', 4), QString::number(iTrip, 'g', 4)));
    readonlyRampLbl->setText(
        u"%1 A/s"_s.arg(appliedValue(u"stop_ramp_a_s"_s, 1.0), 0, 'f', 1));
    readonlyWatchdogLbl->setText(u"%1 ms"_s.arg(
        int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0)))));
  }

  void refreshBanner(const guide::ImpedanceValidation* preImp = nullptr) {
    blockerActionId.clear();
    QString tone = u"info"_s;
    QString msg;
    QString actLabel;

    if (unknownOut) {
      tone = u"danger"_s;
      msg = u"历史输出状态未知：请独立断电并在状态核对后人工恢复。"_s;
    } else if (!connAvailable) {
      tone = u"warning"_s;
      msg = u"尚未连接设备 请在上方连接串口或 CAN，或切换到「模拟」"_s;
    } else if (phase == guide::SpinPhase::Uncertain) {
      tone = u"warning"_s;
      msg = phaseDetail.isEmpty()
                ? u"指令或停机确认超时，输出状态未知，请读取状态或急停。"_s
                : phaseDetail;
      blockerActionId = u"reprobe"_s;
      actLabel = u"读取状态"_s;
    } else if (statusFaulted()) {
      tone = u"danger"_s;
      msg = phaseDetail.isEmpty()
                ? u"设备故障锁存，排查异常后可点击清除故障。"_s
                : phaseDetail;
      blockerActionId = u"clear-fault"_s;
      actLabel = u"清除故障"_s;
    } else if (isRemoteActive()) {
      msg = u"检测到远端正在控制输出：当前仅可监视遥测或触发急停。"_s;
    } else if (extBusy && !quietOperation) {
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
    } else if (mode != guide::SpinMode::OpenLoop && closedLoopBlocked(preImp)) {
      tone = u"warning"_s;
      const auto action = isImpedanceView() ? u"impedance"_s
                                            : (mode == guide::SpinMode::Current
                                                   ? u"current"_s
                                                   : u"position"_s);
      const auto entry = readinessReply.value(action).toObject();
      const bool fwHasReady = !entry.isEmpty() && entry.contains(u"ready"_s) &&
                              entry.value(u"ready"_s).isBool();
      const bool fwBlocked = fwHasReady && !entry.value(u"ready"_s).toBool();
      const QString reason =
          fwBlocked ? entry.value(u"reason"_s).toString() : QString{};
      const bool canTryOpen =
          reason == u"commutation"_s || reason == u"phase_resistance"_s ||
          reason == u"phase_inductance"_s || reason == u"encoder_sample"_s;
      const bool calibMissing =
          canTryOpen || !encoderValid() ||
          (appliedParams.contains(u"commutation_calibrated"_s) &&
           appliedParams.value(u"commutation_calibrated"_s).toInt() == 0);

      if (calibMissing) {
        msg =
            reason.isEmpty()
                ? (!encoderValid()
                       ? u"无编码器反馈：请查看设备详情，核对编码器采样状态。"_s
                       : u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s)
                : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
        blockerActionId = canTryOpen ? u"switch-open"_s : u"details"_s;
        actLabel = canTryOpen ? u"切到开环"_s : u"查看详情"_s;
      } else if (isImpedanceView()) {
        if (fwBlocked && reason == u"position_reference"_s) {
          msg =
              u"未建立机械参考 · 阻抗启动前须在空闲关桥态设置机械参考（reference）。"_s;
          blockerActionId = u"imp-set-ref"_s;
          actLabel = u"当前位置设 0 rad"_s;
        } else if (fwBlocked && !IsImpParamReason(reason) &&
                   reason != u"ready"_s) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
          blockerActionId = u"details"_s;
          actLabel = u"查看详情"_s;
        } else {
          bool missingKt = false;
          const QStringList missing =
              (fwBlocked || !fwHasReady)
                  ? collectImpedanceMissingParams(
                        IsImpParamReason(reason) ? reason : QString{},
                        missingKt)
                  : QStringList{};
          if (!missing.isEmpty()) {
            msg = u"未就绪：缺 %1 项 · 阻抗需配置 %2，与位置/速度增益无关。"_s
                      .arg(missing.size())
                      .arg(missing.join(u"、"_s));
            if (missingKt) {
              blockerActionId = u"open-bench"_s;
              actLabel = u"台架参数…"_s;
            }
          } else {
            const auto impVal = preImp ? *preImp : currentImpedanceValidation();
            if (!impVal.ok) {
              tone = u"danger"_s;
              msg = u"设定预检未通过：%1（不发送本条指令，保持上一合法目标）"_s
                        .arg(impVal.message);
            } else if (!reason.isEmpty()) {
              msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
              blockerActionId = u"details"_s;
              actLabel = u"查看详情"_s;
            }
          }
        }
      } else if (mode == guide::SpinMode::Outer && outerViewMismatch()) {
        const QString currentLabel = deviceCascade() ? u"串联"_s : u"单环"_s;
        const QString targetLabel =
            effectiveOuterView() == OuterView::Cascade ? u"串联"_s : u"单环"_s;
        msg = u"设备当前使用%1 · 切换会重配轴控制器，原有机械参考失效。"_s.arg(
            currentLabel);
        blockerActionId = u"switch-controller"_s;
        actLabel = u"切换到%1"_s.arg(targetLabel);
      } else if (mode == guide::SpinMode::Outer && fwBlocked &&
                 !IsOuterParamReason(reason)) {
        msg = reason.isEmpty()
                  ? u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s
                  : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
        blockerActionId = u"details"_s;
        actLabel = u"查看详情"_s;
      } else if (mode == guide::SpinMode::Outer) {
        bool missingKt = false;
        const QStringList missing =
            (fwBlocked || !fwHasReady)
                ? collectOuterMissingParams(
                      deviceCascade(), outerCmd,
                      IsOuterParamReason(reason) ? reason : QString{},
                      missingKt)
                : QStringList{};
        if (!missing.isEmpty()) {
          msg = u"未就绪：缺 %1 项 · 需配置 %2，再写入 RAM。"_s
                    .arg(missing.size())
                    .arg(missing.join(u"、"_s));
          if (missingKt) {
            blockerActionId = u"open-bench"_s;
            actLabel = u"台架参数…"_s;
          }
        } else if (isCurveModeActive()) {
          const QString cb = curveBlockerReason();
          const auto curveVal = currentCurveValidation();
          if (cb == u"trajectory_velocity_turns_s"_s && curveVal.ok) {
            msg =
                u"未就绪：移动限速 · 串联位移的移动限速须大于 0，且低于超速保护阈值。"_s;
          } else if (!curveVal.ok && cb != curveVal.code) {
            msg = u"未就绪：%1"_s.arg(ReadinessMessage(cb));
          } else if (!curveVal.ok) {
            tone = u"danger"_s;
            msg = u"设定预检未通过：%1"_s.arg(curveVal.message);
          } else if (!cb.isEmpty()) {
            msg = u"未就绪：%1"_s.arg(ReadinessMessage(cb));
          } else if (!reason.isEmpty()) {
            msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
            blockerActionId = u"details"_s;
            actLabel = u"查看详情"_s;
          } else {
            msg = u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s;
            blockerActionId = u"details"_s;
            actLabel = u"查看详情"_s;
          }
        } else {
          const QString cb = cascadeBlocker(outerCmd);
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
            blockerActionId = u"details"_s;
            actLabel = u"查看详情"_s;
          } else {
            msg = u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s;
            blockerActionId = u"details"_s;
            actLabel = u"查看详情"_s;
          }
        }
      } else {
        msg = reason.isEmpty()
                  ? u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s
                  : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
        blockerActionId = u"details"_s;
        actLabel = u"查看详情"_s;
      }
    } else if (phase == guide::SpinPhase::Stopping) {
      tone = u"info"_s;
      msg = phaseDetail.isEmpty() ? u"正在停机并确认关桥…"_s : phaseDetail;
    } else if (mode == guide::SpinMode::OpenLoop && !encoderValid()) {
      tone = u"info"_s;
      msg = u"无编码器反馈：开环电压矢量仍可正常运行，仅转速与位置波形留空。"_s;
    }

    if (msg.isEmpty()) {
      banner->hide();
      return;
    }
    if (banner->property("tone") != tone) {
      banner->setProperty("tone", tone);
      banner->style()->unpolish(banner);
      banner->style()->polish(banner);
    }
    bannerText->setText(msg);
    bannerActionBtn->setVisible(!actLabel.isEmpty());
    bannerActionBtn->setText(actLabel);
    bannerActionBtn->setEnabled(
        blockerActionId != u"clear-fault"_s ||
        (!isBusy() && !extBusy && !writePending && !isRemoteActive() &&
         (isSimulation || device::hasConfirmedProtection(statusReply)) &&
         !TruthFlag(statusReply, u"pwm"_s) &&
         !TruthFlag(statusReply, u"armed"_s)));
    banner->show();
  }

  void refreshButtons(const guide::ImpedanceValidation* preImp = nullptr) {
    const bool busy = isBusy();
    const bool locked = !connAvailable || extBusy || writePending ||
                        unknownOut || isRemoteActive();

    for (auto* b : modeGroup->buttons()) b->setEnabled(!busy && !locked);
    outerCascadeBtn->setEnabled(!busy && !locked && supportsCascade());
    outerSingleBtn->setEnabled(!busy && !locked);
    outerImpedanceBtn->setEnabled(!busy && !locked);
    durTimedBtn->setEnabled(!busy && !locked);
    durContBtn->setEnabled(!busy && !locked);
    durationSpin->setEnabled(!busy && !locked &&
                             durationMode == guide::SpinDurationMode::Timed);
    durationSpin->setVisible(durationMode == guide::SpinDurationMode::Timed);
    durationUnitLbl->setVisible(durationMode == guide::SpinDurationMode::Timed);
    contHeartbeatLbl->setVisible(durationMode ==
                                 guide::SpinDurationMode::Continuous);

    const bool showSharedExcite = mode != guide::SpinMode::Outer;
    if (durExciteLabel) durExciteLabel->setVisible(showSharedExcite);
    exciteConstBtn->setVisible(showSharedExcite);
    exciteStepBtn->setVisible(showSharedExcite);
    {
      const QSignalBlocker b(exciteGroup);
      (excitation == guide::SpinExcitation::Step ? exciteStepBtn
                                                 : exciteConstBtn)
          ->setChecked(true);
    }
    exciteConstBtn->setEnabled(!busy && !locked);
    exciteStepBtn->setEnabled(!busy && !locked);
    stepPeriodBtn->setVisible(showSharedExcite &&
                              excitation == guide::SpinExcitation::Step);
    stepPeriodBtn->setEnabled(!busy && !locked);
    stepPeriodBtn->setText(u"%1s"_s.arg(stepPeriodSec, 0, 'f', 0));

    const int outerExIdx = excitation == guide::SpinExcitation::Step       ? 1
                           : excitation == guide::SpinExcitation::Sine     ? 2
                           : excitation == guide::SpinExcitation::Triangle ? 3
                           : excitation == guide::SpinExcitation::Chirp    ? 4
                                                                           : 0;
    {
      const QSignalBlocker b(outerExciteGroup);
      if (auto* eb = outerExciteGroup->button(outerExIdx)) eb->setChecked(true);
    }
    for (auto* eb : outerExciteBtns) {
      if (eb) eb->setEnabled(!busy && !locked);
    }
    outerStepPeriodBtn->setVisible(excitation == guide::SpinExcitation::Step);
    outerStepPeriodBtn->setEnabled(!busy && !locked);
    outerStepPeriodBtn->setText(u"%1s"_s.arg(stepPeriodSec, 0, 'f', 0));

    const bool targetLocked = phase == guide::SpinPhase::Stopping || locked;
    olVoltageSpin->setEnabled(!targetLocked);
    olVoltageSlider->setEnabled(!targetLocked);
    for (const auto& p : olVPresetBtns) {
      const double vbus = std::max(6.0, appliedValue(u"bus_voltage_v"_s, 12.4));
      const double minDuty =
          std::clamp(appliedValue(u"min_duty"_s, 0.15), 0.0001, 0.49);
      p.second->setEnabled(
          !targetLocked &&
          p.first <= (1.0 - 2.0 * minDuty) * vbus / std::sqrt(3.0) + 1e-4);
    }
    olDirBtn->setEnabled(!targetLocked);
    olSpeedSpin->setEnabled(!targetLocked);
    olSpeedSlider->setEnabled(!targetLocked);
    iqSpin->setEnabled(!targetLocked);
    iqSlider->setEnabled(!targetLocked);
    for (const auto& p : iqPresetBtns) p.second->setEnabled(!targetLocked);

    const bool outerPos = outerCmd == guide::SpinOuterCmd::Position;
    const bool running = phase == guide::SpinPhase::Running;
    const bool isCurve = isCurveModeActive();
    if (refSoftStartNote) {
      refSoftStartNote->setVisible(mode == guide::SpinMode::Outer && isCurve);
    }
    refFfBtn->setVisible(isCurve);
    refFfBtn->setEnabled(isCurve && !locked &&
                         phase != guide::SpinPhase::Stopping);
    outerPosBtn->setEnabled(
        !targetLocked &&
        (!running ||
         (!isCurve &&
          cascadeBlocker(guide::SpinOuterCmd::Position).isEmpty())));
    outerVelBtn->setEnabled(
        !targetLocked &&
        (!running ||
         (!isCurve &&
          cascadeBlocker(guide::SpinOuterCmd::Velocity).isEmpty())));
    posMoveSpin->setVisible(!isCurve && outerPos);
    posMoveUnitLbl->setVisible(!isCurve && outerPos);
    sendMoveBtn->setVisible(!isCurve && outerPos &&
                            phase == guide::SpinPhase::Running);
    posMoveSpin->setEnabled(!targetLocked);
    posMoveSlider->setEnabled(!targetLocked);
    sendMoveBtn->setEnabled(!isCurve && phase == guide::SpinPhase::Running &&
                            outerPos);

    velRpsBtn->setVisible(!isCurve && !outerPos);
    velRpmBtn->setVisible(!isCurve && !outerPos);
    velDirBtn->setVisible(!isCurve && !outerPos);
    velSpeedSpin->setVisible(!isCurve && !outerPos);
    velUnitLbl->setVisible(!isCurve && !outerPos);
    velDirBtn->setEnabled(!targetLocked);
    velSpeedSpin->setEnabled(!targetLocked);
    velSpeedSlider->setEnabled(!targetLocked);
    if (refPresetRow) refPresetRow->setVisible(isCurve);
    for (int i = 0; i < 3; ++i) {
      if (refPresetBtns[i]) refPresetBtns[i]->setEnabled(!busy && !locked);
    }
    for (auto& rf : refFields) {
      if (rf.spin) rf.spin->setEnabled(!busy && !locked);
      if (rf.slider) rf.slider->setEnabled(!busy && !locked);
      if (rf.ctrlFrame)
        PolishProp(rf.ctrlFrame, "disabledCell", busy || locked);
    }
    QWidget* prevOuterInput = outerInputStack->currentWidget();
    outerInputStack->setCurrentIndex(isCurve ? 2 : (outerPos ? 0 : 1));
    if (outerInputStack->currentWidget() != prevOuterInput) {
      if (outerInputStack->layout()) outerInputStack->layout()->invalidate();
      outerInputStack->updateGeometry();
    }

    for (auto* b : impPresetBtns) {
      if (b) b->setEnabled(!targetLocked);
    }
    if (impAlignBtn) impAlignBtn->setEnabled(!targetLocked);
    if (impPokeBtn) {
      impPokeBtn->setVisible(isImpedanceView() && isSimulation);
      impPokeBtn->setEnabled(isSimulation && running && !locked);
    }
    for (int i = 0; i < int(kImpFieldSpecs.size()); ++i) {
      if (impSpins[i]) impSpins[i]->setEnabled(!targetLocked);
      if (impSliders[i]) impSliders[i]->setEnabled(!targetLocked);
      if (impCtrlFrames[i])
        PolishProp(impCtrlFrames[i], "disabledCell", targetLocked);
    }
    for (auto* b : impHzGroup->buttons()) b->setEnabled(!targetLocked);
    impExciteConstBtn->setEnabled(!busy && !locked);
    impExciteStepBtn->setEnabled(!busy && !locked);
    impStepPeriodBtn->setEnabled(!busy && !locked);

    refreshStartButtonState(preImp);
  }

  void refreshStartButtonState(
      const guide::ImpedanceValidation* preImp = nullptr) {
    const bool busy = isBusy();
    const bool locked = !connAvailable || extBusy || writePending ||
                        unknownOut || isRemoteActive();
    const bool statusBlocksStart =
        !isSimulation && (!device::hasConfirmedProtection(statusReply) ||
                          TruthFlag(statusReply, u"pwm"_s) ||
                          TruthFlag(statusReply, u"armed"_s));
    const bool blocked = busy || locked || statusUnknown() || statusFaulted() ||
                         statusBlocksStart || closedLoopBlocked(preImp) ||
                         openLoopUnsupported() || impedanceUnsupported() ||
                         curveUnsupported() || outerViewMismatch();
    confirmCheck->setEnabled(!busy && !locked);
    startBtn->setEnabled(!blocked && confirmCheck->isChecked());
    stopBtn->setEnabled(phase == guide::SpinPhase::Running);
    estopBtn->setEnabled(connAvailable || phase == guide::SpinPhase::Running ||
                         phase == guide::SpinPhase::Stopping);
  }

  void refreshOuterFields() {
    const OuterView view = effectiveOuterView();
    const bool cascade = view == OuterView::Cascade;
    const bool imp = view == OuterView::Impedance;
    const bool liveCascade = deviceCascade();
    {
      const QSignalBlocker b(outerViewGroup);
      outerCascadeBtn->setChecked(cascade);
      outerSingleBtn->setChecked(view == OuterView::Single);
      outerImpedanceBtn->setChecked(imp);
    }
    outerImplTrack->setVisible(mode == guide::SpinMode::Outer);
    modeTag->setVisible(mode != guide::SpinMode::Outer);
    const bool showLiveDot = supportsCascade();
    outerCascadeBtn->setIcon(showLiveDot && liveCascade ? liveDotIcon
                                                        : QIcon{});
    outerSingleBtn->setIcon(showLiveDot && !liveCascade ? liveDotIcon
                                                        : QIcon{});
    outerCascadeBtn->setToolTip(showLiveDot && liveCascade ? u"设备当前生效"_s
                                                           : QString{});
    outerSingleBtn->setToolTip(showLiveDot && !liveCascade ? u"设备当前生效"_s
                                                           : QString{});

    const bool single = view == OuterView::Single;
    const bool shared = !imp;
    const bool velDirect = cascade && outerCmd == guide::SpinOuterCmd::Velocity;
    const bool layoutChanged = cascadeVelGroup->isHidden() == cascade ||
                               singlePidGroup->isHidden() == single ||
                               sharedOuterGroup->isHidden() == shared ||
                               cascadePosNote->isHidden() == velDirect;
    cascadeVelGroup->setVisible(cascade);
    cascadePosGroup->setVisible(cascade);
    singlePidGroup->setVisible(single);
    sharedOuterGroup->setVisible(shared);
    cascadePosNote->setVisible(velDirect);
    const bool inactiveChanged =
        cascadePosGroup->property("inactive") != velDirect;
    if (!layoutChanged && !inactiveChanged) return;
    if (inactiveChanged) {
      PolishProp(cascadePosGroup, "inactive", velDirect);
      if (auto* title =
              cascadePosGroup->findChild<QLabel*>(u"spinParamGroupTitle"_s)) {
        title->style()->unpolish(title);
        title->style()->polish(title);
      }
    }
    // 隐藏状态下切换分组可见性不会自动逐级向上失效尺寸缓存，须显式重算外环页布局。
    for (QWidget* w :
         {outerParamPage, impParamPage, static_cast<QWidget*>(outerInputStack),
          static_cast<QWidget*>(targetStack),
          static_cast<QWidget*>(paramsStack), paramsStack->parentWidget(),
          static_cast<QWidget*>(ctrlCard)}) {
      if (!w) continue;
      if (w->layout()) w->layout()->invalidate();
      w->updateGeometry();
    }
  }

  void refreshOpenLoopTargetLabels() {
    olDirBtn->setText(olDir > 0 ? u"正转"_s : u"反转"_s);
    const int pp = activePolePairs();
    const double sRps = olDir * olSpeedRps;
    olEquivLabel->setText(
        u"= %1 rev/s · %2 RPM · %3 eHz（%4 pp）"_s.arg(FormatSigned(sRps, 1))
            .arg(int(std::lround(sRps * 60.0)))
            .arg(FormatSigned(sRps * pp, 1))
            .arg(pp));
  }

  void refreshVelocityTargetLabels() {
    velDirBtn->setText(velDir > 0 ? u"正转"_s : u"反转"_s);
    velEquivLabel->setText(
        u"= %1 rev/s · %2 RPM（超速保护阈值 %3 rev/s）"_s
            .arg(FormatSigned(velDir * velSpeedRps, 1))
            .arg(int(std::lround(velDir * velSpeedRps * 60.0)))
            .arg(appliedValue(u"velocity_limit_turns_s"_s, 20.0), 0, 'f', 1));
  }

  void refreshOperationalUi(
      const guide::ImpedanceValidation* preImp = nullptr) {
    refreshBanner(preImp);
    refreshProtection();
    refreshParamBadges();
    refreshButtons(preImp);
  }

  void updateImpFeedbackBar(const guide::ImpedanceValidation& val) {
    if (!impFeedbackBar) return;
    impFeedbackBar->setVisible(isImpedanceView());
    if (!isImpedanceView()) return;

    const bool hasLive = hasLatestTelemetry && latestTelemetry.isImpedance;
    const QString transportText =
        isSimulation
            ? u"演练 · 5 Hz 仿真"_s
            : (linkText.startsWith(u"CAN"_s)
                   ? u"CAN ISO-TP · %1Hz"_s.arg(impRenewHz)
                   : (activeSampleRateHz >= 200
                          ? u"921600 · stream %1Hz"_s.arg(activeSampleRateHz)
                          : u"921600 · %1Hz 问答"_s.arg(impRenewHz)));
    impFbTransportLbl->setText(transportText);

    const bool accepted = hasLive ? latestTelemetry.impedance.accepted : val.ok;
    const bool qOk =
        hasLive ? latestTelemetry.impedance.qValid : encoderValid();
    const bool wOk =
        hasLive ? latestTelemetry.impedance.omegaValid : encoderValid();
    const bool iqOk = hasLive ? latestTelemetry.impedance.iqValid : true;

    impFbAcceptPill->setText(accepted ? u"ok=true"_s : u"ok=false 拒收"_s);
    PolishProp(impFbAcceptPill, "tone", accepted ? u"ok"_s : u"danger"_s);
    impFbQValidPill->setText(qOk ? u"q 有效"_s : u"q 无效"_s);
    PolishProp(impFbQValidPill, "tone", qOk ? u"ok"_s : u"warn"_s);
    impFbWValidPill->setText(wOk ? u"ω 有效"_s : u"ω 无效"_s);
    PolishProp(impFbWValidPill, "tone", wOk ? u"ok"_s : u"warn"_s);
    impFbIqValidPill->setText(iqOk ? u"Iq 有效"_s : u"Iq 无效"_s);
    PolishProp(impFbIqValidPill, "tone", iqOk ? u"ok"_s : u"warn"_s);

    const double kt =
        std::max(0.01, appliedValue(u"torque_constant_nm_per_a"_s, 0.12));
    const double cmdTau = hasLive ? latestTelemetry.impedance.commandTorqueNm
                                  : (val.ok ? val.predictedTorqueNm : 0.0);
    const double measTau = hasLive ? latestTelemetry.iqA * kt : 0.0;
    impFbTorqueLbl->setText(u"τ_cmd %1 · Kt·Iq %2 N·m"_s.arg(
        FormatSigned(cmdTau, 3), FormatSigned(measTau, 3)));
  }

  void refreshImpedanceUi(const guide::ImpedanceValidation* preImp = nullptr) {
    const auto val = preImp ? *preImp : currentImpedanceValidation();
    for (int i = 0; i < int(kImpPresets.size()); ++i) {
      if (impPresetBtns[i]) {
        PolishProp(impPresetBtns[i], "impActive",
                   QString::fromLatin1(kImpPresets[i].id) == impPresetId);
      }
    }
    for (int i = 0; i < int(kImpFieldSpecs.size()); ++i) {
      const auto& spec = kImpFieldSpecs[i];
      const bool negative = !spec.signedField && impSpins[i]->value() < 0.0;
      const bool fieldErr =
          !val.ok && val.field == QString::fromLatin1(spec.key);
      PolishProp(impCells[i], "invalid", negative || fieldErr);
      const QString badge =
          negative ? u"→负值"_s : (fieldErr ? u"→超限"_s : QString{});
      impQuants[i]->setText(badge);
      impQuants[i]->setVisible(!badge.isEmpty());
    }
    if (val.ok) {
      impPredTorqueLbl->setText(
          u"τ %1 N·m"_s.arg(FormatSigned(val.predictedTorqueNm, 3)));
      impPredIqLbl->setText(
          u"Iq_cmd %1 A"_s.arg(FormatSigned(val.predictedIqA, 2)));
    } else {
      impPredTorqueLbl->setText(u"设定超限"_s);
      impPredIqLbl->setText(u"不下发 · 保持上值"_s);
    }
    const bool isCanLink = linkText.startsWith(u"CAN"_s);
    impWireProtoLbl->setText(isCanLink ? u"CAN"_s : u"UART"_s);
    impWireTextLbl->setText(val.wireText);
    impWireTextLbl->setToolTip(val.wireText);
    impWirePillLbl->setText(
        val.ok ? (val.torqueClamped ? u"预检通过 · 已限幅"_s : u"合法可发"_s)
               : u"拦截 · 保留上值"_s);
    PolishProp(
        impWirePillLbl, "tone",
        val.ok ? (val.torqueClamped ? u"warn"_s : u"ok"_s) : u"danger"_s);
    {
      const QSignalBlocker b(impHzGroup);
      if (auto* hb = impHzGroup->button(impRenewHz)) hb->setChecked(true);
    }
    {
      const QSignalBlocker b(impExciteGroup);
      (excitation == guide::SpinExcitation::Step ? impExciteStepBtn
                                                 : impExciteConstBtn)
          ->setChecked(true);
    }
    impStepPeriodBtn->setVisible(excitation == guide::SpinExcitation::Step);
    impStepPeriodBtn->setText(u"%1s"_s.arg(stepPeriodSec, 0, 'f', 0));

    const int timeoutMs = std::max(
        50, int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
    if (phase == guide::SpinPhase::Running && hasLatestTelemetry &&
        latestTelemetry.isImpedance) {
      impWatchdogLbl->setText(
          u"余量 %1ms"_s.arg(latestTelemetry.impedance.watchdogRemainMs));
    } else {
      impWatchdogLbl->setText(u"超时 %1ms"_s.arg(timeoutMs));
    }
    updateImpFeedbackBar(val);
  }

  struct RefFieldMeta {
    RefFieldRole role;
    const char16_t* label;
    const char16_t* unit;
    double minVal;
    double maxVal;
    double step;
    int decimals;
    double sliderMin;
    double sliderMax;
    double sliderScale;
  };

  static RefFieldMeta refFieldMeta(RefFieldRole role, double hardVelLim) {
    const double velSMax =
        std::max(15.0, std::min(30.0, hardVelLim > 0.0 ? hardVelLim : 15.0));
    switch (role) {
      case RefFieldRole::PosAmp:
        return {role, u"幅值 ±A", u"rev", 0.0, 1000.0,
                0.05, 2,          0.05,   3.0, 100.0};
      case RefFieldRole::VelAmp:
        return {role, u"幅值 ±A", u"rev/s", 0.0,     100.0,
                0.2,  2,          0.2,      velSMax, 10.0};
      case RefFieldRole::Freq:
        return {role, u"频率 f", u"Hz", 0.0, 20.0, 0.05, 2, 0.05, 5.0, 20.0};
      case RefFieldRole::ChirpStart:
        return {role, u"起频", u"Hz", 0.0, 20.0, 0.05, 2, 0.05, 3.0, 20.0};
      case RefFieldRole::ChirpEnd:
        return {role, u"止频", u"Hz", 0.0, 20.0, 0.1, 2, 0.2, 10.0, 10.0};
      case RefFieldRole::VelBias:
        return {role, u"偏置", u"rev/s", -100.0,  100.0,
                0.2,  2,       -velSMax, velSMax, 10.0};
      case RefFieldRole::None:
      default:
        return {
            RefFieldRole::None, u"", u"", 0.0, 1.0, 0.1, 2, 0.0, 10.0, 10.0};
    }
  }

  double refFieldValue(RefFieldRole role) const {
    switch (role) {
      case RefFieldRole::PosAmp:
        return refCurve.posAmpTurns;
      case RefFieldRole::VelAmp:
        return refCurve.velAmpRps;
      case RefFieldRole::Freq:
        return refCurve.freqHz;
      case RefFieldRole::ChirpStart:
        return refCurve.chirpStartHz;
      case RefFieldRole::ChirpEnd:
        return refCurve.chirpEndHz;
      case RefFieldRole::VelBias:
        return refCurve.velBiasRps;
      case RefFieldRole::None:
        return 0.0;
    }
    return 0.0;
  }

  void syncRefCurveUi(bool syncMetadata = true) {
    if (!refCurveBody) return;
    const auto kind = guide::curveKindFromExcitation(excitation)
                          .value_or(guide::RefCurveKind::Sine);
    const bool isVel = outerCmd == guide::SpinOuterCmd::Velocity;
    const bool isChirp = kind == guide::RefCurveKind::Chirp;
    std::array<RefFieldRole, 4> roles{
        RefFieldRole::None,
        RefFieldRole::None,
        RefFieldRole::None,
        RefFieldRole::None,
    };
    int count = 0;
    if (syncMetadata) {
      if (isChirp && isVel) {
        roles = {RefFieldRole::VelAmp, RefFieldRole::ChirpStart,
                 RefFieldRole::ChirpEnd, RefFieldRole::VelBias};
        count = 4;
      } else if (isChirp) {
        roles = {RefFieldRole::PosAmp, RefFieldRole::ChirpStart,
                 RefFieldRole::ChirpEnd, RefFieldRole::None};
        count = 3;
      } else if (isVel) {
        roles = {RefFieldRole::VelAmp, RefFieldRole::Freq,
                 RefFieldRole::VelBias, RefFieldRole::None};
        count = 3;
      } else {
        roles = {RefFieldRole::PosAmp, RefFieldRole::Freq, RefFieldRole::None,
                 RefFieldRole::None};
        count = 2;
      }
    }

    const auto val =
        guide::validateRefCurve(kind, isVel, appliedParams, deviceCascade(),
                                durationSpin->value(), refCurve);
    const double hardVel =
        syncMetadata ? appliedValue(u"velocity_limit_turns_s"_s, 20.0) : 0.0;
    const bool wasSyncing = syncingControls;
    if (syncMetadata) syncingControls = true;
    for (int i = 0; i < 4; ++i) {
      RefFieldWidgets& rf = refFields[i];
      if (syncMetadata) {
        const bool active = i < count;
        rf.cell->setVisible(active);
        rf.role = active ? roles[i] : RefFieldRole::None;
        rf.spin->setObjectName(
            QString::fromLatin1(RefFieldSpinObjectName(rf.role, i)));
        if (!active) {
          PolishProp(rf.cell, "invalid", false);
          rf.quant->hide();
          continue;
        }
        const RefFieldMeta meta = refFieldMeta(rf.role, hardVel);
        rf.sliderScale = meta.sliderScale;
        rf.title->setText(QString::fromUtf16(meta.label));
        rf.unit->setText(QString::fromUtf16(meta.unit));
        {
          const QSignalBlocker bSpin(rf.spin);
          rf.spin->setDecimals(meta.decimals);
          rf.spin->setRange(meta.minVal, meta.maxVal);
          rf.spin->setSingleStep(meta.step);
          const double curVal = refFieldValue(rf.role);
          if (!SameValue(rf.spin->value(), curVal)) {
            rf.spin->setValue(curVal);
          }
        }
        {
          const QSignalBlocker bSlider(rf.slider);
          rf.slider->setRange(
              int(std::lround(meta.sliderMin * meta.sliderScale)),
              int(std::lround(meta.sliderMax * meta.sliderScale)));
          rf.slider->setValue(
              std::clamp(int(std::lround(rf.spin->value() * meta.sliderScale)),
                         rf.slider->minimum(), rf.slider->maximum()));
        }
      } else {
        if (rf.role == RefFieldRole::None) continue;
        ++count;
      }
      const QString rKey = QString::fromLatin1(RefFieldRoleKey(rf.role));
      const bool invalid = !val.ok && !rKey.isEmpty() && val.field == rKey;
      PolishProp(rf.cell, "invalid", invalid);
      rf.quant->setText(invalid ? u"→超限"_s : QString{});
      rf.quant->setVisible(invalid);
    }
    if (syncMetadata) syncingControls = wasSyncing;

    const bool showSummary = count < 3;
    if (refSummaryCard->isHidden() == showSummary) {
      refSummaryCard->setVisible(showSummary);
    }
    if (showSummary) {
      refPeakVelLbl->setText(u"v_pk %1 rev/s"_s.arg(val.peakVel, 0, 'f', 2));
      refPeakAccLbl->setText(u"a_pk %1 rev/s²"_s.arg(val.peakAcc, 0, 'f', 1));
    }
    refWireTextLbl->setText(val.commandText);
    if (refWireTextLbl->toolTip() != val.commandText) {
      refWireTextLbl->setToolTip(val.commandText);
    }
    if (refWirePeaksLbl->isHidden() == !showSummary) {
      refWirePeaksLbl->setVisible(!showSummary);
    }
    if (!showSummary) {
      refWirePeaksLbl->setText(
          u"v_pk %1 · a_pk %2"_s.arg(val.peakVel, 0, 'f', 1)
              .arg(val.peakAcc, 0, 'f', 0));
    }
    refWirePillLbl->setText(
        !val.ok ? u"拦截 · 超限"_s
                : (!val.warning.isEmpty() ? u"留意加速度"_s : u"合法可发"_s));
    const QString pillTip = val.ok ? val.warning : val.message;
    if (refWirePillLbl->toolTip() != pillTip) {
      refWirePillLbl->setToolTip(pillTip);
    }
    PolishProp(
        refWirePillLbl, "tone",
        !val.ok ? u"danger"_s : (!val.warning.isEmpty() ? u"warn"_s : u"ok"_s));

    if (syncMetadata) {
      const auto presets = guide::refCurvePresetsFor(kind, isVel, refCurve);
      for (int i = 0; i < 3; ++i) {
        const bool hasPreset = i < presets.size();
        refPresetBtns[i]->setVisible(isCurveModeActive() && hasPreset);
        if (hasPreset) {
          refPresetBtns[i]->setText(presets[i].label);
          refPresetBtns[i]->setToolTip(presets[i].tooltip);
          PolishProp(refPresetBtns[i], "impActive",
                     presets[i].id == refPresetId);
        }
      }
      {
        const QSignalBlocker b(refFfBtn);
        refFfBtn->setChecked(refCurve.feedforward);
      }
    } else {
      for (int i = 0; i < 3; ++i) {
        PolishProp(refPresetBtns[i], "impActive", false);
      }
    }
  }

  void refreshCurveMetrics() {
    if (!refMetricsBar) return;
    const bool showBar = showsCurveMetricsBar();
    refMetricsBar->setVisible(showBar);
    if (!showBar) return;

    const bool useRun = isBusy() || hasRunTrace;
    const auto kind = useRun ? runCurveKind
                             : guide::curveKindFromExcitation(excitation)
                                   .value_or(guide::RefCurveKind::Sine);
    const bool isVel =
        useRun ? runOuterCmdVel : (outerCmd == guide::SpinOuterCmd::Velocity);
    const double freqHz = useRun ? runCurveFreqHz : refCurve.freqHz;
    const QString typeName = kind == guide::RefCurveKind::Triangle ? u"三角"_s
                             : kind == guide::RefCurveKind::Chirp  ? u"扫频"_s
                                                                   : u"正弦"_s;
    const bool ffOn = useRun ? runCurveFeedforward : refCurve.feedforward;
    const QString ffTag = ffOn ? u"前馈开"_s : u"纯反馈"_s;
    refTagLbl->setText(u"%1 · %2"_s.arg(typeName, ffTag));

    guide::RefCurveMetrics m;
    const auto& activeHist = scopeFrozen ? frozenScopeHistory : scopeHistory;
    if (useRun && !activeHist.isEmpty()) {
      const double winSpan = activeWindowSpanSec();
      const double endS = std::max(winSpan, activeHist.last().t);
      const double startS = std::max(0.0, endS - winSpan);
      const double sampleFloor = std::max(startS, runMetricsStartSec);
      constexpr double kFfToggleSettleSec = 0.25;
      const double steadyFloor = runMetricsStartSec > 0.0
                                     ? (runMetricsStartSec + kFfToggleSettleSec)
                                     : refCurve.rampSec;
      const int firstSample = activeHist.lowerBoundTime(sampleFloor - 1e-9);
      QVector<guide::RefCurveSample> samples;
      samples.reserve(std::max(0, activeHist.size() - firstSample));
      for (int i = firstSample; i < activeHist.size(); ++i) {
        const auto pt = activeHist.at(i);
        if (pt.t < sampleFloor - 1e-9) continue;
        samples.push_back({pt.t, isVel ? pt.spd : pt.pos,
                           isVel ? pt.spdRef : pt.posRef, pt.limited});
      }
      m = guide::computeRefCurveMetrics(samples, kind, freqHz, steadyFloor);
    }

    const QString unit = isVel ? u"rev/s"_s : u"rev"_s;
    const int digits = isVel ? 2 : 3;
    if (m.hasData) {
      refPeakLbl->setText(
          u"Peak ±%1 %2"_s.arg(m.peakErr, 0, 'f', digits).arg(unit));
      refRmsLbl->setText(
          u"RMS %1 %2"_s.arg(m.rmsErr, 0, 'f', digits).arg(unit));
      refSatPill->setVisible(m.saturated);
    } else {
      refPeakLbl->setText(u"Peak --"_s);
      refRmsLbl->setText(u"RMS --"_s);
      refSatPill->hide();
    }

    const bool isSine = kind == guide::RefCurveKind::Sine;
    refLagLbl->setVisible(isSine);
    refAmpLbl->setVisible(isSine);
    if (isSine) {
      refLagLbl->setText(m.hasHarmonic && m.phaseLagDeg.has_value() &&
                                 m.phaseLagMs.has_value()
                             ? u"滞后 %1%2° (%3 ms)"_s
                                   .arg(*m.phaseLagDeg >= 0 ? u"+"_s : u""_s)
                                   .arg(*m.phaseLagDeg, 0, 'f', 1)
                                   .arg(*m.phaseLagMs, 0, 'f', 0)
                             : u"滞后 --"_s);
      refAmpLbl->setText(m.hasHarmonic && m.ampRatioPct.has_value()
                             ? u"幅比 %1%"_s.arg(*m.ampRatioPct, 0, 'f', 1)
                             : u"幅比 --"_s);
    }

    {
      const QSignalBlocker b(refWinGroup);
      if (auto* wb = refWinGroup->button(int(std::lround(scopeWindowSec)))) {
        wb->setChecked(true);
      }
    }
    {
      const QSignalBlocker b(errTrackToggleBtn);
      errTrackToggleBtn->setChecked(showErrorTrack);
    }
  }

  void refreshAll(bool refreshOverlays = true) {
    const int idx = static_cast<int>(mode);
    const bool imp = isImpedanceView();
    targetStack->setCurrentIndex(imp ? 3 : idx);
    paramsStack->setCurrentIndex(imp ? 3 : idx);
    if (durRowWidget) durRowWidget->setVisible(!imp);
    benchFooter->setVisible(mode != guide::SpinMode::OpenLoop);

    modeTag->setText(mode == guide::SpinMode::OpenLoop ? u"电压矢量"_s
                                                       : u"电流内环"_s);
    paramsTitleLbl->setText(mode == guide::SpinMode::OpenLoop  ? u"台架参数"_s
                            : mode == guide::SpinMode::Current ? u"电流环参数"_s
                            : imp                              ? u"阻抗边界"_s
                            : effectiveOuterView() == OuterView::Cascade
                                ? u"串联参数"_s
                                : u"单环参数"_s);
    refreshOuterFields();
    refreshImpedanceUi();
    syncRefCurveUi();
    if (refreshOverlays) refreshCurveMetrics();
    refreshOpenLoopTargetLabels();
    refreshVelocityTargetLabels();
    refreshOperationalUi();
    if (liveDot) {
      PolishProp(liveDot, "live", isBusy() && connAvailable);
    }
    QString titleText =
        !connAvailable ? (hasRunTrace ? u"连接断开 · 保留记录"_s : u"未连接"_s)
        : unknownOut || phase == guide::SpinPhase::Uncertain
            ? u"输出未知 · 保留记录"_s
        : isBusy()    ? u"运行记录"_s
        : hasRunTrace ? u"上次运行"_s
                      : u"待机预览"_s;
    if (scopeFrozen) titleText += u" · 已定格"_s;
    scopeTitle->setText(titleText);
    if (refWinGroup) {
      const QSignalBlocker b(refWinGroup);
      if (auto* wb = refWinGroup->button(int(std::lround(scopeWindowSec)))) {
        wb->setChecked(true);
      }
    }
    if (scopeFreezeBtn) {
      scopeFreezeBtn->setEnabled(isBusy() || hasRunTrace || scopeFrozen ||
                                 !scopeHistory.isEmpty());
    }
    if (scopeClearBtn) {
      scopeClearBtn->setEnabled(!isBusy() && (hasRunTrace || scopeFrozen));
    }
    if (runProgressBar) {
      runProgressBar->setVisible(!imp && durationMode ==
                                             guide::SpinDurationMode::Timed);
    }
    refreshScopeSampleText();
    if (!isBusy() && !hasRunTrace) {
      refreshIdleStatus();
    }
    if (refreshOverlays) refreshScopeOverlays();
    updateOfflineHint();
    if (scopePane && scopePane->width() > 0) {
      updateScopeMetricsLayout(scopePane->width());
    }
  }

  void refreshScopeSampleText() {
    if (!scopeSample) return;
    const int winSec = int(std::lround(activeWindowSpanSec()));
    if (isSimulation) {
      scopeSample->setText(u"%1 s · 5 Hz 演练状态"_s.arg(winSec));
    } else if (activeSampleRateHz > 0) {
      scopeSample->setText(
          u"%1 s · %2 Hz 串口推流"_s.arg(winSec).arg(activeSampleRateHz));
    } else {
      scopeSample->setText(u"%1 s · 5 Hz 状态抽样"_s.arg(winSec));
    }
  }

  void updateTelemetryWidgets(const guide::SpinTelemetry& sample) {
    const bool imp = isImpedanceView();
    kpiVals[0]->setText(u"%1 A"_s.arg(FormatSigned(sample.iqA, 2)));
    kpiSubs[0]->setText(
        mode == guide::SpinMode::OpenLoop
            ? u"Vq %1 V"_s.arg(FormatSigned(sample.vqV, 2))
            : u"参考 %1 A"_s.arg(FormatSigned(sample.iqRefA, 2)));

    if (!sample.encoderValid) {
      kpiVals[1]->setText(u"无编码器"_s);
      kpiSubs[1]->setText(u"无反馈"_s);
      kpiVals[2]->setText(u"无编码器"_s);
      kpiSubs[2]->setText(u"无反馈"_s);
    } else if (imp) {
      kpiVals[1]->setText(
          u"%1 rad/s"_s.arg(FormatSigned(sample.speedRps * kTwoPi, 2)));
      kpiSubs[1]->setText(
          std::isfinite(sample.speedRefRps)
              ? u"参考 %1 rad/s"_s.arg(
                    FormatSigned(sample.speedRefRps * kTwoPi, 2))
              : u"%1 RPM"_s.arg(int(std::lround(sample.speedRps * 60.0))));
      kpiVals[2]->setText(
          u"%1 rad"_s.arg(FormatSigned(sample.posTurns * kTwoPi, 3)));
      kpiSubs[2]->setText(std::isfinite(sample.posRefTurns)
                              ? u"参考 %1 rad"_s.arg(FormatSigned(
                                    sample.posRefTurns * kTwoPi, 3))
                              : u"机械参考"_s);
    } else {
      kpiVals[1]->setText(u"%1 rev/s"_s.arg(FormatSigned(sample.speedRps, 1)));
      kpiSubs[1]->setText(
          u"%1 RPM"_s.arg(int(std::lround(sample.speedRps * 60.0))));
      kpiVals[2]->setText(u"%1 rev"_s.arg(FormatSigned(sample.posTurns, 2)));
      kpiSubs[2]->setText(
          runWasCurve
              ? (std::isfinite(sample.posRefTurns)
                     ? u"参考 %1 rev"_s.arg(FormatSigned(sample.posRefTurns, 2))
                     : u"多圈累计"_s)
              : (std::isfinite(sample.posGoalTurns) &&
                         mode == guide::SpinMode::Outer &&
                         outerCmd == guide::SpinOuterCmd::Position
                     ? u"目标 %1 rev"_s.arg(
                           FormatSigned(sample.posGoalTurns, 2))
                     : u"多圈累计"_s));
    }

    kpiSubs[3]->setText(
        phase == guide::SpinPhase::Running
            ? ((imp || durationMode == guide::SpinDurationMode::Continuous)
                   ? (imp ? u"%1 s · 续期 %2"_s
                                .arg(sample.elapsedSec, 0, 'f', 1)
                                .arg(sample.heartbeatCount)
                          : u"%1 s · 心跳 %2"_s
                                .arg(sample.elapsedSec, 0, 'f', 1)
                                .arg(sample.heartbeatCount))
                   : u"%1 / %2 s"_s.arg(sample.elapsedSec, 0, 'f', 1)
                         .arg(durationSpin->value(), 0, 'f', 1))
            : (phase == guide::SpinPhase::Stopping ? u"降流关桥中"_s
                                                   : u"待机"_s));

    const double trip = std::max(0.5, appliedValue(u"trip_current_a"_s, 3.0));
    const double lim = std::max(0.2, appliedValue(u"current_limit_a"_s, 2.0));
    const double absIq = std::abs(sample.iqA);
    iqMeterBar->setValue(
        std::clamp(int(std::lround((absIq / trip) * 1000.0)), 0, 1000));
    iqMeterVal->setText(
        u"%1 / %2 A"_s.arg(absIq, 0, 'f', 2).arg(lim, 0, 'f', 1));

    if (mode == guide::SpinMode::Outer) {
      const double tLim =
          std::max(0.05, appliedValue(u"torque_limit_nm"_s, 0.6));
      auxMeterLabel->setText(u"力矩占比"_s);
      auxMeterBar->setValue(std::clamp(
          int(std::lround((sample.torqueNm / tLim) * 1000.0)), 0, 1000));
      auxMeterVal->setText(u"%1 / %2 N·m"_s.arg(sample.torqueNm, 0, 'f', 2)
                               .arg(tLim, 0, 'f', 2));
    } else {
      const double vbus = std::max(6.0, sample.busVoltageV);
      const double absVq = std::abs(sample.vqV);
      const int ratio =
          std::clamp(int(std::lround((absVq / vbus) * 1000.0)), 0, 1000);
      auxMeterLabel->setText(u"调制深度"_s);
      auxMeterBar->setValue(ratio);
      auxMeterVal->setText(
          u"%1% · %2 V"_s.arg(ratio / 10).arg(absVq, 0, 'f', 1));
    }

    const int prog =
        phase == guide::SpinPhase::Running && !imp &&
                durationMode == guide::SpinDurationMode::Timed
            ? std::clamp(
                  int(std::lround((sample.elapsedSec /
                                   std::max(0.5, durationSpin->value())) *
                                  1000.0)),
                  0, 1000)
            : 0;
    runProgressBar->setValue(prog);
    if (imp) {
      const int timeoutMs = std::max(
          50, int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
      if (phase == guide::SpinPhase::Running && sample.isImpedance) {
        if (impWatchdogLbl)
          impWatchdogLbl->setText(
              u"余量 %1ms"_s.arg(sample.impedance.watchdogRemainMs));
        progressLbl->setFullText(
            u"运行中 · %1 Hz 续期 · 看门狗余量 %2 ms"_s.arg(impRenewHz)
                .arg(sample.impedance.watchdogRemainMs));
      } else {
        if (impWatchdogLbl)
          impWatchdogLbl->setText(u"超时 %1ms"_s.arg(timeoutMs));
      }
      updateImpFeedbackBar(currentImpedanceValidation());
    }
    axisMetaLbl->setText(u"状态 %1"_s.arg(sample.axisState));
    busIdMetaLbl->setText(
        u"母线/Id %1 V · Id %2 A"_s.arg(sample.busVoltageV, 0, 'f', 1)
            .arg(FormatSigned(sample.idA, 2)));
    refreshProtection();
    linkMetaLbl->setFullText(u"链路 %1 · %2"_s.arg(
        linkText, sample.encoderValid ? u"编码有效"_s : u"无编码"_s));
  }

  void ingestTelemetrySample(const guide::SpinTelemetry& sample,
                             bool& faultChanged) {
    const double qNan = std::numeric_limits<double>::quiet_NaN();
    const double iqRefCurve =
        mode == guide::SpinMode::OpenLoop ? qNan : sample.iqRefA;
    const double spdPlot = sample.encoderValid ? sample.speedRps : qNan;
    const double spdRefPlot = sample.encoderValid ? sample.speedRefRps : qNan;
    const double posPlot = sample.encoderValid ? sample.posTurns : qNan;
    const double posRefPlot = sample.encoderValid ? sample.posRefTurns : qNan;
    appendScopePoint(sample.timeSec, sample.iqA, iqRefCurve, spdPlot,
                     spdRefPlot, posPlot, posRefPlot,
                     sample.currentLimited || sample.voltageLimited);
    if (sample.sampleRateHz > 0) {
      activeSampleRateHz = sample.sampleRateHz;
    }
    const bool wasFaulted = statusFaulted();
    latestTelemetry = sample;
    hasLatestTelemetry = true;
    telemetryFaulted = sample.axisState == u"fault"_s || sample.fault != 0 ||
                       sample.boardFault != 0;
    if (wasFaulted != statusFaulted()) faultChanged = true;
  }

  void flushTelemetryUi() {
    if (redrawTimer) redrawTimer->stop();
    pendingRedraw = false;
    updateWavePlot(isBusy());
    if (hasLatestTelemetry) {
      updateTelemetryWidgets(latestTelemetry);
    }
    refreshScopeSampleText();
  }

  void refreshIdleStatus() {
    const bool imp = isImpedanceView();
    const auto impDraft = impTargetDraft();
    const QString durSub = imp ? u"连续 %1 Hz 续期"_s.arg(impRenewHz)
                               : (durationMode == guide::SpinDurationMode::Timed
                                      ? u"%1 s 定时"_s.arg(QString::number(
                                            durationSpin->value(), 'g', 4))
                                      : u"连续运行"_s);
    const QString iqRefSub =
        mode == guide::SpinMode::OpenLoop
            ? u"Vq %1 V"_s.arg(FormatSigned(olVoltageSpin->value(), 2))
        : mode == guide::SpinMode::Current
            ? u"参考 %1 A"_s.arg(FormatSigned(iqSpin->value(), 2))
            : u"外环参考 0.00 A"_s;
    const QString posSub =
        imp ? u"参考 %1 rad"_s.arg(FormatSigned(impDraft.qRefRad, 3))
            : (mode == guide::SpinMode::Outer &&
                       outerCmd == guide::SpinOuterCmd::Position
                   ? u"目标 %1 rev"_s.arg(FormatSigned(posMoveSpin->value(), 2))
                   : (connAvailable ? u"多圈累计"_s : u"待机"_s));

    if (!connAvailable) {
      kpiVals[0]->setText(u"--"_s);
      kpiSubs[0]->setText(iqRefSub);
      kpiVals[1]->setText(u"--"_s);
      kpiSubs[1]->setText(u"待机"_s);
      kpiVals[2]->setText(u"--"_s);
      kpiSubs[2]->setText(u"待机"_s);
      kpiVals[3]->setText(u"未连接"_s);
      kpiSubs[3]->setText(durSub);
      axisMetaLbl->setText(u"状态 未连接"_s);
      busIdMetaLbl->setText(u"母线/Id --"_s);
      linkMetaLbl->setFullText(u"链路 %1 · 未连接"_s.arg(linkText));
    } else {
      kpiVals[0]->setText(u"0.00 A"_s);
      kpiSubs[0]->setText(iqRefSub);
      if (imp) {
        kpiVals[1]->setText(encoderValid() ? u"0.00 rad/s"_s : u"无编码器"_s);
        kpiSubs[1]->setText(
            encoderValid()
                ? u"参考 %1 rad/s"_s.arg(FormatSigned(impDraft.omegaRefRadS, 2))
                : u"无反馈"_s);
        kpiVals[2]->setText(encoderValid() ? u"0.000 rad"_s : u"无编码器"_s);
        kpiSubs[2]->setText(encoderValid() ? posSub : u"无反馈"_s);
      } else {
        kpiVals[1]->setText(encoderValid() ? u"0.0 rev/s"_s : u"无编码器"_s);
        kpiSubs[1]->setText(encoderValid() ? u"0 RPM"_s : u"无反馈"_s);
        kpiVals[2]->setText(encoderValid() ? u"0.00 rev"_s : u"无编码器"_s);
        kpiSubs[2]->setText(encoderValid() ? posSub : u"无反馈"_s);
      }
      kpiVals[3]->setText(phase == guide::SpinPhase::Fault       ? u"故障锁存"_s
                          : phase == guide::SpinPhase::Uncertain ? u"状态未知"_s
                                                                 : u"待机"_s);
      kpiSubs[3]->setText(durSub);
      const QString st = statusReply.value(u"state"_s).toString();
      const QString bridge = statusReply.value(u"pwm_enabled"_s).toInt() != 0
                                 ? u"已使能"_s
                                 : u"已关桥"_s;
      axisMetaLbl->setText(u"状态 %1 · %2"_s.arg(
          st.isEmpty() || st == u"idle"_s ? u"待机"_s : st, bridge));
      const double vbus = appliedValue(u"bus_voltage_v"_s, 12.4);
      busIdMetaLbl->setText(u"母线/Id %1 V · Id 0.00 A"_s.arg(vbus, 0, 'f', 1));
      linkMetaLbl->setFullText(u"链路 %1 · %2"_s.arg(
          linkText, encoderValid() ? u"编码有效"_s : u"无编码"_s));
    }
    if (progressLbl && !isBusy() && phase == guide::SpinPhase::Idle) {
      if (!writeConfirmed && !writeMessage.isEmpty() &&
          inlineWriteFeedback(activeParamKeys())) {
        progressLbl->setFullText(writeMessage);
        return;
      }
      if (imp) {
        const int timeoutMs = std::max(
            50, int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
        progressLbl->setFullText(
            u"待机 · 连续续期 %1 Hz（看门狗 %2 ms）"_s.arg(impRenewHz)
                .arg(timeoutMs));
      } else {
        progressLbl->setFullText(
            durationMode == guide::SpinDurationMode::Timed
                ? u"待机 · 定时 %1 s"_s.arg(
                      QString::number(durationSpin->value(), 'g', 4))
                : u"待机 · 连续运行"_s);
      }
    }
  }

  void updateResponsiveLayout(int availableWidth) {
    if (!rootLayout || !ctrlCard || !scopePane) return;
    const bool narrow = availableWidth > 0 && availableWidth < 1080;
    const auto direction =
        narrow ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
    const int ctrl_min = narrow ? 0 : 490;
    const bool changed = rootLayout->direction() != direction ||
                         ctrlCard->minimumWidth() != ctrl_min;
    rootLayout->setDirection(direction);
    rootLayout->setStretchFactor(ctrlCard, narrow ? 0 : 46);
    rootLayout->setStretchFactor(scopePane, narrow ? 1 : 54);
    ctrlCard->setMinimumWidth(ctrl_min);
    const int rightWidth =
        narrow ? availableWidth
               : std::max(0, availableWidth -
                                 std::max(ctrl_min, availableWidth * 46 / 100) -
                                 16);
    if (rightWidth > 0) updateScopeMetricsLayout(rightWidth);
    if (changed) owner->updateGeometry();
  }

  int hostWidth = -1;
  GuideSpinPanel* owner = nullptr;
  QBoxLayout* rootLayout = nullptr;
  QFrame* ctrlCard = nullptr;
  QWidget* scopePane = nullptr;

  QButtonGroup* modeGroup = nullptr;
  QLabel* modeTag = nullptr;
  QFrame* outerImplTrack = nullptr;
  QButtonGroup* outerViewGroup = nullptr;
  QPushButton* outerCascadeBtn = nullptr;
  QPushButton* outerSingleBtn = nullptr;
  QPushButton* outerImpedanceBtn = nullptr;
  QIcon liveDotIcon = MakeLiveDotIcon(AppearanceTheme{}.statusSuccessInk());
  QFrame* banner = nullptr;
  QLabel* bannerText = nullptr;
  QPushButton* bannerActionBtn = nullptr;
  QString blockerActionId;

  GuidePageStack* targetStack = nullptr;
  QVector<std::pair<double, QPushButton*>> olVPresetBtns;
  QDoubleSpinBox* olVoltageSpin = nullptr;
  QSlider* olVoltageSlider = nullptr;
  QButtonGroup* olUnitGroup = nullptr;
  QPushButton* olDirBtn = nullptr;
  QDoubleSpinBox* olSpeedSpin = nullptr;
  QSlider* olSpeedSlider = nullptr;
  QLabel* olSpeedUnitLbl = nullptr;
  QLabel* olEquivLabel = nullptr;

  QDoubleSpinBox* iqSpin = nullptr;
  QSlider* iqSlider = nullptr;
  QLabel* iqMinLbl = nullptr;
  QLabel* iqMaxLbl = nullptr;
  QVector<std::pair<double, QPushButton*>> iqPresetBtns;

  QButtonGroup* outerCmdGroup = nullptr;
  QPushButton* outerPosBtn = nullptr;
  QPushButton* outerVelBtn = nullptr;
  QWidget* refExciteRowWidget = nullptr;
  QButtonGroup* outerExciteGroup = nullptr;
  std::array<QPushButton*, 5> outerExciteBtns{};
  QPushButton* outerStepPeriodBtn = nullptr;
  QPushButton* refFfBtn = nullptr;
  QWidget* refPresetRow = nullptr;
  std::array<QPushButton*, 3> refPresetBtns{};
  QButtonGroup* velUnitGroup = nullptr;
  QPushButton* velRpsBtn = nullptr;
  QPushButton* velRpmBtn = nullptr;
  GuidePageStack* outerInputStack = nullptr;
  QDoubleSpinBox* posMoveSpin = nullptr;
  QSlider* posMoveSlider = nullptr;
  QLabel* posMoveUnitLbl = nullptr;
  QPushButton* sendMoveBtn = nullptr;
  QPushButton* velDirBtn = nullptr;
  QDoubleSpinBox* velSpeedSpin = nullptr;
  QSlider* velSpeedSlider = nullptr;
  QLabel* velUnitLbl = nullptr;
  QLabel* velEquivLabel = nullptr;
  QWidget* refCurveBody = nullptr;
  QHBoxLayout* refCardsRow = nullptr;
  std::array<RefFieldWidgets, 4> refFields{};
  QFrame* refSummaryCard = nullptr;
  QLabel* refPeakVelLbl = nullptr;
  QLabel* refPeakAccLbl = nullptr;
  QLabel* refWireProtoLbl = nullptr;
  QLabel* refWireTextLbl = nullptr;
  QLabel* refWirePeaksLbl = nullptr;
  QLabel* refWirePillLbl = nullptr;

  std::array<QPushButton*, 5> impPresetBtns{};
  QPushButton* impAlignBtn = nullptr;
  QPushButton* impPokeBtn = nullptr;
  std::array<QFrame*, 5> impCells{};
  std::array<QFrame*, 5> impCtrlFrames{};
  std::array<QLabel*, 5> impQuants{};
  std::array<NaturalDoubleSpinBox*, 5> impSpins{};
  std::array<QSlider*, 5> impSliders{};
  QLabel* impPredTorqueLbl = nullptr;
  QLabel* impPredIqLbl = nullptr;
  QLabel* impWireProtoLbl = nullptr;
  QLabel* impWireTextLbl = nullptr;
  QLabel* impWirePillLbl = nullptr;
  QButtonGroup* impHzGroup = nullptr;
  QLabel* impWatchdogLbl = nullptr;
  QButtonGroup* impExciteGroup = nullptr;
  QPushButton* impExciteConstBtn = nullptr;
  QPushButton* impExciteStepBtn = nullptr;
  QPushButton* impStepPeriodBtn = nullptr;

  QWidget* durRowWidget = nullptr;
  QButtonGroup* durModeGroup = nullptr;
  QPushButton* durTimedBtn = nullptr;
  QPushButton* durContBtn = nullptr;
  QDoubleSpinBox* durationSpin = nullptr;
  QLabel* durationUnitLbl = nullptr;
  QLabel* contHeartbeatLbl = nullptr;
  QLabel* durExciteLabel = nullptr;
  QButtonGroup* exciteGroup = nullptr;
  QPushButton* exciteConstBtn = nullptr;
  QPushButton* exciteStepBtn = nullptr;
  QPushButton* stepPeriodBtn = nullptr;
  QLabel* refSoftStartNote = nullptr;

  QProgressBar* iqMeterBar = nullptr;
  QLabel* iqMeterVal = nullptr;
  QLabel* auxMeterLabel = nullptr;
  QProgressBar* auxMeterBar = nullptr;
  QLabel* auxMeterVal = nullptr;

  QLabel* paramsTitleLbl = nullptr;
  QLabel* paramsSyncLbl = nullptr;
  ElidedLabel* dialogNote = nullptr;
  QTimer* writeFeedbackTimer = nullptr;
  bool writePending = false;
  bool writeConfirmed = false;
  bool writeUncertain = false;
  bool quietOperation = false;
  QString writeMessage;
  QStringList writeOriginKeys;
  bool writeFromBench = false;
  QPushButton* resetParamsBtn = nullptr;
  QPushButton* applyParamsBtn = nullptr;
  QPushButton* saveFlashBtn = nullptr;
  GuidePageStack* paramsStack = nullptr;
  QWidget* outerParamPage = nullptr;
  QWidget* cascadeVelGroup = nullptr;
  QWidget* cascadePosGroup = nullptr;
  QLabel* cascadePosNote = nullptr;
  QWidget* singlePidGroup = nullptr;
  QWidget* sharedOuterGroup = nullptr;
  QWidget* impParamPage = nullptr;
  QLabel* impIsoNoteLbl = nullptr;
  std::vector<ParamCellWidgets> paramWidgets;
  std::array<QPushButton*, 3> ffButtons{};
  const std::array<QString, 3> ffKeys{
      u"resistance_feedforward_enabled"_s,
      u"inductance_feedforward_enabled"_s,
      u"back_emf_feedforward_enabled"_s,
  };
  QLabel* readonlyRampLbl = nullptr;
  QLabel* readonlyWatchdogLbl = nullptr;
  QWidget* benchFooter = nullptr;
  QLabel* benchSummaryLbl = nullptr;
  QPushButton* openBenchBtn = nullptr;

  QDialog* benchDialog = nullptr;
  std::vector<ParamCellWidgets> dialogParamWidgets;
  QLabel* dialogSyncLbl = nullptr;
  QPushButton* dialogApplyBtn = nullptr;

  QCheckBox* confirmCheck = nullptr;
  QPushButton* startBtn = nullptr;
  QPushButton* stopBtn = nullptr;
  QPushButton* estopBtn = nullptr;

  std::array<QLabel*, 4> kpiVals{};
  std::array<QLabel*, 4> kpiSubs{};
  QFrame* liveDot = nullptr;
  QLabel* scopeTitle = nullptr;
  QLabel* scopeSample = nullptr;
  struct LegendSwatchRef {
    int colorIndex = -1;
    bool dashed = false;
    LegendSwatch* swatch = nullptr;
  };
  std::array<LegendSwatchRef, 5> legendSwatches{};
  QWidget* errLegendWidget = nullptr;
  QFrame* impFeedbackBar = nullptr;
  QLabel* impFbTransportLbl = nullptr;
  QLabel* impFbAcceptPill = nullptr;
  QLabel* impFbQValidPill = nullptr;
  QLabel* impFbWValidPill = nullptr;
  QLabel* impFbIqValidPill = nullptr;
  QLabel* impFbTorqueLbl = nullptr;
  QFrame* refMetricsBar = nullptr;
  QLabel* refTagLbl = nullptr;
  QLabel* refPeakLbl = nullptr;
  QLabel* refRmsLbl = nullptr;
  QLabel* refLagLbl = nullptr;
  QLabel* refAmpLbl = nullptr;
  QLabel* refSatPill = nullptr;
  QButtonGroup* refWinGroup = nullptr;
  std::array<QPushButton*, 3> refWinBtns{};
  QPushButton* scopeRefBtn = nullptr;
  QPushButton* scopeFreezeBtn = nullptr;
  QPushButton* scopeClearBtn = nullptr;
  QPushButton* errTrackToggleBtn = nullptr;
  QGridLayout* refMetGrid = nullptr;
  QWidget* refTagBox = nullptr;
  QWidget* refValBox = nullptr;
  bool refMetricsSingleRow = true;
  QLabel* scopeOfflineHint = nullptr;
  WavePlot* wavePlot = nullptr;
  QProgressBar* runProgressBar = nullptr;
  ElidedLabel* progressLbl = nullptr;
  QLabel* limitMetaLbl = nullptr;
  QLabel* axisMetaLbl = nullptr;
  QLabel* busIdMetaLbl = nullptr;
  QLabel* protectMetaLbl = nullptr;
  ElidedLabel* linkMetaLbl = nullptr;
  QPushButton* detailsBtn = nullptr;

  guide::SpinMode mode = guide::SpinMode::Current;
  OuterView outerView = OuterView::Cascade;
  guide::SpinOuterCmd outerCmd = guide::SpinOuterCmd::Position;
  guide::SpinExcitation excitation = guide::SpinExcitation::Constant;
  double stepPeriodSec = 2.0;
  guide::SpinDurationMode durationMode = guide::SpinDurationMode::Timed;
  SpeedUnit olUnit = SpeedUnit::Rps;
  SpeedUnit velUnit = SpeedUnit::Rps;
  double olSpeedRps = 6.0;
  int olDir = 1;
  double velSpeedRps = 6.0;
  int velDir = 1;

  guide::SpinPhase phase = guide::SpinPhase::Idle;
  QString phaseDetail;
  bool connAvailable = false;
  bool isSimulation = true;
  bool extBusy = false;
  bool unknownOut = false;
  QString linkText = u"演练"_s;
  bool syncingControls = false;
  bool updatingEditors = false;
  bool applyingImpPreset = false;
  bool hasRunTrace = false;
  QString impPresetId = u"spring"_s;
  int impRenewHz = 50;
  guide::SpinRefCurveConfig refCurve;
  QString refPresetId = u"std"_s;
  double scopeWindowSec = 30.0;
  bool showRefTraces = true;
  bool scopeFrozen = false;
  bool showErrorTrack = false;
  bool lastRunWasCurve = false;
  bool runWasCurve = false;
  guide::RefCurveKind runCurveKind = guide::RefCurveKind::Sine;
  bool runOuterCmdVel = false;
  double runCurveFreqHz = 0.5;
  bool runCurveFeedforward = true;
  double runMetricsStartSec = 0.0;
  QElapsedTimer curveMetricsTimer;

  QJsonObject appliedParams;
  QJsonObject draftParams;
  QSet<QString> readbackKeys;
  QJsonObject infoReply;
  QJsonObject statusReply;
  QJsonObject readinessReply;
  SpinScopeHistory scopeHistory;
  SpinScopeHistory frozenScopeHistory;
  QTimer* redrawTimer = nullptr;
  bool pendingRedraw = false;
  QTimer* idlePreviewTimer = nullptr;
  bool pendingIdlePreview = false;
  QTimer* targetNotifyTimer = nullptr;
  bool pendingTargetNotify = false;
  int activeSampleRateHz = 0;
  guide::SpinTelemetry latestTelemetry;
  bool hasLatestTelemetry = false;
  bool telemetryFaulted = false;
};

GuideSpinPanel::GuideSpinPanel(QWidget* parent) : QWidget(parent) {
  ui_ = std::make_unique<Ui>(this);
  if (ui_ && ui_->wavePlot) ui_->wavePlot->installEventFilter(this);
}

GuideSpinPanel::~GuideSpinPanel() {
  if (ui_ && ui_->wavePlot) ui_->wavePlot->removeEventFilter(this);
  ui_.reset();
}
void GuideSpinPanel::selectMode(guide::SpinMode mode) {
  if (!ui_ || ui_->isBusy()) return;
  if (auto* button = ui_->modeGroup->button(static_cast<int>(mode)))
    button->click();
}

void GuideSpinPanel::openBenchDialog() {
  if (ui_ && ui_->benchDialog) ui_->benchDialog->open();
}

void GuideSpinPanel::setAppearance(const AppearanceTheme& theme) {
  if (!ui_) return;
  if (ui_->wavePlot) ui_->wavePlot->setAppearance(theme);
  ui_->liveDotIcon = MakeLiveDotIcon(theme.statusSuccessInk());
  const QColor canvas = theme.plotCanvas();
  const QColor muted = theme.panelMuted(QColor("#716456"));
  for (const auto& entry : ui_->legendSwatches) {
    if (!entry.swatch) continue;
    entry.swatch->setColor(
        entry.colorIndex >= 0
            ? theme.semanticInk(wavePlotChannelColor(entry.colorIndex), canvas,
                                3.0)
            : muted);
  }
  ui_->refreshOuterFields();
}

void GuideSpinPanel::setConnectionState(bool available, bool simulation,
                                        bool externalBusy, bool unknownOutput,
                                        const QString& linkLabel,
                                        bool statusOrLocalWrite) {
  if (!ui_) return;
  const bool connChanged =
      (available != ui_->connAvailable) || (simulation != ui_->isSimulation);
  const bool sourceChanged =
      simulation != ui_->isSimulation ||
      (!linkLabel.isEmpty() && linkLabel != ui_->linkText);
  if (!connChanged && !sourceChanged && externalBusy == ui_->extBusy &&
      unknownOutput == ui_->unknownOut &&
      statusOrLocalWrite == ui_->quietOperation) {
    return;
  }
  const bool unknownChanged = unknownOutput != ui_->unknownOut;
  if (sourceChanged) {
    ui_->infoReply = {};
    ui_->readinessReply = {};
    ui_->appliedParams = DefaultSpinParameters();
    ui_->draftParams = ui_->appliedParams;
    ui_->syncParamEditors();
  }
  if (connChanged || sourceChanged) {
    ui_->clearWriteFeedback();
    ui_->readbackKeys.clear();
    ui_->statusReply = {};
    ui_->hasLatestTelemetry = false;
    ui_->telemetryFaulted = false;
    ui_->activeSampleRateHz = 0;
  }
  ui_->connAvailable = available;
  ui_->isSimulation = simulation;
  if (sourceChanged)
    ui_->outerView =
        ui_->deviceCascade() ? OuterView::Cascade : OuterView::Single;
  ui_->extBusy = externalBusy;
  ui_->quietOperation = statusOrLocalWrite;
  ui_->unknownOut = unknownOutput;
  if (!linkLabel.isEmpty()) ui_->linkText = linkLabel;
  if (connChanged) {
    const QSignalBlocker b(ui_->confirmCheck);
    ui_->confirmCheck->setChecked(false);
  }
  if (connChanged || sourceChanged) {
    ui_->refreshTargetBounds();
    ui_->refreshIdleScopePreview();
  }
  if (connChanged || sourceChanged || unknownChanged)
    ui_->refreshAll();
  else
    ui_->refreshOperationalUi();
}

void GuideSpinPanel::setDeviceReadback(const QJsonObject& info,
                                       const QJsonObject& status,
                                       const QJsonObject& readiness) {
  if (!ui_) return;
  const bool clearTelemetryFault = ui_->telemetryFaulted && !ui_->isBusy() &&
                                   device::hasConfirmedProtection(status);
  const bool readbackReset =
      info.isEmpty() && status.isEmpty() && readiness.isEmpty();
  if (!readbackReset && !clearTelemetryFault && info == ui_->infoReply &&
      status == ui_->statusReply && readiness == ui_->readinessReply)
    return;
  const auto uid = info.value(u"board_uid"_s);
  const auto previousUid = ui_->infoReply.value(u"board_uid"_s);
  const bool sourceChanged =
      readbackReset ||
      (previousUid.isString() && uid.isString() && uid != previousUid);
  const bool priorEncoderValid = ui_->encoderValid();
  const bool priorDeviceCascade = ui_->deviceCascade();
  const bool priorCascadeSupport = ui_->supportsCascade();
  const auto priorOuterView = ui_->effectiveOuterView();
  if (sourceChanged) {
    ui_->clearWriteFeedback();
    ui_->readbackKeys.clear();
    ui_->appliedParams = DefaultSpinParameters();
    ui_->draftParams = ui_->appliedParams;
    ui_->syncParamEditors();
    ui_->outerView =
        ui_->deviceCascade() ? OuterView::Cascade : OuterView::Single;
    ui_->telemetryFaulted = false;
    const QSignalBlocker b(ui_->confirmCheck);
    ui_->confirmCheck->setChecked(false);
  }
  const auto key = u"outer_loop_mode"_s;
  const bool hadOuterMode = ui_->readbackKeys.contains(key);
  ui_->infoReply = info;
  ui_->statusReply = status;
  ui_->readinessReply = readiness;
  if (clearTelemetryFault) ui_->telemetryFaulted = false;
  if (!ui_->isSimulation && status.value(key).isDouble()) {
    const auto actual = status.value(key);
    ui_->draftParams.insert(key, actual);
    ui_->appliedParams.insert(key, actual);
    ui_->readbackKeys.insert(key);
    if (ui_->outerView != OuterView::Impedance &&
        (!hadOuterMode || priorDeviceCascade != ui_->deviceCascade())) {
      ui_->outerView =
          ui_->deviceCascade() ? OuterView::Cascade : OuterView::Single;
    }
  } else if (!ui_->isSimulation && status.value(u"state"_s).isString()) {
    ui_->readbackKeys.remove(key);
    if (ui_->outerView != OuterView::Impedance && !ui_->supportsCascade()) {
      ui_->outerView = OuterView::Single;
    }
  }
  const bool cascadeChanged = priorDeviceCascade != ui_->deviceCascade();
  if (sourceChanged || cascadeChanged) ui_->refreshTargetBounds();
  if (sourceChanged || cascadeChanged ||
      priorEncoderValid != ui_->encoderValid())
    ui_->refreshIdleScopePreview();
  if (sourceChanged || cascadeChanged ||
      priorCascadeSupport != ui_->supportsCascade() ||
      priorOuterView != ui_->effectiveOuterView()) {
    ui_->refreshAll(false);
  } else {
    ui_->refreshOperationalUi();
    if (!ui_->isBusy() && !ui_->hasRunTrace) ui_->refreshIdleStatus();
  }
}

void GuideSpinPanel::applyLoadedParameters(const QJsonObject& parameters) {
  if (!ui_ || parameters.isEmpty()) return;
  const auto modeKey = u"outer_loop_mode"_s;
  const bool hadOuterMode = ui_->readbackKeys.contains(modeKey);
  const bool priorDeviceCascade = ui_->deviceCascade();
  const auto pending = ui_->dirtyValues(parameters.keys());
  bool changed = false;
  for (auto it = parameters.begin(); it != parameters.end(); ++it) {
    const bool followReadback =
        it.key() == modeKey || !pending.contains(it.key());
    if (ui_->readbackKeys.contains(it.key()) &&
        ui_->appliedParams.value(it.key()) == it.value() &&
        (!followReadback || ui_->draftParams.value(it.key()) == it.value()))
      continue;
    changed = true;
    ui_->appliedParams.insert(it.key(), it.value());
    if (followReadback) ui_->draftParams.insert(it.key(), it.value());
    ui_->readbackKeys.insert(it.key());
  }
  if (!changed) return;
  if (parameters.contains(modeKey) && ui_->outerView != OuterView::Impedance &&
      (!hadOuterMode || priorDeviceCascade != ui_->deviceCascade())) {
    ui_->outerView =
        ui_->deviceCascade() ? OuterView::Cascade : OuterView::Single;
  }
  ui_->syncParamEditors();
  ui_->refreshTargetBounds();
  ui_->refreshIdleScopePreview();
  ui_->refreshAll(false);
}

void GuideSpinPanel::setParameterWritePending() {
  if (!ui_) return;
  ui_->clearWriteFeedback();
  ui_->writeFromBench = ui_->benchDialog->isVisible();
  ui_->writeOriginKeys = ui_->activeParamKeys();
  ui_->writePending = true;
  ui_->writeFeedbackTimer->start(250);
  ui_->refreshOperationalUi();
}

void GuideSpinPanel::notifyParameterWriteFailed(const QString& summary,
                                                bool verificationUncertain) {
  if (!ui_) return;
  ui_->clearWriteFeedback();
  ui_->writeMessage = summary;
  ui_->writeUncertain = verificationUncertain;
  ui_->refreshOperationalUi();
  if (ui_->inlineWriteFeedback(ui_->activeParamKeys()))
    ui_->progressLbl->setFullText(summary);
}

void GuideSpinPanel::notifyParametersWritten(const QJsonObject& parameters,
                                             const QString& summary) {
  if (!ui_) return;
  const auto modeKey = u"outer_loop_mode"_s;
  const bool priorDeviceCascade = ui_->deviceCascade();
  for (auto it = parameters.begin(); it != parameters.end(); ++it) {
    ui_->appliedParams.insert(it.key(), it.value());
    ui_->draftParams.insert(it.key(), it.value());
    ui_->readbackKeys.insert(it.key());
  }
  if (parameters.contains(modeKey) && ui_->outerView != OuterView::Impedance &&
      (priorDeviceCascade != ui_->deviceCascade() ||
       ui_->outerViewMismatch())) {
    ui_->outerView =
        ui_->deviceCascade() ? OuterView::Cascade : OuterView::Single;
  }
  const QString posReason = ui_->readinessReply.value(u"position"_s)
                                .toObject()
                                .value(u"reason"_s)
                                .toString();
  if (parameters.contains(modeKey) || parameters.contains(u"velocity_kp"_s) ||
      parameters.contains(u"cascade_position_kp"_s) ||
      IsOuterParamReason(posReason)) {
    ui_->readinessReply.remove(u"position"_s);
  }
  const QString impReason = ui_->readinessReply.value(u"impedance"_s)
                                .toObject()
                                .value(u"reason"_s)
                                .toString();
  if (parameters.contains(modeKey) || parameters.contains(u"pole_pairs"_s) ||
      parameters.contains(u"pll_filter_hz"_s) ||
      parameters.contains(u"torque_constant_nm_per_a"_s) ||
      parameters.contains(u"torque_limit_nm"_s) ||
      parameters.contains(u"velocity_limit_turns_s"_s) ||
      IsImpParamReason(impReason)) {
    ui_->readinessReply.remove(u"impedance"_s);
  }
  const bool confirmWrite = ui_->writePending;
  ui_->clearWriteFeedback();
  ui_->writeConfirmed = confirmWrite;
  if (confirmWrite) ui_->writeMessage = summary;
  ui_->syncParamEditors();
  ui_->refreshTargetBounds();
  ui_->refreshIdleScopePreview();
  if (parameters.contains(modeKey)) {
    ui_->refreshAll(false);
  } else {
    ui_->refreshImpedanceUi();
    ui_->syncRefCurveUi();
    ui_->refreshOpenLoopTargetLabels();
    ui_->refreshVelocityTargetLabels();
    ui_->refreshOperationalUi();
  }
}

void GuideSpinPanel::setSpinPhase(guide::SpinPhase phase,
                                  const QString& detail) {
  if (!ui_) return;
  ui_->phase = phase;
  ui_->phaseDetail = detail;
  if (phase != guide::SpinPhase::Running) {
    if (ui_->targetNotifyTimer) ui_->targetNotifyTimer->stop();
    ui_->pendingTargetNotify = false;
  }
  if (phase == guide::SpinPhase::Idle || phase == guide::SpinPhase::Fault ||
      phase == guide::SpinPhase::Uncertain) {
    const QSignalBlocker b(ui_->confirmCheck);
    ui_->confirmCheck->setChecked(false);
    if (ui_->pendingRedraw) {
      ui_->flushTelemetryUi();
    } else {
      ui_->updateWavePlot(false);
    }
  } else if (phase == guide::SpinPhase::Running) {
    if (ui_->redrawTimer) ui_->redrawTimer->stop();
    ui_->pendingRedraw = false;
    ui_->clearFreezeState();
    ui_->activeSampleRateHz = 0;
    ui_->hasLatestTelemetry = false;
    ui_->hasRunTrace = true;
    ui_->runWasCurve = ui_->isCurveModeActive();
    ui_->lastRunWasCurve = ui_->runWasCurve;
    ui_->runCurveKind = guide::curveKindFromExcitation(ui_->excitation)
                            .value_or(guide::RefCurveKind::Sine);
    ui_->runOuterCmdVel = ui_->outerCmd == guide::SpinOuterCmd::Velocity;
    ui_->runCurveFreqHz = ui_->refCurve.freqHz;
    ui_->runCurveFeedforward = ui_->refCurve.feedforward;
    ui_->runMetricsStartSec = 0.0;
    ui_->curveMetricsTimer.invalidate();
    ui_->scopeHistory.clear();
  }
  ui_->kpiVals[3]->setText(phase == guide::SpinPhase::Running    ? u"输出中"_s
                           : phase == guide::SpinPhase::Stopping ? u"停机中"_s
                           : phase == guide::SpinPhase::Fault    ? u"故障锁存"_s
                           : phase == guide::SpinPhase::Uncertain
                               ? u"状态未知"_s
                               : u"待机"_s);
  if (!detail.isEmpty()) ui_->progressLbl->setFullText(detail);
  ui_->refreshAll();
}

void GuideSpinPanel::appendTelemetry(const guide::SpinTelemetry& sample) {
  if (!ui_) return;
  bool faultChanged = false;
  ui_->ingestTelemetrySample(sample, faultChanged);
  if (faultChanged) ui_->refreshOperationalUi();

  if (!ui_->isBusy()) {
    ui_->flushTelemetryUi();
  } else {
    // 推流可能一次送达多拍。先完整收样，再由事件循环合并绘制一帧。
    ui_->pendingRedraw = true;
    if (isVisible() && !ui_->redrawTimer->isActive()) {
      ui_->redrawTimer->start(kUiRedrawIntervalMs);
    }
  }
}

void GuideSpinPanel::appendTelemetryBatch(
    const QList<guide::SpinTelemetry>& samples) {
  if (!ui_ || samples.isEmpty()) return;
  bool faultChanged = false;
  for (const auto& sample : samples) {
    ui_->ingestTelemetrySample(sample, faultChanged);
  }
  if (faultChanged) ui_->refreshOperationalUi();

  if (!ui_->isBusy()) {
    ui_->flushTelemetryUi();
  } else {
    ui_->pendingRedraw = true;
    if (isVisible() && !ui_->redrawTimer->isActive()) {
      ui_->redrawTimer->start(kUiRedrawIntervalMs);
    }
  }
}

void GuideSpinPanel::showMessage(const QString& message) {
  if (!ui_ || message.isEmpty()) return;
  ui_->progressLbl->setFullText(message);
}

guide::SpinTarget GuideSpinPanel::currentTarget() const {
  return ui_ ? ui_->buildTarget() : guide::SpinTarget{};
}

void GuideSpinPanel::setAvailableWidth(int width) {
  if (!ui_) return;
  ui_->hostWidth = width;
  ui_->updateResponsiveLayout(width);
}

bool GuideSpinPanel::eventFilter(QObject* watched, QEvent* event) {
  if (ui_ && watched == ui_->wavePlot && event->type() == QEvent::Resize) {
    ui_->updateOfflineHint();
  }
  return QWidget::eventFilter(watched, event);
}

void GuideSpinPanel::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  if (ui_ && ui_->hostWidth < 0)
    ui_->updateResponsiveLayout(event->size().width());
}

void GuideSpinPanel::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  if (ui_->pendingRedraw) ui_->redrawTimer->start(0);
}
