/** @file guide_spin_panel.cpp
 *  @brief 实现电机试转界面布局、模式联动、停机态参数编辑及三轨同步波形更新。
 */

#include "hardware_guide/guide_spin_panel.hpp"

#include <QBoxLayout>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QStyle>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include "appearance/appearance.hpp"
#include "hardware_guide/guide_page_stack.hpp"
#include "hardware_guide/task_execution.hpp"
#include "wave/wave_plot.hpp"

using namespace Qt::StringLiterals;

namespace {

constexpr int kMaxScopeSamples = 150;
constexpr double kWindowSpanSec = 30.0;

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

constexpr std::array<ParamFieldSpec, 4> kBenchSpecs{{
    {"bus_voltage_v", u"母线电压", u"V", 6.0, 60.0, 0.1, 1, 12.4},
    {"current_limit_a", u"运行限流", u"A", 0.2, 50.0, 0.1, 1, 2.0},
    {"trip_current_a", u"过流跳闸", u"A", 0.5, 60.0, 0.1, 1, 3.0},
    {"pole_pairs", u"极对数", u"对", 1.0, 30.0, 1.0, 0, 7.0},
}};

constexpr std::array<ParamFieldSpec, 4> kInnerSpecs{{
    {"current_bandwidth_hz", u"电流带宽", u"Hz", 20.0, 2000.0, 10.0, 0, 200.0},
    {"iq_slew_a_s", u"Iq 变化率", u"A/s", 0.0, 500.0, 5.0, 0, 0.0},
    {"deadtime_comp_v", u"死区补偿", u"V", 0.0, 2.0, 0.02, 2, 0.0},
    {"deadtime_blend_a", u"补偿过渡", u"A", 0.01, 2.0, 0.01, 2, 0.1},
}};

constexpr std::array<ParamFieldSpec, 9> kOuterSpecs{{
    {"position_kp", u"Kp", u"N·m/圈", 0.0, 100.0, 0.05, 2, 0.8},
    {"position_ki", u"Ki", u"N·m/(圈·s)", 0.0, 100.0, 0.05, 2, 0.0},
    {"position_kd", u"Kd", u"N·m/(圈/s)", 0.0, 20.0, 0.005, 3, 0.05},
    {"trajectory_velocity_turns_s", u"轨迹速度", u"圈/s", 0.0, 200.0, 0.5, 1,
     20.0},
    {"trajectory_accel_turns_s2", u"轨迹加速度", u"圈/s²", 0.0, 500.0, 1.0, 1,
     40.0},
    {"position_integral_limit_nm", u"积分上限", u"N·m", 0.0, 20.0, 0.05, 2,
     0.2},
    {"torque_limit_nm", u"力矩上限", u"N·m", 0.0, 20.0, 0.05, 2, 0.6},
    {"velocity_limit_turns_s", u"速度上限", u"圈/s", 0.0, 200.0, 0.5, 1, 20.0},
    {"torque_constant_nm_per_a", u"力矩常数 Kt", u"N·m/A", 0.0, 5.0, 0.01, 2,
     0.12},
}};

const std::array<double, 3> kStepPeriods{1.0, 2.0, 4.0};

enum class SpeedUnit { Rps, Rpm, Hz };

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
  for (const auto& s : kOuterSpecs)
    obj.insert(QString::fromLatin1(s.key), s.defaultVal);
  obj.insert(u"resistance_feedforward_enabled"_s, 0);
  obj.insert(u"inductance_feedforward_enabled"_s, 0);
  obj.insert(u"back_emf_feedforward_enabled"_s, 0);
  obj.insert(u"stop_ramp_a_s"_s, 1.0);
  obj.insert(u"command_timeout_ms"_s, 500);
  obj.insert(u"min_duty"_s, 0.15);
  return obj;
}

bool SameValue(double a, double b) { return std::abs(a - b) <= 1e-4; }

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
  return obj.value(key).toBool() || obj.value(key).toInt() != 0;
}

}  // namespace

struct GuideSpinPanel::Ui {
  struct ParamCellWidgets {
    ParamFieldSpec spec{};
    QDoubleSpinBox* spin = nullptr;
  };

  explicit Ui(GuideSpinPanel* qPtr)
      : owner(qPtr),
        appliedParams(DefaultSpinParameters()),
        draftParams(appliedParams) {
    build();
    syncParamEditors();
    refreshTargetBounds();
    refreshAll();
    updateWavePlot(false);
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

  bool canEditRam() const {
    if (phase != guide::SpinPhase::Idle || !connAvailable || extBusy ||
        unknownOut || isRemoteActive())
      return false;
    if (isSimulation && statusReply.isEmpty()) return true;
    return statusReply.value(u"state"_s) == u"idle"_s &&
           (isSimulation || (statusReply.contains(u"pwm"_s) &&
                             statusReply.contains(u"armed"_s))) &&
           !TruthFlag(statusReply, u"pwm"_s) &&
           !TruthFlag(statusReply, u"armed"_s);
  }

  bool encoderValid() const {
    if (statusReply.isEmpty() || !statusReply.contains(u"encoder_valid"_s))
      return true;
    return TruthFlag(statusReply, u"encoder_valid"_s);
  }

  bool closedLoopBlocked() const {
    if (mode == guide::SpinMode::OpenLoop) return false;
    const QString key =
        mode == guide::SpinMode::Current ? u"current"_s : u"position"_s;
    const auto entry = readinessReply.value(key).toObject();
    if (!entry.isEmpty() && entry.contains(u"ready"_s)) {
      return !entry.value(u"ready"_s).toBool();
    }
    if (appliedParams.contains(u"commutation_calibrated"_s) &&
        appliedParams.value(u"commutation_calibrated"_s).toInt() == 0) {
      return true;
    }
    return !encoderValid();
  }

  bool openLoopUnsupported() const {
    return mode == guide::SpinMode::OpenLoop && !infoReply.isEmpty() &&
           infoReply.value(u"open_loop"_s).toInt(0) == 0;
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
    } else {
      for (const auto& s : kOuterSpecs) keys << QString::fromLatin1(s.key);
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

  QString parameterReadbackLabel(const QStringList& keys, bool dirty) const {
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
    t.outerCmd = outerCmd;
    t.excitation = excitation;
    t.stepPeriodSec = stepPeriodSec;
    t.durationMode = durationMode;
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
    t.parameters = appliedParams;
    return t;
  }

  void appendScopePoint(double t, double iq, double iqRef, double spd,
                        double spdRef, double pos, double posRef) {
    ScopePoint pt{t, iq, iqRef, spd, spdRef, pos, posRef};
    if (!scopeHistory.isEmpty() && pt.t <= scopeHistory.last().t) {
      pt.t = scopeHistory.last().t + 0.01;
    }
    scopeHistory.push_back(pt);
    while (scopeHistory.size() > kMaxScopeSamples) scopeHistory.removeFirst();
  }

  void resetIdleScopePreview() {
    scopeHistory.clear();
    const double qNan = std::numeric_limits<double>::quiet_NaN();
    const double iqRef =
        mode == guide::SpinMode::Current ? iqSpin->value() : qNan;
    const double spdRef =
        mode == guide::SpinMode::OpenLoop
            ? olDir * olSpeedRps
            : (mode == guide::SpinMode::Outer &&
                       outerCmd == guide::SpinOuterCmd::Velocity
                   ? velDir * velSpeedRps
                   : qNan);
    const double posRef = (mode == guide::SpinMode::Outer &&
                           outerCmd == guide::SpinOuterCmd::Position)
                              ? posMoveSpin->value()
                              : qNan;
    const bool enc = encoderValid();
    appendScopePoint(0.0, 0.0, iqRef, enc ? 0.0 : qNan, enc ? spdRef : qNan,
                     enc ? 0.0 : qNan, enc ? posRef : qNan);
    updateWavePlot(false);
  }

  void updateWavePlot(bool running) {
    QVector<QPointF> iqPts, iqRefPts, spdPts, spdRefPts, posPts, posRefPts;
    iqPts.reserve(scopeHistory.size());
    iqRefPts.reserve(scopeHistory.size());
    spdPts.reserve(scopeHistory.size());
    spdRefPts.reserve(scopeHistory.size());
    posPts.reserve(scopeHistory.size());
    posRefPts.reserve(scopeHistory.size());
    for (const auto& pt : scopeHistory) {
      iqPts.append({pt.t, pt.iq});
      iqRefPts.append({pt.t, pt.iqRef});
      spdPts.append({pt.t, pt.spd});
      spdRefPts.append({pt.t, pt.spdRef});
      posPts.append({pt.t, pt.pos});
      posRefPts.append({pt.t, pt.posRef});
    }
    QVector<WavePlotChannel> channels{
        {u"电流 Iq"_s, u"A"_s, iqPts, {}, false, 4},
        {u"电流参考"_s, u"A"_s, iqRefPts, {}, false, 4, true},
        {u"实测转速"_s, u"圈/s"_s, spdPts, {}, false, 3},
        {u"目标转速"_s, u"圈/s"_s, spdRefPts, {}, false, 3, true},
        {u"实测位置"_s, u"圈"_s, posPts, {}, false, 6},
        {u"参考位置"_s, u"圈"_s, posRefPts, {}, false, 6, true},
    };
    const double endS = scopeHistory.isEmpty()
                            ? kWindowSpanSec
                            : std::max(kWindowSpanSec, scopeHistory.last().t);
    const double startS = std::max(0.0, endS - kWindowSpanSec);
    wavePlot->setLiveWindow(std::move(channels), startS, endS, running);
  }

  void addParamCell(QGridLayout* grid, int row, int col,
                    const ParamFieldSpec& spec,
                    std::vector<ParamCellWidgets>& list) {
    auto* cell = new QWidget;
    cell->setObjectName(u"spinParamCell"_s);
    auto* box = new QVBoxLayout(cell);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(4);
    auto* nameLbl =
        MakeLabel(QString::fromUtf16(spec.label), u"spinCellLabel"_s);
    box->addWidget(nameLbl);

    auto* ctrl = new QHBoxLayout;
    ctrl->setSpacing(6);
    auto* spin = new QDoubleSpinBox;
    spin->setObjectName(u"spinParam-"_s + QString::fromLatin1(spec.key));
    spin->setAccessibleName(QString::fromUtf16(spec.label));
    spin->setButtonSymbols(QAbstractSpinBox::UpDownArrows);
    spin->setAlignment(Qt::AlignRight);
    spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    spin->setRange(spec.minVal, spec.maxVal);
    spin->setSingleStep(spec.step);
    spin->setDecimals(spec.decimals);
    spin->setValue(spec.defaultVal);
    ctrl->addWidget(spin, 1);
    if (QString::fromUtf16(spec.unit).length() > 0) {
      ctrl->addWidget(
          MakeLabel(QString::fromUtf16(spec.unit), u"spinCellUnit"_s));
    }
    box->addLayout(ctrl);

    const QString key = QString::fromLatin1(spec.key);
    QObject::connect(spin, &QDoubleSpinBox::valueChanged, owner,
                     [this, key](double val) {
                       if (updatingEditors) return;
                       draftParams.insert(key, val);
                       syncMatchingEditors(key, val);
                       refreshParamBadges();
                     });
    grid->addWidget(cell, row, col);
    list.push_back({spec, spin});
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
    modeRow->setContentsMargins(16, 6, 16, 6);
    modeRow->setSpacing(8);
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
      modeRow->addWidget(btn, 1);
    }
    modeTag = MakeLabel(u"电流内环"_s, u"spinModeTag"_s);
    modeRow->addWidget(modeTag);
    ctrlLayout->addWidget(modeBar);
    ctrlLayout->addWidget(MakeDivider());

    // 2. 条件状态阻断/提示条
    banner = new QFrame;
    banner->setObjectName(u"spinBanner"_s);
    banner->setProperty("tone", u"info"_s);
    auto* bannerRow = new QHBoxLayout(banner);
    bannerRow->setContentsMargins(14, 7, 14, 7);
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
    heroLayout->setContentsMargins(16, 8, 16, 8);
    heroLayout->setSpacing(4);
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
    olVoltageSpin = new QDoubleSpinBox;
    olVoltageSpin->setObjectName(u"spinOlVoltageSpin"_s);
    olVoltageSpin->setRange(0.0, 12.0);
    olVoltageSpin->setSingleStep(0.1);
    olVoltageSpin->setDecimals(1);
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
    const std::array<const char16_t*, 3> olUnitLabels{u"圈/s", u"RPM",
                                                      u"Hz（电气）"};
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
    olSpeedSpin = new QDoubleSpinBox;
    olSpeedSpin->setObjectName(u"spinOlSpeedSpin"_s);
    olSpeedSpin->setRange(0.5, 50.0);
    olSpeedSpin->setSingleStep(0.5);
    olSpeedSpin->setDecimals(1);
    olSpeedSpin->setValue(6.0);
    olSRow->addWidget(olSpeedSpin);
    olSpeedUnitLbl = MakeLabel(u"圈/s"_s, u"spinUnit"_s);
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
    iqSpin = new QDoubleSpinBox;
    iqSpin->setObjectName(u"spinIqSpin"_s);
    iqSpin->setRange(-2.0, 2.0);
    iqSpin->setSingleStep(0.05);
    iqSpin->setDecimals(2);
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
    outerCol->setSpacing(6);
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
    velRpsBtn = new QPushButton(u"圈/s"_s);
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
    outerHead->addStretch();

    posMoveSpin = new QDoubleSpinBox;
    posMoveSpin->setObjectName(u"spinPosMoveSpin"_s);
    posMoveSpin->setRange(-20.0, 20.0);
    posMoveSpin->setSingleStep(0.1);
    posMoveSpin->setDecimals(2);
    posMoveSpin->setValue(1.0);
    posMoveUnitLbl = MakeLabel(u"圈"_s, u"spinUnit"_s);
    sendMoveBtn = new QPushButton(u"发送"_s);
    sendMoveBtn->setObjectName(u"spinSendMoveBtn"_s);
    outerHead->addWidget(posMoveSpin);
    outerHead->addWidget(posMoveUnitLbl);
    outerHead->addWidget(sendMoveBtn);

    velDirBtn = new QPushButton(u"正转"_s);
    velDirBtn->setObjectName(u"spinVelDirBtn"_s);
    velSpeedSpin = new QDoubleSpinBox;
    velSpeedSpin->setObjectName(u"spinVelSpeedSpin"_s);
    velSpeedSpin->setRange(0.5, 50.0);
    velSpeedSpin->setSingleStep(0.5);
    velSpeedSpin->setDecimals(1);
    velSpeedSpin->setValue(6.0);
    velUnitLbl = MakeLabel(u"圈/s"_s, u"spinUnit"_s);
    outerHead->addWidget(velDirBtn);
    outerHead->addWidget(velSpeedSpin);
    outerHead->addWidget(velUnitLbl);
    outerCol->addLayout(outerHead);

    outerInputStack = new QStackedWidget;
    auto* posBody = new QWidget;
    auto* posBodyLayout = new QVBoxLayout(posBody);
    posBodyLayout->setContentsMargins(0, 0, 0, 0);
    posBodyLayout->setSpacing(4);
    auto* posPresetRow = new QHBoxLayout;
    for (double pm : {-2.0, -1.0, -0.5, 0.5, 1.0, 2.0}) {
      auto* b = new QPushButton(
          u"%1 圈"_s.arg(pm > 0 ? u"+"_s + QString::number(pm, 'g', 3)
                                : QString::number(pm, 'g', 3)));
      b->setProperty("spinPreset", true);
      posPresetBtns.append({pm, b});
      posPresetRow->addWidget(b);
      QObject::connect(b, &QPushButton::clicked, owner, [this, pm] {
        posMoveSpin->setValue(pm);
        if (phase == guide::SpinPhase::Running)
          emit owner->relativeMoveRequested(pm);
      });
    }
    posPresetRow->addStretch();
    posBodyLayout->addLayout(posPresetRow);
    posMoveSlider = new QSlider(Qt::Horizontal);
    posMoveSlider->setObjectName(u"spinPosMoveSlider"_s);
    posMoveSlider->setRange(-500, 500);
    posMoveSlider->setValue(100);
    posBodyLayout->addWidget(posMoveSlider);
    outerInputStack->addWidget(posBody);

    auto* velBody = new QWidget;
    auto* velBodyLayout = new QVBoxLayout(velBody);
    velBodyLayout->setContentsMargins(0, 0, 0, 0);
    velBodyLayout->setSpacing(4);
    auto* velPresetRow = new QHBoxLayout;
    for (double vs : {2.0, 5.0, 10.0, 20.0}) {
      auto* b = new QPushButton(u"%1 圈/s"_s.arg(vs, 0, 'f', 0));
      b->setProperty("spinPreset", true);
      velPresetBtns.append({vs, b});
      velPresetRow->addWidget(b);
      QObject::connect(b, &QPushButton::clicked, owner, [this, vs] {
        velSpeedRps = vs;
        const QSignalBlocker sb(velSpeedSpin);
        velSpeedSpin->setValue(speedToUnit(vs, velUnit));
        syncSlidersFromState();
        notifyTargetChange();
      });
    }
    velPresetRow->addStretch();
    velBodyLayout->addLayout(velPresetRow);
    velSpeedSlider = new QSlider(Qt::Horizontal);
    velSpeedSlider->setObjectName(u"spinVelSpeedSlider"_s);
    velSpeedSlider->setRange(5, 500);
    velSpeedSlider->setValue(60);
    velBodyLayout->addWidget(velSpeedSlider);
    velEquivLabel = MakeLabel({}, u"spinSubNote"_s);
    velBodyLayout->addWidget(velEquivLabel);
    outerInputStack->addWidget(velBody);
    outerCol->addWidget(outerInputStack);
    targetStack->addWidget(outerPage);

    targetStack->setCurrentIndex(1);
    heroLayout->addWidget(targetStack);

    // 共享时长 + 激励条
    auto* durRow = new QHBoxLayout;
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
    durationSpin = new QDoubleSpinBox;
    durationSpin->setObjectName(u"spinDurationSpin"_s);
    durationSpin->setRange(0.5, 60.0);
    durationSpin->setSingleStep(0.5);
    durationSpin->setDecimals(1);
    durationSpin->setValue(5.0);
    durationUnitLbl = MakeLabel(u"s"_s, u"spinUnit"_s);
    contHeartbeatLbl = MakeLabel(u"心跳 75 ms"_s, u"spinWarnTag"_s);
    durRow->addWidget(durationSpin);
    durRow->addWidget(durationUnitLbl);
    durRow->addWidget(contHeartbeatLbl);
    durRow->addStretch();

    durRow->addWidget(MakeLabel(u"激励"_s, u"spinZoneTitle"_s));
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
    durRow->addWidget(exciteConstBtn);
    durRow->addWidget(exciteStepBtn);
    durRow->addWidget(stepPeriodBtn);
    heroLayout->addLayout(durRow);

    ctrlLayout->addWidget(heroBand);
    ctrlLayout->addWidget(MakeDivider());

    // 4. 双裕量仪条
    auto* metersBand = new QFrame;
    metersBand->setObjectName(u"spinMetersBand"_s);
    auto* mGrid = new QGridLayout(metersBand);
    mGrid->setContentsMargins(16, 8, 16, 8);
    mGrid->setHorizontalSpacing(14);
    mGrid->setVerticalSpacing(3);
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
    pLayout->setContentsMargins(16, 6, 16, 6);
    pLayout->setSpacing(6);
    auto* pHead = new QHBoxLayout;
    pHead->setSpacing(6);
    paramsTitleLbl = MakeLabel(u"电流环参数"_s, u"spinZoneTitle"_s);
    paramsSyncLbl = MakeLabel(u"未读回"_s, u"spinParamsSync"_s);
    resetParamsBtn = new QPushButton(u"重置"_s);
    resetParamsBtn->setObjectName(u"spinResetParams"_s);
    applyParamsBtn = new QPushButton(u"写入 RAM"_s);
    applyParamsBtn->setObjectName(u"spinApplyParams"_s);
    pHead->addWidget(paramsTitleLbl);
    pHead->addWidget(paramsSyncLbl);
    pHead->addStretch();
    pHead->addWidget(resetParamsBtn);
    pHead->addWidget(applyParamsBtn);
    pLayout->addLayout(pHead);

    paramsStack = new GuidePageStack;
    paramsStack->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);

    // 5a. 开环参数页
    auto* pOpen = new QWidget;
    auto* pOpenGrid = new QGridLayout(pOpen);
    pOpenGrid->setContentsMargins(0, 0, 0, 0);
    pOpenGrid->setSpacing(14);
    for (int i = 0; i < int(kBenchSpecs.size()); ++i) {
      addParamCell(pOpenGrid, i / 3, i % 3, kBenchSpecs[i], paramWidgets);
    }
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
                         1);
    pOpenGrid->addWidget(makeReadonlyCell(u"看门狗"_s, readonlyWatchdogLbl), 1,
                         2);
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
                         draftParams.insert(fk, checked ? 1 : 0);
                         refreshParamBadges();
                       });
    }
    ffBox->addLayout(ffRow);
    pCurGrid->addWidget(ffCell, 1, 2);
    paramsStack->addWidget(pCur);

    // 5c. 位置外环参数页
    auto* pOuter = new QWidget;
    auto* pOuterGroups = new QVBoxLayout(pOuter);
    pOuterGroups->setContentsMargins(0, 0, 0, 0);
    pOuterGroups->setSpacing(6);
    auto addOuterGroup = [&](const QString& id, const QString& title,
                             const std::vector<int>& indices) {
      auto* group = new QWidget;
      group->setObjectName(u"spinParamGroup"_s);
      group->setProperty("group", id);
      auto* groupBox = new QHBoxLayout(group);
      groupBox->setContentsMargins(0, 0, 0, 0);
      groupBox->setSpacing(12);
      auto* groupTitle = MakeLabel(title, u"spinParamGroupTitle"_s);
      groupTitle->setFixedWidth(58);
      groupBox->addWidget(groupTitle, 0, Qt::AlignTop);
      auto* grid = new QGridLayout;
      grid->setHorizontalSpacing(14);
      for (int col = 0; col < int(indices.size()); ++col) {
        addParamCell(grid, 0, col, kOuterSpecs[indices[col]], paramWidgets);
        // 末项 Kt 的单位更长，单行约束组给它稍多宽度，避免小窗口裁掉数字。
        grid->setColumnStretch(
            col, id == u"limits"_s && col == int(indices.size()) - 1 ? 11 : 10);
      }
      groupBox->addLayout(grid, 1);
      pOuterGroups->addWidget(group);
    };
    addOuterGroup(u"gain"_s, u"反馈增益"_s, {0, 1, 2});
    addOuterGroup(u"trajectory"_s, u"轨迹"_s, {3, 4});
    addOuterGroup(u"limits"_s, u"约束"_s, {5, 6, 7, 8});
    paramsStack->addWidget(pOuter);
    paramsStack->setCurrentIndex(1);
    pLayout->addWidget(paramsStack);

    benchFooter = new QWidget;
    auto* bFootRow = new QHBoxLayout(benchFooter);
    bFootRow->setContentsMargins(0, 2, 0, 0);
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
    dockCol->setContentsMargins(16, 8, 16, 8);
    dockCol->setSpacing(8);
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
    scopeCol->setSpacing(12);

    auto* kpiCard = new QFrame;
    kpiCard->setObjectName(u"spinKpiBar"_s);
    auto* kpiGrid = new QGridLayout(kpiCard);
    kpiGrid->setContentsMargins(14, 8, 14, 8);
    kpiGrid->setHorizontalSpacing(14);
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
    scopeCol->addWidget(kpiCard);

    auto* scopeCard = new QFrame;
    scopeCard->setObjectName(u"spinScopeCard"_s);
    auto* scopeLayout = new QVBoxLayout(scopeCard);
    scopeLayout->setContentsMargins(0, 0, 0, 0);
    scopeLayout->setSpacing(8);
    auto* scopeHead = new QHBoxLayout;
    scopeHead->setContentsMargins(12, 8, 12, 0);
    scopeHead->setSpacing(8);
    scopeTitle = MakeLabel(u"待机预览"_s, u"spinScopeTitle"_s);
    scopeSample = MakeLabel({}, u"spinScopeSample"_s);
    scopeHead->addWidget(scopeTitle);
    scopeHead->addStretch();
    scopeHead->addWidget(scopeSample);
    scopeLayout->addLayout(scopeHead);

    wavePlot = new WavePlot;
    wavePlot->setObjectName(u"spinWavePlot"_s);
    wavePlot->setCompact(true);
    wavePlot->setMinimumHeight(348);
    scopeLayout->addWidget(wavePlot, 1);
    scopeCol->addWidget(scopeCard, 1);

    auto* metaCard = new QFrame;
    metaCard->setObjectName(u"spinMetaBar"_s);
    auto* metaCol = new QVBoxLayout(metaCard);
    metaCol->setContentsMargins(12, 8, 12, 8);
    metaCol->setSpacing(5);
    runProgressBar = new QProgressBar;
    runProgressBar->setObjectName(u"spinProgressBar"_s);
    runProgressBar->setTextVisible(false);
    runProgressBar->setFixedHeight(5);
    runProgressBar->setRange(0, 1000);
    metaCol->addWidget(runProgressBar);

    auto* metaRow = new QHBoxLayout;
    metaRow->setSpacing(12);
    progressLbl = MakeLabel(u"待机"_s, u"spinSubNote"_s);
    axisMetaLbl = MakeLabel(u"状态 IDLE"_s, u"spinSubNote"_s);
    busIdMetaLbl = MakeLabel(u"母线 12.4 V · Id +0.00 A"_s, u"spinSubNote"_s);
    linkMetaLbl = MakeLabel(u"演示 · 编码有效"_s, u"spinSubNote"_s);
    detailsBtn = new QPushButton(u"设备详情…"_s);
    detailsBtn->setObjectName(u"spinDetailsBtn"_s);
    metaRow->addWidget(progressLbl);
    metaRow->addWidget(axisMetaLbl);
    metaRow->addWidget(busIdMetaLbl);
    metaRow->addWidget(linkMetaLbl, 1);
    metaRow->addWidget(detailsBtn);
    metaCol->addLayout(metaRow);
    scopeCol->addWidget(metaCard);

    rootLayout->addWidget(scopePane, 54);

    // ── 台架参数模态弹窗（电流 / 外环模式下停机编辑） ──
    benchDialog = new QDialog(owner);
    benchDialog->setObjectName(u"spinBenchDialog"_s);
    benchDialog->setWindowTitle(u"台架参数"_s);
    benchDialog->resize(440, 260);
    auto* dlgLayout = new QVBoxLayout(benchDialog);
    dlgLayout->addWidget(MakeLabel(
        u"停机状态下可写入 RAM 调参；停机斜坡与看门狗为固件保护项。"_s,
        u"muted"_s));
    auto* dlgGrid = new QGridLayout;
    for (int i = 0; i < int(kBenchSpecs.size()); ++i) {
      addParamCell(dlgGrid, i / 2, i % 2, kBenchSpecs[i], dialogParamWidgets);
    }
    dlgLayout->addLayout(dlgGrid);
    auto* dlgFoot = new QHBoxLayout;
    dialogSyncLbl = MakeLabel(u"未读回"_s, u"spinParamsSync"_s);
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
          spin != durationSpin)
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
                       {
                         const QSignalBlocker b(confirmCheck);
                         confirmCheck->setChecked(false);
                       }
                       resetIdleScopePreview();
                       refreshAll();
                     });

    QObject::connect(outerCmdGroup, &QButtonGroup::idClicked, owner,
                     [this](int id) {
                       outerCmd = id == 0 ? guide::SpinOuterCmd::Position
                                          : guide::SpinOuterCmd::Velocity;
                       if (!isBusy() && !hasRunTrace) resetIdleScopePreview();
                       refreshAll();
                       notifyTargetChange();
                     });

    QObject::connect(exciteGroup, &QButtonGroup::idClicked, owner,
                     [this](int id) {
                       if (isBusy()) return;
                       excitation = id == 0 ? guide::SpinExcitation::Constant
                                            : guide::SpinExcitation::Step;
                       refreshAll();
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
      refreshAll();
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
      refreshAll();
      notifyTargetChange();
    });

    QObject::connect(velDirBtn, &QPushButton::clicked, owner, [this] {
      if (phase == guide::SpinPhase::Stopping) return;
      velDir = velDir > 0 ? -1 : 1;
      if (!isBusy() && !hasRunTrace) resetIdleScopePreview();
      refreshAll();
      notifyTargetChange();
    });

    QObject::connect(olVoltageSpin, &QDoubleSpinBox::valueChanged, owner,
                     [this](double v) {
                       if (syncingControls) return;
                       syncingControls = true;
                       olVoltageSlider->setValue(int(std::lround(v * 10.0)));
                       syncingControls = false;
                       refreshAll();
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
          if (!isBusy() && !hasRunTrace) resetIdleScopePreview();
          refreshAll();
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
                       if (!isBusy() && !hasRunTrace) resetIdleScopePreview();
                       refreshAll();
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
                       if (!isBusy() && !hasRunTrace) resetIdleScopePreview();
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
                       velSpeedRps = std::clamp(speedRpsFromUnit(disp, velUnit),
                                                0.2, 100.0);
                       syncSlidersFromState();
                       if (!isBusy() && !hasRunTrace) resetIdleScopePreview();
                       refreshAll();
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
      for (const auto& k : activeParamKeys()) {
        draftParams.insert(k, appliedParams.value(k));
      }
      syncParamEditors();
      refreshParamBadges();
    });
    QObject::connect(applyParamsBtn, &QPushButton::clicked, owner, [this] {
      if (!canEditRam()) return;
      const auto diff = dirtyValues(activeParamKeys());
      if (!diff.isEmpty()) emit owner->writeParametersRequested(diff);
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
          refreshAll();
        }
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

  void notifyTargetChange() {
    if (phase == guide::SpinPhase::Running) {
      emit owner->targetUpdated(buildTarget());
    }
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
      olSpeedSpin->setDecimals(0);
      olSpeedSlider->setRange(30, 3000);
      olSpeedUnitLbl->setText(u"RPM"_s);
    } else if (olUnit == SpeedUnit::Hz) {
      olSpeedSpin->setRange(1.0, 50.0 * pp);
      olSpeedSpin->setSingleStep(1.0);
      olSpeedSpin->setDecimals(1);
      olSpeedSlider->setRange(1, 50 * pp);
      olSpeedUnitLbl->setText(u"Hz（电气）"_s);
    } else {
      olSpeedSpin->setRange(0.5, 50.0);
      olSpeedSpin->setSingleStep(0.5);
      olSpeedSpin->setDecimals(1);
      olSpeedSlider->setRange(5, 500);
      olSpeedUnitLbl->setText(u"圈/s"_s);
    }
    olSpeedSpin->setValue(speedToUnit(olSpeedRps, olUnit));

    const double maxSpd =
        std::max(0.5, appliedValue(u"velocity_limit_turns_s"_s, 20.0));
    if (velUnit == SpeedUnit::Rpm) {
      velSpeedSpin->setRange(10.0, maxSpd * 60.0);
      velSpeedSpin->setSingleStep(30.0);
      velSpeedSpin->setDecimals(0);
      velSpeedSlider->setRange(10, int(std::floor(maxSpd * 60.0)));
      velUnitLbl->setText(u"RPM"_s);
    } else {
      velSpeedSpin->setRange(0.2, maxSpd);
      velSpeedSpin->setSingleStep(0.5);
      velSpeedSpin->setDecimals(1);
      velSpeedSlider->setRange(2, int(std::floor(maxSpd * 10.0)));
      velUnitLbl->setText(u"圈/s"_s);
    }
    velSpeedSpin->setValue(std::clamp(speedToUnit(velSpeedRps, velUnit),
                                      velSpeedSpin->minimum(),
                                      velSpeedSpin->maximum()));
    for (const auto& pair : velPresetBtns)
      pair.second->setVisible(pair.first <= maxSpd + 1e-4);

    syncingControls = false;
    syncSlidersFromState();
  }

  void refreshParamBadges() {
    const auto activeKeys = activeParamKeys();
    const auto activeDirty = dirtyValues(activeKeys);
    const bool hasDirty = !activeDirty.isEmpty();
    paramsSyncLbl->setText(parameterReadbackLabel(activeKeys, hasDirty));
    paramsSyncLbl->setProperty("dirty", hasDirty);
    paramsSyncLbl->style()->unpolish(paramsSyncLbl);
    paramsSyncLbl->style()->polish(paramsSyncLbl);

    QStringList benchKeys;
    for (const auto& s : kBenchSpecs) benchKeys << QString::fromLatin1(s.key);
    const bool benchDirty = !dirtyValues(benchKeys).isEmpty();
    dialogSyncLbl->setText(parameterReadbackLabel(benchKeys, benchDirty));
    dialogSyncLbl->setProperty("dirty", benchDirty);
    dialogSyncLbl->style()->unpolish(dialogSyncLbl);
    dialogSyncLbl->style()->polish(dialogSyncLbl);
    dialogApplyBtn->setEnabled(canEditRam() && benchDirty);

    const bool lockAllParams = !canEditRam();
    applyParamsBtn->setEnabled(!lockAllParams && hasDirty);
    resetParamsBtn->setEnabled(!lockAllParams);
    for (auto& w : paramWidgets) {
      w.spin->setEnabled(!lockAllParams);
    }
    for (auto& w : dialogParamWidgets) {
      w.spin->setEnabled(!lockAllParams);
    }
    for (auto* b : ffButtons) b->setEnabled(!lockAllParams);

    const double vbus = appliedValue(u"bus_voltage_v"_s, 12.4);
    const double iLim = appliedValue(u"current_limit_a"_s, 2.0);
    const double iTrip = appliedValue(u"trip_current_a"_s, 3.0);
    const QString suffix = benchDirty ? u"（待写入）"_s : QString{};
    benchSummaryLbl->setText(
        u"台架 %1 V · 限流 %2 A · 跳闸 %3 A · %4 对极%5"_s.arg(vbus, 0, 'f', 1)
            .arg(iLim, 0, 'f', 1)
            .arg(iTrip, 0, 'f', 1)
            .arg(activePolePairs())
            .arg(suffix));
    readonlyRampLbl->setText(
        u"%1 A/s"_s.arg(appliedValue(u"stop_ramp_a_s"_s, 1.0), 0, 'f', 1));
    readonlyWatchdogLbl->setText(u"%1 ms"_s.arg(
        int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0)))));
  }

  void refreshBanner() {
    blockerActionId.clear();
    QString tone = u"info"_s;
    QString msg;
    QString actLabel;

    if (!connAvailable) {
      tone = u"danger"_s;
      msg = u"链路未连接：请先在顶部栏连接串口、CAN 或切换演练数据源。"_s;
    } else if (unknownOut) {
      tone = u"danger"_s;
      msg = u"历史输出状态未知：请独立断电并在状态核对后人工恢复。"_s;
    } else if (isRemoteActive()) {
      msg = u"检测到远端正在控制输出：当前仅可监视遥测或触发急停。"_s;
    } else if (extBusy) {
      tone = u"warning"_s;
      msg = u"其他调试任务正在占用连接，请等待当前流程结束。"_s;
    } else if (phase == guide::SpinPhase::Uncertain) {
      tone = u"warning"_s;
      msg = phaseDetail.isEmpty()
                ? u"指令或停机确认超时，输出状态未知，请读取状态或急停。"_s
                : phaseDetail;
      blockerActionId = u"reprobe"_s;
      actLabel = u"读取状态"_s;
    } else if (phase == guide::SpinPhase::Fault ||
               statusReply.value(u"state"_s) == u"fault"_s ||
               TruthFlag(statusReply, u"fault"_s) ||
               TruthFlag(statusReply, u"board_fault"_s)) {
      tone = u"danger"_s;
      msg = phaseDetail.isEmpty()
                ? u"设备故障锁存，排查异常后可点击清除故障。"_s
                : phaseDetail;
      blockerActionId = u"clear-fault"_s;
      actLabel = u"清除故障"_s;
    } else if (openLoopUnsupported()) {
      tone = u"warning"_s;
      msg =
          u"当前固件未声明开环支持（info.open_loop=0），请升级固件或切换闭环模式。"_s;
    } else if (mode != guide::SpinMode::OpenLoop && closedLoopBlocked()) {
      tone = u"warning"_s;
      const auto action =
          mode == guide::SpinMode::Current ? u"current"_s : u"position"_s;
      const auto reason =
          readinessReply.value(action).toObject().value(u"reason"_s).toString();
      msg = reason.isEmpty()
                ? (!encoderValid()
                       ? u"无编码器反馈：请查看设备详情，核对编码器采样状态。"_s
                       : u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s)
                : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
      const bool canTryOpen =
          reason == u"commutation"_s || reason == u"phase_resistance"_s ||
          reason == u"phase_inductance"_s || reason == u"encoder_sample"_s;
      blockerActionId = canTryOpen ? u"switch-open"_s : u"details"_s;
      actLabel = canTryOpen ? u"切到开环"_s : u"查看详情"_s;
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
    banner->setProperty("tone", tone);
    banner->style()->unpolish(banner);
    banner->style()->polish(banner);
    bannerText->setText(msg);
    bannerActionBtn->setVisible(!actLabel.isEmpty());
    bannerActionBtn->setText(actLabel);
    banner->show();
  }

  void refreshButtons() {
    const bool busy = isBusy();
    const bool locked =
        !connAvailable || extBusy || unknownOut || isRemoteActive();

    for (auto* b : modeGroup->buttons()) b->setEnabled(!busy && !locked);
    durTimedBtn->setEnabled(!busy && !locked);
    durContBtn->setEnabled(!busy && !locked);
    durationSpin->setEnabled(!busy && !locked &&
                             durationMode == guide::SpinDurationMode::Timed);
    durationSpin->setVisible(durationMode == guide::SpinDurationMode::Timed);
    durationUnitLbl->setVisible(durationMode == guide::SpinDurationMode::Timed);
    contHeartbeatLbl->setVisible(durationMode ==
                                 guide::SpinDurationMode::Continuous);

    exciteConstBtn->setEnabled(!busy && !locked);
    exciteStepBtn->setEnabled(!busy && !locked);
    stepPeriodBtn->setVisible(excitation == guide::SpinExcitation::Step);
    stepPeriodBtn->setEnabled(!busy && !locked);
    stepPeriodBtn->setText(u"%1s"_s.arg(stepPeriodSec, 0, 'f', 0));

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
    outerPosBtn->setEnabled(!targetLocked);
    outerVelBtn->setEnabled(!targetLocked);
    posMoveSpin->setVisible(outerPos);
    posMoveUnitLbl->setVisible(outerPos);
    sendMoveBtn->setVisible(outerPos && phase == guide::SpinPhase::Running);
    posMoveSpin->setEnabled(!targetLocked);
    posMoveSlider->setEnabled(!targetLocked);
    sendMoveBtn->setEnabled(phase == guide::SpinPhase::Running && outerPos);
    for (const auto& p : posPresetBtns) p.second->setEnabled(!targetLocked);

    velRpsBtn->setVisible(!outerPos);
    velRpmBtn->setVisible(!outerPos);
    velDirBtn->setVisible(!outerPos);
    velSpeedSpin->setVisible(!outerPos);
    velUnitLbl->setVisible(!outerPos);
    velDirBtn->setEnabled(!targetLocked);
    velSpeedSpin->setEnabled(!targetLocked);
    velSpeedSlider->setEnabled(!targetLocked);
    for (const auto& p : velPresetBtns) p.second->setEnabled(!targetLocked);
    outerInputStack->setCurrentIndex(outerPos ? 0 : 1);

    const bool blocked = busy || locked || phase == guide::SpinPhase::Fault ||
                         phase == guide::SpinPhase::Uncertain ||
                         statusReply.value(u"state"_s) == u"fault"_s ||
                         TruthFlag(statusReply, u"fault"_s) ||
                         TruthFlag(statusReply, u"board_fault"_s) ||
                         closedLoopBlocked() || openLoopUnsupported();
    confirmCheck->setEnabled(!busy && !locked);
    startBtn->setEnabled(!blocked && confirmCheck->isChecked());
    stopBtn->setEnabled(phase == guide::SpinPhase::Running);
    estopBtn->setEnabled(connAvailable || phase == guide::SpinPhase::Running ||
                         phase == guide::SpinPhase::Stopping);
  }

  void refreshAll() {
    const int idx = static_cast<int>(mode);
    targetStack->setCurrentIndex(idx);
    paramsStack->setCurrentIndex(idx);
    benchFooter->setVisible(mode != guide::SpinMode::OpenLoop);

    modeTag->setText(mode == guide::SpinMode::OpenLoop  ? u"电压矢量"_s
                     : mode == guide::SpinMode::Current ? u"电流内环"_s
                                                        : u"位置外环"_s);
    paramsTitleLbl->setText(mode == guide::SpinMode::OpenLoop ? u"台架参数"_s
                            : mode == guide::SpinMode::Current
                                ? u"电流环参数"_s
                                : u"位置外环参数"_s);

    olDirBtn->setText(olDir > 0 ? u"正转"_s : u"反转"_s);
    velDirBtn->setText(velDir > 0 ? u"正转"_s : u"反转"_s);
    const int pp = activePolePairs();
    const double sRps = olDir * olSpeedRps;
    olEquivLabel->setText(u"= %1 圈/s · %2 RPM · %3 Hz（电气，%4 对极）"_s
                              .arg(FormatSigned(sRps, 1))
                              .arg(int(std::lround(sRps * 60.0)))
                              .arg(FormatSigned(sRps * pp, 1))
                              .arg(pp));
    velEquivLabel->setText(
        u"= %1 圈/s · %2 RPM（上限 %3 圈/s）"_s
            .arg(FormatSigned(velDir * velSpeedRps, 1))
            .arg(int(std::lround(velDir * velSpeedRps * 60.0)))
            .arg(appliedValue(u"velocity_limit_turns_s"_s, 20.0), 0, 'f', 1));

    refreshBanner();
    refreshParamBadges();
    refreshButtons();
    scopeTitle->setText(!connAvailable ? u"连接断开 · 保留记录"_s
                        : unknownOut || phase == guide::SpinPhase::Uncertain
                            ? u"输出未知 · 保留记录"_s
                        : isBusy()    ? u"运行记录"_s
                        : hasRunTrace ? u"上次运行"_s
                                      : u"待机预览"_s);
    scopeSample->setText(isSimulation ? u"30 s · 5 Hz 演练状态"_s
                                      : u"30 s · 5 Hz 状态抽样"_s);
  }

  struct ScopePoint {
    double t = 0.0;
    double iq = 0.0;
    double iqRef = 0.0;
    double spd = 0.0;
    double spdRef = 0.0;
    double pos = 0.0;
    double posRef = 0.0;
  };

  GuideSpinPanel* owner = nullptr;
  QBoxLayout* rootLayout = nullptr;
  QFrame* ctrlCard = nullptr;
  QWidget* scopePane = nullptr;

  QButtonGroup* modeGroup = nullptr;
  QLabel* modeTag = nullptr;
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
  QButtonGroup* velUnitGroup = nullptr;
  QPushButton* velRpsBtn = nullptr;
  QPushButton* velRpmBtn = nullptr;
  QStackedWidget* outerInputStack = nullptr;
  QDoubleSpinBox* posMoveSpin = nullptr;
  QSlider* posMoveSlider = nullptr;
  QLabel* posMoveUnitLbl = nullptr;
  QPushButton* sendMoveBtn = nullptr;
  QVector<std::pair<double, QPushButton*>> posPresetBtns;
  QPushButton* velDirBtn = nullptr;
  QDoubleSpinBox* velSpeedSpin = nullptr;
  QSlider* velSpeedSlider = nullptr;
  QLabel* velUnitLbl = nullptr;
  QLabel* velEquivLabel = nullptr;
  QVector<std::pair<double, QPushButton*>> velPresetBtns;

  QButtonGroup* durModeGroup = nullptr;
  QPushButton* durTimedBtn = nullptr;
  QPushButton* durContBtn = nullptr;
  QDoubleSpinBox* durationSpin = nullptr;
  QLabel* durationUnitLbl = nullptr;
  QLabel* contHeartbeatLbl = nullptr;
  QButtonGroup* exciteGroup = nullptr;
  QPushButton* exciteConstBtn = nullptr;
  QPushButton* exciteStepBtn = nullptr;
  QPushButton* stepPeriodBtn = nullptr;

  QProgressBar* iqMeterBar = nullptr;
  QLabel* iqMeterVal = nullptr;
  QLabel* auxMeterLabel = nullptr;
  QProgressBar* auxMeterBar = nullptr;
  QLabel* auxMeterVal = nullptr;

  QLabel* paramsTitleLbl = nullptr;
  QLabel* paramsSyncLbl = nullptr;
  QPushButton* resetParamsBtn = nullptr;
  QPushButton* applyParamsBtn = nullptr;
  GuidePageStack* paramsStack = nullptr;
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
  QLabel* scopeTitle = nullptr;
  QLabel* scopeSample = nullptr;
  WavePlot* wavePlot = nullptr;
  QProgressBar* runProgressBar = nullptr;
  QLabel* progressLbl = nullptr;
  QLabel* axisMetaLbl = nullptr;
  QLabel* busIdMetaLbl = nullptr;
  QLabel* linkMetaLbl = nullptr;
  QPushButton* detailsBtn = nullptr;

  guide::SpinMode mode = guide::SpinMode::Current;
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
  bool hasRunTrace = false;

  QJsonObject appliedParams;
  QJsonObject draftParams;
  QSet<QString> readbackKeys;
  QJsonObject infoReply;
  QJsonObject statusReply;
  QJsonObject readinessReply;
  QVector<ScopePoint> scopeHistory;
};

GuideSpinPanel::GuideSpinPanel(QWidget* parent)
    : QWidget(parent), ui_(std::make_unique<Ui>(this)) {}

GuideSpinPanel::~GuideSpinPanel() = default;

void GuideSpinPanel::setAppearance(const AppearanceTheme& theme) {
  if (ui_ && ui_->wavePlot) ui_->wavePlot->setAppearance(theme);
}

void GuideSpinPanel::setConnectionState(bool available, bool simulation,
                                        bool externalBusy, bool unknownOutput,
                                        const QString& linkLabel) {
  if (!ui_) return;
  const bool connChanged =
      (available != ui_->connAvailable) || (simulation != ui_->isSimulation);
  const bool sourceChanged =
      simulation != ui_->isSimulation ||
      (!linkLabel.isEmpty() && linkLabel != ui_->linkText);
  if (sourceChanged) {
    ui_->draftParams = ui_->appliedParams;
    ui_->syncParamEditors();
  }
  if (connChanged || sourceChanged) ui_->readbackKeys.clear();
  ui_->connAvailable = available;
  ui_->isSimulation = simulation;
  ui_->extBusy = externalBusy;
  ui_->unknownOut = unknownOutput;
  if (!linkLabel.isEmpty()) ui_->linkText = linkLabel;
  if (connChanged) {
    const QSignalBlocker b(ui_->confirmCheck);
    ui_->confirmCheck->setChecked(false);
  }
  ui_->linkMetaLbl->setText(u"%1 · %2"_s.arg(
      ui_->linkText, ui_->encoderValid() ? u"编码有效"_s : u"无编码"_s));
  ui_->refreshAll();
}

void GuideSpinPanel::setDeviceReadback(const QJsonObject& info,
                                       const QJsonObject& status,
                                       const QJsonObject& readiness) {
  if (!ui_) return;
  ui_->infoReply = info;
  ui_->statusReply = status;
  ui_->readinessReply = readiness;
  ui_->linkMetaLbl->setText(u"%1 · %2"_s.arg(
      ui_->linkText, ui_->encoderValid() ? u"编码有效"_s : u"无编码"_s));
  if (!ui_->isBusy() && !ui_->hasRunTrace) ui_->resetIdleScopePreview();
  ui_->refreshAll();
}

void GuideSpinPanel::applyLoadedParameters(const QJsonObject& parameters) {
  if (!ui_ || parameters.isEmpty()) return;
  const auto pending = ui_->dirtyValues(parameters.keys());
  for (auto it = parameters.begin(); it != parameters.end(); ++it) {
    ui_->appliedParams.insert(it.key(), it.value());
    if (!pending.contains(it.key()))
      ui_->draftParams.insert(it.key(), it.value());
    ui_->readbackKeys.insert(it.key());
  }
  ui_->syncParamEditors();
  ui_->refreshTargetBounds();
  if (!ui_->isBusy() && !ui_->hasRunTrace) ui_->resetIdleScopePreview();
  ui_->refreshAll();
}

void GuideSpinPanel::notifyParametersWritten(const QJsonObject& parameters,
                                             const QString& summary) {
  if (!ui_) return;
  for (auto it = parameters.begin(); it != parameters.end(); ++it) {
    ui_->appliedParams.insert(it.key(), it.value());
    ui_->draftParams.insert(it.key(), it.value());
    ui_->readbackKeys.insert(it.key());
  }
  ui_->syncParamEditors();
  ui_->refreshTargetBounds();
  ui_->refreshAll();
  ui_->progressLbl->setText(summary);
  if (ui_->benchDialog && ui_->benchDialog->isVisible())
    ui_->benchDialog->accept();
}

void GuideSpinPanel::setSpinPhase(guide::SpinPhase phase,
                                  const QString& detail) {
  if (!ui_) return;
  ui_->phase = phase;
  ui_->phaseDetail = detail;
  if (phase == guide::SpinPhase::Idle || phase == guide::SpinPhase::Fault ||
      phase == guide::SpinPhase::Uncertain) {
    const QSignalBlocker b(ui_->confirmCheck);
    ui_->confirmCheck->setChecked(false);
    ui_->updateWavePlot(false);
  } else if (phase == guide::SpinPhase::Running) {
    ui_->hasRunTrace = true;
    ui_->scopeHistory.clear();
  }
  ui_->kpiVals[3]->setText(phase == guide::SpinPhase::Running    ? u"输出中"_s
                           : phase == guide::SpinPhase::Stopping ? u"停机中"_s
                           : phase == guide::SpinPhase::Fault    ? u"故障锁存"_s
                           : phase == guide::SpinPhase::Uncertain
                               ? u"状态未知"_s
                               : u"待机"_s);
  if (!detail.isEmpty()) ui_->progressLbl->setText(detail);
  ui_->refreshAll();
}

void GuideSpinPanel::appendTelemetry(const guide::SpinTelemetry& sample) {
  if (!ui_) return;
  const double qNan = std::numeric_limits<double>::quiet_NaN();
  const double iqRefCurve =
      ui_->mode == guide::SpinMode::OpenLoop ? qNan : sample.iqRefA;
  const double spdPlot = sample.encoderValid ? sample.speedRps : qNan;
  const double spdRefPlot = sample.encoderValid ? sample.speedRefRps : qNan;
  const double posPlot = sample.encoderValid ? sample.posTurns : qNan;
  const double posRefPlot = sample.encoderValid ? sample.posRefTurns : qNan;
  ui_->appendScopePoint(sample.timeSec, sample.iqA, iqRefCurve, spdPlot,
                        spdRefPlot, posPlot, posRefPlot);
  ui_->updateWavePlot(ui_->isBusy());

  ui_->kpiVals[0]->setText(u"%1 A"_s.arg(FormatSigned(sample.iqA, 2)));
  ui_->kpiSubs[0]->setText(
      ui_->mode == guide::SpinMode::OpenLoop
          ? u"Vq %1 V"_s.arg(FormatSigned(sample.vqV, 2))
          : u"参考 %1 A"_s.arg(FormatSigned(sample.iqRefA, 2)));

  if (!sample.encoderValid) {
    ui_->kpiVals[1]->setText(u"无编码器"_s);
    ui_->kpiSubs[1]->setText(u"无反馈"_s);
    ui_->kpiVals[2]->setText(u"无编码器"_s);
    ui_->kpiSubs[2]->setText(u"无反馈"_s);
  } else {
    ui_->kpiVals[1]->setText(
        u"%1 圈/s"_s.arg(FormatSigned(sample.speedRps, 1)));
    ui_->kpiSubs[1]->setText(
        u"%1 RPM"_s.arg(int(std::lround(sample.speedRps * 60.0))));
    ui_->kpiVals[2]->setText(u"%1 圈"_s.arg(FormatSigned(sample.posTurns, 2)));
    ui_->kpiSubs[2]->setText(
        std::isfinite(sample.posGoalTurns) &&
                ui_->mode == guide::SpinMode::Outer &&
                ui_->outerCmd == guide::SpinOuterCmd::Position
            ? u"目标 %1 圈"_s.arg(FormatSigned(sample.posGoalTurns, 2))
            : u"多圈累计"_s);
  }

  ui_->kpiSubs[3]->setText(
      ui_->phase == guide::SpinPhase::Running
          ? (ui_->durationMode == guide::SpinDurationMode::Timed
                 ? u"%1 / %2 s"_s.arg(sample.elapsedSec, 0, 'f', 1)
                       .arg(ui_->durationSpin->value(), 0, 'f', 1)
                 : u"%1 s · 心跳 %2"_s.arg(sample.elapsedSec, 0, 'f', 1)
                       .arg(sample.heartbeatCount))
          : (ui_->phase == guide::SpinPhase::Stopping ? u"降流关桥中"_s
                                                      : u"待机"_s));

  const double trip =
      std::max(0.5, ui_->appliedValue(u"trip_current_a"_s, 3.0));
  const double lim =
      std::max(0.2, ui_->appliedValue(u"current_limit_a"_s, 2.0));
  const double absIq = std::abs(sample.iqA);
  ui_->iqMeterBar->setValue(
      std::clamp(int(std::lround((absIq / trip) * 1000.0)), 0, 1000));
  ui_->iqMeterVal->setText(
      u"%1 / %2 A"_s.arg(absIq, 0, 'f', 2).arg(lim, 0, 'f', 1));

  if (ui_->mode == guide::SpinMode::Outer) {
    const double tLim =
        std::max(0.05, ui_->appliedValue(u"torque_limit_nm"_s, 0.6));
    ui_->auxMeterLabel->setText(u"力矩占比"_s);
    ui_->auxMeterBar->setValue(std::clamp(
        int(std::lround((sample.torqueNm / tLim) * 1000.0)), 0, 1000));
    ui_->auxMeterVal->setText(
        u"%1 / %2 N·m"_s.arg(sample.torqueNm, 0, 'f', 2).arg(tLim, 0, 'f', 2));
  } else {
    const double vbus = std::max(6.0, sample.busVoltageV);
    const double absVq = std::abs(sample.vqV);
    const int ratio =
        std::clamp(int(std::lround((absVq / vbus) * 1000.0)), 0, 1000);
    ui_->auxMeterLabel->setText(u"调制深度"_s);
    ui_->auxMeterBar->setValue(ratio);
    ui_->auxMeterVal->setText(
        u"%1% · %2 V"_s.arg(ratio / 10).arg(absVq, 0, 'f', 1));
  }

  const int prog =
      ui_->phase == guide::SpinPhase::Running &&
              ui_->durationMode == guide::SpinDurationMode::Timed
          ? std::clamp(
                int(std::lround((sample.elapsedSec /
                                 std::max(0.5, ui_->durationSpin->value())) *
                                1000.0)),
                0, 1000)
          : 0;
  ui_->runProgressBar->setValue(prog);
  ui_->axisMetaLbl->setText(u"状态 %1"_s.arg(sample.axisState));
  ui_->busIdMetaLbl->setText(
      u"母线 %1 V · Id %2 A"_s.arg(sample.busVoltageV, 0, 'f', 1)
          .arg(FormatSigned(sample.idA, 2)));
  ui_->linkMetaLbl->setText(u"%1 · %2"_s.arg(
      ui_->linkText, sample.encoderValid ? u"编码有效"_s : u"无编码"_s));
}

void GuideSpinPanel::showMessage(const QString& message) {
  if (!ui_ || message.isEmpty()) return;
  ui_->progressLbl->setText(message);
}

guide::SpinTarget GuideSpinPanel::currentTarget() const {
  return ui_ ? ui_->buildTarget() : guide::SpinTarget{};
}
