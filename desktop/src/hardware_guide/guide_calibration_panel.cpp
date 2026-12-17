/** @file guide_calibration_panel.cpp
 *  @brief 展示标定条件、RAM 参数和固件实际读回的补偿表。
 */
#include "guide_calibration_panel.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QStyle>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "appearance/appearance.hpp"
#include "cli/cli.hpp"
#include "device/status_readback.hpp"
#include "guide_saved_configuration.hpp"
#include "shell/elided_label.hpp"

using namespace Qt::StringLiterals;
namespace {
struct Item {
  QString task, action, group, title, description, setup;
};
// 列表按依赖顺序合并为 4 项；rl 和 sweep 在上位机分别串联 R/L 或按勾选分派。
const std::array<Item, 4> items{
    {{"sense.zero", "zero", u"电流采样"_s, u"三相电流校零"_s,
      u"测量三相零电流时的 ADC 偏置。"_s,
      u"保持关桥，确认三相实际电流均为零。"_s},
     {"cal.rl", "rl", u"电机电气参数"_s, u"相电阻与相电感"_s,
      u"先用两档电压和稳态电流辨识相电阻，再用电流瞬态和刚测得的相电阻估算相电感。两步连续执行，相电阻失败时不再测相电感。"_s,
      u"固定电机轴，核对台架的限压、限流和独立断电条件。"_s},
     {"cal.sweep", "sweep", u"编码器与换相"_s, u"换相与编码器"_s,
      u"正反向扫转，确定编码器方向和换相电角度偏置；勾选误差表时，同一次扫转还会生成 256 点角度校正表。"_s,
      u"核对极对数，卸除外载，确认转轴可低负载自由转动，正反两个方向均有整圈以上行程。"_s},
     {"algorithm.cogging-calibration", "cogging", u"齿槽补偿"_s, u"齿槽标定"_s,
      u"正反向变速闭环扫转，在 256 个机械位置学习抵消齿槽力矩所需的电流。"_s,
      u"先验证电流闭环和位置保持，卸除周期性外负载并留出双向多圈转动行程。"_s}}};
int taskIndex(const QString& task) {
  if (task == "sense.zero") return 0;
  if (task == "cal.r" || task == "cal.l" || task == "cal.rl") return 1;
  if (task == "cal.commutation" || task == "cal.encoder-basic" ||
      task == "cal.encoder" || task == "cal.sweep")
    return 2;
  if (task == "algorithm.cogging-calibration") return 3;
  return -1;
}
QString number(const QJsonObject& p, const QString& key, double scale = 1) {
  return p[key].isDouble() ? QString::number(p[key].toDouble() * scale, 'g', 6)
                           : u"—"_s;
}
QString summary(int i, const QJsonObject& p) {
  if (p.isEmpty()) return u"未读回"_s;
  switch (i) {
    case 0:
      return p["current_zero_valid_mask"].toInt() == 7 ? u"三相有效"_s
                                                       : u"待校零"_s;
    case 1: {
      const bool hasR = p["phase_resistance_ohm"].toDouble() > 0;
      const bool hasL = p["phase_inductance_h"].toDouble() > 0;
      if (hasR && hasL) {
        return number(p, "phase_resistance_ohm") + u" Ω · "_s +
               number(p, "phase_inductance_h", 1000) + u" mH"_s;
      }
      return hasR ? u"R 已标定 · L 待标定"_s : u"待标定"_s;
    }
    case 2:
      if (!p["commutation_calibrated"].toInt()) return u"待标定"_s;
      return p["encoder_correction_enabled"].toInt()
                 ? u"换相有效 · 误差表启用"_s
                 : u"换相有效 · 误差表未启用"_s;
    default:
      return p["cogging_enabled"].toInt() ? u"补偿已启用"_s : u"补偿未启用"_s;
  }
}
QLabel* label(const QString& text, const QString& name = {}) {
  auto* w = new QLabel(text);
  w->setTextFormat(Qt::PlainText);
  w->setObjectName(name);
  return w;
}
QFrame* card(const QString& name = u"card"_s) {
  auto* frame = new QFrame;
  frame->setObjectName(name);
  return frame;
}
struct CalParamSpec {
  const char* key;
  const char16_t* label;
  const char16_t* unit;
  double minVal;
  double maxVal;
  double step;
  int decimals;
  double defaultVal;
};

constexpr std::array<CalParamSpec, 6> kCalParamSpecs{{
    {"calibration_voltage_v", u"校准电压上限", u"V", 0.0, 60.0, 0.05, 3, 0.6},
    {"calibration_current_a", u"校准电流上限", u"A", 0.0, 30.0, 0.05, 3, 0.5},
    {"calibration_resistance_target_a", u"测阻目标电流", u"A", 0.0, 30.0, 0.05,
     3, 0.0},
    {"calibration_resistance_max_beta_ratio", u"测阻正交电流比上限", u"", 0.0,
     5.0, 0.05, 3, 0.0},
    {"calibration_settle_s", u"校准稳定等待", u"s", 0.01, 10.0, 0.05, 3, 0.1},
    {"calibration_speed_turns_s", u"校准扫转转速", u"rev/s", 0.01, 10.0, 0.05,
     3, 0.2},
}};

// 去掉末尾无效零与步进箭头的数字框，视觉上与试转台架参数弹窗保持一致。
class CleanDoubleSpinBox final : public QDoubleSpinBox {
 public:
  explicit CleanDoubleSpinBox(QWidget* parent = nullptr)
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

// QPushButton 默认尺寸提示不计算子布局内容，导致长状态文字在窄侧栏内被裁切。
class CalibrationItemButton : public QPushButton {
 public:
  using QPushButton::QPushButton;

  QSize sizeHint() const override {
    const QSize base = QPushButton::sizeHint();
    return layout() ? layout()->sizeHint().expandedTo(QSize(0, base.height()))
                    : base;
  }

  QSize minimumSizeHint() const override {
    const QSize base = QPushButton::minimumSizeHint();
    return layout()
               ? layout()->minimumSize().expandedTo(QSize(0, base.height()))
               : base;
  }
};

class TablePlot : public QWidget {
 public:
  TablePlot() {
    setMinimumHeight(135);
    setMaximumHeight(150);
    setMouseTracking(true);
    setObjectName("calibrationCurve");
  }
  QJsonArray nodes;
  QColor lineColor = AppearanceTheme{}.accent();
  double scale = 0;
  bool encoder = false;
  int hoverIndex = -1;

 protected:
  void mouseMoveEvent(QMouseEvent* event) override {
    if (nodes.size() == 256) {
      const QRectF area = QRectF(rect()).adjusted(58, 23, -21, -22);
      if (area.width() > 0 && area.contains(event->position())) {
        const double ratio = std::clamp(
            (event->position().x() - area.left()) / area.width(), 0.0, 1.0);
        const int next = std::clamp(int(std::lround(ratio * 255.0)), 0, 255);
        if (next != hoverIndex) {
          hoverIndex = next;
          update();
        }
        QWidget::mouseMoveEvent(event);
        return;
      }
    }
    if (hoverIndex >= 0) {
      hoverIndex = -1;
      update();
    }
    QWidget::mouseMoveEvent(event);
  }

  void leaveEvent(QEvent* event) override {
    if (hoverIndex >= 0) {
      hoverIndex = -1;
      update();
    }
    QWidget::leaveEvent(event);
  }

  void paintEvent(QPaintEvent*) override {
    if (nodes.size() != 256) return;
    QPainter p(this);
    const QRectF area = QRectF(rect()).adjusted(58, 23, -21, -22);
    if (area.width() <= 0) return;
    const auto mid = area.center().y();
    const auto amp = area.height() / 2;
    const double denom = encoder ? 127.0 : 32767.0;
    p.setPen(palette().text().color());
    p.drawText(2, 15, encoder ? u"角度校正量 / °"_s : u"补偿电流 / mA"_s);
    if (hoverIndex >= 0 && hoverIndex < nodes.size()) {
      const double deg = hoverIndex * 360.0 / 256.0;
      const double val = scale * nodes[hoverIndex].toInt() / denom;
      const QString readout = u"θ = %1° (#%2) · %3%4 %5"_s.arg(deg, 0, 'f', 1)
                                  .arg(hoverIndex)
                                  .arg(val >= 0 ? u"+"_s : u""_s)
                                  .arg(val, 0, 'f', encoder ? 2 : 1)
                                  .arg(encoder ? u"°"_s : u"mA"_s);
      p.setPen(lineColor);
      p.drawText(QRectF(0, 0, width() - 2, 20),
                 Qt::AlignRight | Qt::AlignVCenter, readout);
    } else {
      p.drawText(QRectF(0, 0, width() - 2, 20),
                 Qt::AlignRight | Qt::AlignVCenter, u"机械角度 · 256 点"_s);
    }
    for (int i = -1; i <= 1; ++i) {
      const double y = mid - i * amp;
      p.setPen(i == 0 ? QPen(palette().mid().color(), 1, Qt::DashLine)
                      : QPen(palette().midlight().color(), 1));
      p.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
      p.setPen(palette().text().color());
      p.drawText(QRectF(0, y - 10, 52, 20), Qt::AlignRight | Qt::AlignVCenter,
                 QString::number(i * scale, 'g', 3));
    }
    for (int i = 0; i <= 4; ++i) {
      const double x = area.left() + area.width() * i / 4;
      p.setPen(palette().midlight().color());
      p.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
      p.setPen(palette().text().color());
      p.drawText(QRectF(x - 22, area.bottom() + 2, 44, 18), Qt::AlignCenter,
                 QString::number(i * 90) + u"°"_s);
    }
    QPolygonF points;
    for (int i = 0; i <= nodes.size(); ++i)
      points << QPointF(
          area.left() + area.width() * i / nodes.size(),
          mid -
              (scale == 0 ? 0 : amp * nodes[i % nodes.size()].toInt() / denom));
    p.setRenderHint(QPainter::Antialiasing);
    QPolygonF fillPoly;
    fillPoly << QPointF(area.left(), mid) << points
             << QPointF(area.right(), mid);
    QColor fill = lineColor;
    fill.setAlpha(24);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawPolygon(fillPoly);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(lineColor, 2));
    p.drawPolyline(points);
    if (hoverIndex >= 0 && hoverIndex < nodes.size()) {
      const double hx = area.left() + area.width() * hoverIndex / nodes.size();
      const double hy =
          mid - (scale == 0 ? 0 : amp * nodes[hoverIndex].toInt() / denom);
      p.setPen(QPen(lineColor, 1, Qt::DotLine));
      p.drawLine(QPointF(hx, area.top()), QPointF(hx, area.bottom()));
      p.setPen(QPen(palette().base().color(), 1.5));
      p.setBrush(lineColor);
      p.drawEllipse(QPointF(hx, hy), 3.5, 3.5);
    }
  }
};
}  // namespace

struct GuideCalibrationPanel::Ui {
  GuideCalibrationPanel* owner;
  int index = 2;
  QBoxLayout* columns;
  QButtonGroup* list;
  std::array<QFrame*, 4> itemDots;
  std::array<QLabel*, 4> states;
  std::array<QLabel*, 3> metricNames, metricValues;
  QLabel *title, *ready, *description, *setup, *effectLabel, *storage;
  ElidedLabel* feedback;
  QCheckBox* encoderTableCheck;
  QPushButton *paramsBtn, *read, *run, *save, *verify, *cancel;
  QDialog* paramsDialog;
  QLabel* paramsSyncLbl;
  ElidedLabel* paramsNote;
  QTimer* writeFeedbackTimer;
  bool writePending = false;
  bool writeConfirmed = false;
  bool writeUncertain = false;
  QString writeError;
  QPushButton *paramsResetBtn, *paramsApplyBtn;
  struct CalParamWidget {
    CalParamSpec spec{};
    CleanDoubleSpinBox* spin = nullptr;
    QFrame* ctrlFrame = nullptr;
  };
  std::vector<CalParamWidget> paramWidgets;
  QJsonObject paramBaseline, paramDraft;
  bool updatingParams = false;
  QFrame* faultStrip;
  QLabel* faultText;
  QPushButton* clear;
  TablePlot* plot;
  QFrame* plotEmpty;
  QJsonObject snapshot, saved, parameters, device;
  QJsonValue snapshotUid, snapshotSource;
  QHash<QString, QString> lastReadbacks;
  bool available = false, busy = false, unknown = false, executing = false;
  bool quietOperation = false;

  explicit Ui(GuideCalibrationPanel* panel) : owner(panel) {
    auto* main = new QVBoxLayout(panel);
    main->setContentsMargins(16, 10, 16, 10);
    auto* head = new QHBoxLayout;
    head->addWidget(label(u"标定校准"_s, "calibrationTitle"));
    head->addStretch();
    paramsBtn = new QPushButton(u"标定参数…"_s);
    paramsBtn->setObjectName("calibrationParams");
    head->addWidget(paramsBtn);
    read = new QPushButton(u"读取 RAM"_s);
    read->setObjectName("calibrationRead");
    head->addWidget(read);
    main->addLayout(head);
    faultStrip = card("guideBanner");
    faultStrip->setProperty("tone", "danger");
    auto* faultRow = new QHBoxLayout(faultStrip);
    faultRow->setContentsMargins(10, 5, 10, 5);
    faultText = label({}, "calibrationFaultText");
    faultText->setWordWrap(true);
    faultRow->addWidget(faultText, 1);
    clear = new QPushButton(u"清除故障"_s);
    clear->setObjectName("calibrationClearFault");
    faultRow->addWidget(clear);
    main->addWidget(faultStrip);
    QObject::connect(clear, &QPushButton::clicked, panel, [this] {
      emit owner->clearFaultRequested(
          device["info"].toObject()["board_uid"].toString());
    });
    columns = new QBoxLayout(QBoxLayout::LeftToRight);
    main->addLayout(columns);
    auto* sidebar = card();
    auto* rows = new QVBoxLayout(sidebar);
    list = new QButtonGroup(panel);
    for (int i = 0; i < int(items.size()); ++i) {
      const auto& item = items[i];
      if (!i || items[i - 1].group != item.group) {
        if (i) rows->addSpacing(6);
        rows->addWidget(label(item.group, "muted"));
      }
      auto* b = new CalibrationItemButton;
      b->setAccessibleName(item.title);
      b->setObjectName("calibration-" + item.action);
      b->setCheckable(true);
      b->setMinimumHeight(34);
      b->setProperty("calibrationItem", true);
      auto* line = new QHBoxLayout(b);
      line->setContentsMargins(9, 3, 9, 3);
      line->setSpacing(8);
      auto* dot = new QFrame;
      dot->setObjectName(u"calibrationItemDot"_s);
      dot->setFixedSize(7, 7);
      dot->setProperty("tone", u"idle"_s);
      dot->setAttribute(Qt::WA_TransparentForMouseEvents);
      states[i] = label({}, "muted");
      itemDots[i] = dot;
      line->addWidget(dot);
      line->addWidget(label(item.title));
      line->addStretch();
      line->addWidget(states[i]);
      for (auto* child : b->findChildren<QLabel*>())
        child->setAttribute(Qt::WA_TransparentForMouseEvents);
      list->addButton(b, i);
      rows->addWidget(b);
    }
    list->button(index)->setChecked(true);
    rows->addStretch();
    columns->addWidget(sidebar, 1);
    auto* detail = card();
    auto* box = new QVBoxLayout(detail);
    box->setContentsMargins(18, 14, 18, 14);
    auto* titles = new QHBoxLayout;
    title = label({}, "calibrationTitle");
    ready = label({}, "muted");
    titles->addWidget(title);
    titles->addStretch();
    titles->addWidget(ready);
    box->addLayout(titles);
    description = label({});
    description->setWordWrap(true);
    box->addWidget(description);
    box->addSpacing(4);
    box->addWidget(label(u"当前 RAM"_s, "heading"));
    auto* values = card("guideSubtleBox");
    auto* cells = new QHBoxLayout(values);
    for (int i = 0; i < 3; ++i) {
      auto* col = new QVBoxLayout;
      metricNames[i] = label({}, "muted");
      metricValues[i] = label({}, "heading");
      col->addWidget(metricNames[i]);
      col->addWidget(metricValues[i]);
      cells->addLayout(col, 1);
    }
    box->addWidget(values);
    plot = new TablePlot;
    box->addWidget(plot);
    plotEmpty = card("guideSubtleBox");
    plotEmpty->setObjectName(u"calibrationCurveEmpty"_s);
    auto* emptyRow = new QHBoxLayout(plotEmpty);
    emptyRow->setContentsMargins(12, 10, 12, 10);
    emptyRow->addWidget(label(
        u"256 点表尚未启用或读回 · 执行标定或读取 RAM 后显示曲线"_s, "muted"));
    plotEmpty->hide();
    box->addWidget(plotEmpty);
    box->addSpacing(6);
    box->addWidget(label(u"执行条件"_s, "heading"));
    setup = label({});
    setup->setWordWrap(true);
    box->addWidget(setup);
    encoderTableCheck = new QCheckBox(u"生成并启用编码器误差表"_s);
    encoderTableCheck->setObjectName("calibrationEncoderTable");
    encoderTableCheck->setChecked(true);
    box->addWidget(encoderTableCheck);
    effectLabel = label({}, "muted");
    effectLabel->setObjectName("calibrationEffect");
    effectLabel->setWordWrap(true);
    box->addWidget(effectLabel);
    box->addStretch();
    auto* ops = new QHBoxLayout;
    run = new QPushButton;
    run->setObjectName("calibrationStart");
    run->setProperty("guidePrimary", true);
    cancel = new QPushButton(u"取消动作"_s);
    ops->addWidget(run);
    ops->addWidget(cancel);
    ops->addStretch();
    box->addLayout(ops);
    feedback = new ElidedLabel(Qt::ElideRight);
    feedback->setObjectName(u"muted"_s);
    feedback->setMinimumHeight(feedback->fontMetrics().height());
    box->addWidget(feedback);
    columns->addWidget(detail, 3);
    auto* foot = card();
    auto* footRow = new QHBoxLayout(foot);
    footRow->addWidget(label(u"配置保存"_s, "heading"));
    storage = label({}, "muted");
    storage->setWordWrap(true);
    footRow->addWidget(storage, 1);
    verify = new QPushButton(u"重启读回核对"_s);
    verify->setObjectName("calibrationVerify");
    footRow->addWidget(verify);
    save = new QPushButton;
    save->setObjectName("calibrationSave");
    footRow->addWidget(save);
    main->addWidget(foot);
    main->addStretch();

    // ── 标定参数弹窗（6 项 calibration_* RAM 参数） ──
    paramsDialog = new QDialog(panel);
    paramsDialog->setObjectName(u"calibrationParamsDialog"_s);
    paramsDialog->setWindowTitle(u"标定参数"_s);
    paramsDialog->resize(560, 290);
    auto* dlgLayout = new QVBoxLayout(paramsDialog);
    paramsNote = new ElidedLabel(Qt::ElideRight);
    paramsNote->setObjectName(u"muted"_s);
    dlgLayout->addWidget(paramsNote);
    auto* dlgGrid = new QGridLayout;
    dlgGrid->setHorizontalSpacing(12);
    dlgGrid->setVerticalSpacing(10);
    for (int i = 0; i < int(kCalParamSpecs.size()); ++i) {
      const auto& spec = kCalParamSpecs[i];
      const QString key = QString::fromLatin1(spec.key);
      const QString titleText = QString::fromUtf16(spec.label);
      const QString unitText = QString::fromUtf16(spec.unit);
      auto* cell = new QWidget;
      cell->setObjectName(u"spinParamCell"_s);
      auto* cellBox = new QVBoxLayout(cell);
      cellBox->setContentsMargins(0, 0, 0, 0);
      cellBox->setSpacing(3);
      cellBox->addWidget(label(titleText, u"spinCellLabel"_s));
      auto* ctrlFrame = new QFrame;
      ctrlFrame->setObjectName(u"spinCellCtrl"_s);
      ctrlFrame->setProperty("focused", false);
      ctrlFrame->setProperty("disabledCell", false);
      auto* ctrl = new QHBoxLayout(ctrlFrame);
      ctrl->setContentsMargins(8, 2, 8, 2);
      ctrl->setSpacing(6);
      auto* spin = new CleanDoubleSpinBox;
      spin->setCtrlFrame(ctrlFrame);
      spin->setObjectName(u"calibrationParam-"_s + key);
      spin->setAccessibleName(titleText);
      spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
      spin->setRange(spec.minVal, spec.maxVal);
      spin->setSingleStep(spec.step);
      spin->setDecimals(spec.decimals);
      spin->setValue(spec.defaultVal);
      ctrl->addWidget(spin, 1);
      if (!unitText.isEmpty())
        ctrl->addWidget(label(unitText, u"spinCellUnit"_s));
      cellBox->addWidget(ctrlFrame);
      paramBaseline.insert(key, spec.defaultVal);
      paramDraft.insert(key, spec.defaultVal);
      QObject::connect(spin, &QDoubleSpinBox::valueChanged, panel,
                       [this, key](double val) {
                         if (updatingParams) return;
                         clearWriteFeedback();
                         paramDraft.insert(key, val);
                         syncParamsDialogUi(false);
                       });
      dlgGrid->addWidget(cell, i / 3, i % 3);
      paramWidgets.push_back({spec, spin, ctrlFrame});
    }
    dlgGrid->setColumnStretch(0, 1);
    dlgGrid->setColumnStretch(1, 1);
    dlgGrid->setColumnStretch(2, 1);
    dlgLayout->addLayout(dlgGrid);
    dlgLayout->addStretch();
    auto* dlgFoot = new QHBoxLayout;
    paramsSyncLbl = label(u"已写入 RAM"_s, u"spinParamsSync"_s);
    paramsSyncLbl->setMinimumWidth(paramsSyncLbl->sizeHint().width());
    paramsResetBtn = new QPushButton(u"恢复默认"_s);
    paramsResetBtn->setObjectName(u"calibrationParamsReset"_s);
    paramsApplyBtn = new QPushButton(u"写入 RAM"_s);
    paramsApplyBtn->setObjectName(u"calibrationParamsApply"_s);
    paramsApplyBtn->setProperty("guidePrimary", true);
    auto* dlgClose = new QPushButton(u"关闭"_s);
    dlgFoot->addWidget(paramsSyncLbl);
    dlgFoot->addStretch();
    dlgFoot->addWidget(paramsResetBtn);
    dlgFoot->addWidget(paramsApplyBtn);
    dlgFoot->addWidget(dlgClose);
    dlgLayout->addLayout(dlgFoot);
    writeFeedbackTimer = new QTimer(panel);
    writeFeedbackTimer->setSingleShot(true);
    QObject::connect(writeFeedbackTimer, &QTimer::timeout, panel,
                     [this] { syncParamsDialogUi(false); });

    QObject::connect(paramsBtn, &QPushButton::clicked, panel,
                     [panel] { panel->openParametersDialog(); });
    QObject::connect(dlgClose, &QPushButton::clicked, paramsDialog,
                     &QDialog::accept);
    QObject::connect(paramsResetBtn, &QPushButton::clicked, panel, [this] {
      if (!canEditParams()) return;
      clearWriteFeedback();
      for (const auto& s : kCalParamSpecs) {
        paramDraft.insert(QString::fromLatin1(s.key), s.defaultVal);
      }
      syncParamsDialogUi(true);
    });
    QObject::connect(paramsApplyBtn, &QPushButton::clicked, panel, [this] {
      if (!canEditParams()) return;
      const auto diff = dirtyParamValues();
      if (!diff.isEmpty()) emit owner->writeParametersRequested(diff);
    });
    QObject::connect(list, &QButtonGroup::idClicked, panel,
                     [this](int i) { select(i); });
    QObject::connect(encoderTableCheck, &QCheckBox::toggled, panel,
                     [this] { refresh(); });
    QObject::connect(read, &QPushButton::clicked, panel,
                     &GuideCalibrationPanel::readRequested);
    QObject::connect(cancel, &QPushButton::clicked, panel,
                     &GuideCalibrationPanel::cancelRequested);
    QObject::connect(verify, &QPushButton::clicked, panel, [this] {
      const auto expected = saved;
      if (QMessageBox::question(owner, u"重启读回核对"_s,
                                expected["source"] == "simulation"
                                    ? u"模拟重启并核对保存的配置？"_s
                                    : u"已人工重启并重新连接这块板卡？"_s,
                                QMessageBox::Yes | QMessageBox::Cancel,
                                QMessageBox::Cancel) == QMessageBox::Yes)
        emit owner->actionRequested("verify", "verify", expected);
    });
    QObject::connect(run, &QPushButton::clicked, panel,
                     [this] { confirm(false); });
    QObject::connect(save, &QPushButton::clicked, panel,
                     [this] { confirm(true); });
    refresh();
  }
  void select(int i) {
    index = i;
    list->button(i)->setChecked(true);
    feedback->setFullText(lastReadbacks.value(items[i].task));
    refresh();
  }
  void confirm(bool saving) {
    const auto expected = snapshot;
    const bool enc = encoderTableCheck && encoderTableCheck->isChecked();
    const QString task =
        saving       ? u"config.save"_s
        : index == 2 ? (enc ? u"cal.encoder-basic"_s : u"cal.commutation"_s)
                     : items[index].task;
    const QString action = saving ? u"save"_s
                           : index == 2
                               ? (enc ? u"encoder"_s : u"commutation"_s)
                               : items[index].action;
    QString text = saving ? u"将当前 RAM 的全部参数和两张补偿表保存到 Flash。"_s
                          : items[index].setup;
    if (!saving && effectLabel->isVisible() && !effectLabel->text().isEmpty()) {
      text += u"\n\n"_s + effectLabel->text();
    }
    if (QMessageBox::question(owner,
                              saving ? u"保存到 Flash"_s : items[index].title,
                              text, QMessageBox::Ok | QMessageBox::Cancel,
                              QMessageBox::Cancel) == QMessageBox::Ok)
      emit owner->actionRequested(task, action, expected);
  }
  bool hasFreshSnapshot() const {
    const auto uid = device["info"].toObject()["board_uid"].toString();
    return available && !uid.isEmpty() && snapshot["board_uid"] == uid;
  }

  bool isDeviceIdle() const {
    const auto status = device["status"].toObject();
    const auto off = [&](const QString& k) {
      return status[k] == 0 || status[k] == false;
    };
    return hasFreshSnapshot() && device::hasConfirmedProtection(status) &&
           status["state"] == "idle" && off("pwm") && off("armed") &&
           off("zero_active") && off("fault") && off("board_fault");
  }

  bool canEditParams() const {
    return !busy && !writePending && !unknown && isDeviceIdle();
  }

  bool statusFaulted() const {
    return available && device::reportsFault(device["status"].toObject());
  }

  void clearWriteFeedback() {
    writeFeedbackTimer->stop();
    writePending = false;
    writeConfirmed = false;
    writeUncertain = false;
    if (!writeError.isEmpty() && feedback->fullText() == writeError)
      feedback->setFullText({});
    writeError.clear();
  }

  void syncBaselineFromSnapshot() {
    const bool fresh = hasFreshSnapshot();
    if (!fresh && paramsDialog->isVisible()) return;
    for (const auto& s : kCalParamSpecs) {
      const QString key = QString::fromLatin1(s.key);
      const auto v = parameters.value(key);
      const double base = fresh && v.isDouble() && std::isfinite(v.toDouble())
                              ? v.toDouble()
                              : s.defaultVal;
      paramBaseline.insert(key, base);
      if (!paramsDialog || !paramsDialog->isVisible()) {
        paramDraft.insert(key, base);
      }
    }
  }

  QJsonObject dirtyParamValues() const {
    QJsonObject diff;
    for (const auto& s : kCalParamSpecs) {
      const QString key = QString::fromLatin1(s.key);
      const double draft = paramDraft.value(key).toDouble(s.defaultVal);
      const double base = paramBaseline.value(key).toDouble(s.defaultVal);
      if (!bench::sameRamValue(draft, base)) diff.insert(key, draft);
    }
    return diff;
  }

  void syncParamsDialogUi(bool updateEditors = true) {
    if (updateEditors) {
      updatingParams = true;
      for (const auto& w : paramWidgets) {
        const QString key = QString::fromLatin1(w.spec.key);
        const QSignalBlocker blocker(w.spin);
        w.spin->setValue(paramDraft.value(key).toDouble(w.spec.defaultVal));
      }
      updatingParams = false;
    }
    const bool fresh = hasFreshSnapshot();
    const bool editable = canEditParams();
    const bool dirty = fresh && !dirtyParamValues().isEmpty();
    for (const auto& w : paramWidgets) {
      w.spin->setEnabled(editable);
      if (w.ctrlFrame && w.ctrlFrame->property("disabledCell") != !editable) {
        w.ctrlFrame->setProperty("disabledCell", !editable);
        w.ctrlFrame->style()->unpolish(w.ctrlFrame);
        w.ctrlFrame->style()->polish(w.ctrlFrame);
      }
    }
    paramsSyncLbl->setText(
        unknown                                           ? u"输出状态未知"_s
        : statusFaulted()                                 ? u"设备故障"_s
        : writePending && !writeFeedbackTimer->isActive() ? u"写入中…"_s
        : !writeError.isEmpty()
            ? (writeUncertain ? u"读回未确认"_s : u"写入失败"_s)
        : dirty          ? u"待写入 RAM"_s
        : writeConfirmed ? u"已写入 RAM"_s
        : fresh          ? u"RAM 已读回"_s
                         : u"未读回"_s);
    paramsNote->setFullText(
        writeError.isEmpty()
            ? u"关桥空闲时可写入 RAM 标定限值与扫转速度；不自动写入 Flash。"_s
            : writeError);
    const bool attention = dirty || !writeError.isEmpty();
    if (paramsSyncLbl->property("dirty") != attention) {
      paramsSyncLbl->setProperty("dirty", attention);
      paramsSyncLbl->style()->unpolish(paramsSyncLbl);
      paramsSyncLbl->style()->polish(paramsSyncLbl);
    }
    paramsResetBtn->setEnabled(editable);
    paramsApplyBtn->setEnabled(editable && dirty);
  }

  void refresh() {
    const auto p = hasFreshSnapshot() ? parameters : QJsonObject{};
    const auto& item = items[index];
    const bool encEnabled = encoderTableCheck->isChecked();
    title->setText(item.title);
    description->setText(item.description);
    setup->setText(item.setup);
    encoderTableCheck->setVisible(index == 2);
    const QString effectText =
        index == 1 ? u"将依次执行相电阻（cal r）和相电感（cal l）。"_s
        : index == 2
            ? (encEnabled
                   ? u"更新方向与换相偏置，启用新的编码器误差表，并停用旧齿槽补偿。"_s
                   : u"更新方向与换相偏置，停用旧编码器误差表和齿槽补偿。"_s)
            : QString{};
    effectLabel->setVisible(!effectText.isEmpty());
    effectLabel->setText(effectText);
    for (int i = 0; i < int(items.size()); ++i) {
      states[i]->setText(summary(i, p));
      QString tone = u"idle"_s;
      if (available && !p.isEmpty()) {
        if (i == 0) {
          const int mask = p["current_zero_valid_mask"].toInt();
          tone = mask == 7 ? u"done"_s : (mask > 0 ? u"partial"_s : u"idle"_s);
        } else if (i == 1) {
          const bool hasR = p["phase_resistance_ohm"].toDouble() > 0;
          const bool hasL = p["phase_inductance_h"].toDouble() > 0;
          tone = (hasR && hasL) ? u"done"_s : (hasR ? u"partial"_s : u"idle"_s);
        } else if (i == 2) {
          if (p["commutation_calibrated"].toInt()) {
            tone = p["encoder_correction_enabled"].toInt() ? u"done"_s
                                                           : u"partial"_s;
          }
        } else if (p["cogging_enabled"].toInt()) {
          tone = u"done"_s;
        }
      }
      if (itemDots[i] && itemDots[i]->property("tone") != tone) {
        itemDots[i]->setProperty("tone", tone);
        itemDots[i]->style()->unpolish(itemDots[i]);
        itemDots[i]->style()->polish(itemDots[i]);
      }
    }
    auto metric = [&](int i, const QString& name, const QString& key,
                      const QString& unit = {}, double factor = 1,
                      bool valid = true) {
      metricNames[i]->setText(name);
      metricValues[i]->setText(
          valid && p.contains(key)
              ? (number(p, key, factor) + " " + unit).trimmed()
              : u"—"_s);
    };
    const bool comm = p["commutation_calibrated"].toInt();
    if (index == 0) {
      for (int i = 0; i < 3; ++i)
        metric(i, QString(QChar('A' + i)) + u" 相零偏"_s,
               "offset_" + QString(QChar('a' + i)), "counts", 1,
               p["current_zero_valid_mask"].toInt() & (1 << i));
    } else if (index == 1) {
      metric(0, u"相电阻 R"_s, "phase_resistance_ohm", u"Ω"_s, 1,
             p["phase_resistance_ohm"].toDouble() > 0);
      metric(1, u"相电感 L"_s, "phase_inductance_h", "mH", 1000,
             p["phase_inductance_h"].toDouble() > 0);
      metric(2, u"校准电流上限"_s, "calibration_current_a", "A");
    } else if (index == 2) {
      metric(0, u"编码器方向"_s, "direction", {}, 1, comm);
      metric(1, u"换相偏置"_s, "electrical_offset_rad", "rad", 1, comm);
      metric(2, u"校正满幅"_s, "encoder_correction_scale_turns", u"°"_s, 360,
             p["encoder_correction_enabled"].toInt());
    } else {
      metric(0, u"补偿满幅"_s, "cogging_scale_a", "mA", 1000,
             p["cogging_enabled"].toInt());
      metric(1, u"运行限流"_s, "current_limit_a", "A");
      metric(2, u"转矩常数 Kt"_s, "torque_constant_nm_per_a", u"N·m/A"_s);
    }
    const bool enc = index == 2;
    const QString key = enc ? "encoder_correction" : "cogging";
    plot->nodes = snapshot["tables"].toObject()[key].toArray();
    plot->scale = enc ? p["encoder_correction_scale_turns"].toDouble() * 360
                      : p["cogging_scale_a"].toDouble() * 1000;
    plot->encoder = enc;
    const bool showPlot = (enc || index == 3) && p[key + "_enabled"].toInt() &&
                          plot->nodes.size() == 256;
    plot->hoverIndex = -1;
    plot->setVisible(showPlot);
    plotEmpty->setVisible((enc || index == 3) && !showPlot);
    plot->update();
    refreshState();
  }

  void refreshState() {
    const auto uid = device["info"].toObject()["board_uid"].toString();
    const bool fresh = hasFreshSnapshot();
    const bool encEnabled = encoderTableCheck->isChecked();
    const auto& item = items[index];
    encoderTableCheck->setEnabled(!busy);
    const auto status = device["status"].toObject();
    const auto off = [&](const QString& k) {
      return status[k] == 0 || status[k] == false;
    };
    const bool latched = statusFaulted();
    faultStrip->setVisible(latched);
    if (latched) {
      faultText->setText(u"设备故障已锁存　"_s +
                         bench::faultDescriptions(status).join(u" · "_s));
      clear->setEnabled(
          !uid.isEmpty() &&
          (status["state"] == "fault" || status["state"] == "idle") &&
          device::hasConfirmedProtection(status) && !busy && !unknown &&
          off("pwm") && off("armed") && off("zero_active"));
    }
    const bool idle = isDeviceIdle();
    const QString readyAction =
        index == 1   ? u"r"_s
        : index == 2 ? (encEnabled ? u"encoder"_s : u"commutation"_s)
                     : item.action;
    const auto reply = device["readiness"].toObject()[readyAction].toObject();
    const bool deviceReady =
        idle && (index == 0 || (reply["ok"] == true && reply["ready"] == true));
    ready->setText(unknown                                   ? u"输出未知"_s
                   : !available                              ? u"未连接"_s
                   : latched                                 ? u"故障锁存"_s
                   : !device::hasConfirmedProtection(status) ? u"状态未知"_s
                   : busy && !quietOperation                 ? u"设备忙"_s
                   : !fresh                                  ? u"等待读取 RAM"_s
                   : deviceReady ? u"设备就绪"_s
                                 : u"未就绪 "_s + reply["reason"].toString());
    const bool enabled = !busy && !unknown;
    run->setText(u"开始标定"_s);
    run->setEnabled(enabled && deviceReady);
    run->setToolTip(ready->text());
    paramsBtn->setEnabled(enabled && available);
    read->setEnabled(enabled && available && !uid.isEmpty() && !latched);
    for (auto* button : list->buttons()) button->setEnabled(!busy);
    cancel->setVisible(executing);
    const bool equal = fresh && saved["board_uid"] == uid &&
                       saved["parameters"] == snapshot["parameters"] &&
                       saved["tables"] == snapshot["tables"];
    storage->setText(!fresh  ? u"等待读取 RAM"_s
                     : equal ? u"当前 RAM 与保存快照一致"_s
                     : !lastReadbacks.isEmpty()
                         ? u"标定结果已读回 RAM，可保存整份配置。"_s
                         : u"保存整份 RAM 配置，包含两张补偿表。"_s);
    save->setText(u"保存到 Flash"_s);
    save->setEnabled(enabled && idle && !equal);
    verify->setVisible(!uid.isEmpty() && saved["board_uid"] == uid);
    verify->setEnabled(enabled && idle);
    syncBaselineFromSnapshot();
    syncParamsDialogUi(!paramsDialog->isVisible());
  }
};

GuideCalibrationPanel::GuideCalibrationPanel(QWidget* parent)
    : QWidget(parent), ui_(std::make_unique<Ui>(this)) {
  setObjectName("guideCalibrationPanel");
}
GuideCalibrationPanel::~GuideCalibrationPanel() = default;
bool GuideCalibrationPanel::hasFreshSnapshot() const {
  return ui_ && ui_->hasFreshSnapshot();
}
bool GuideCalibrationPanel::selectTask(const QString& task) {
  const int i = taskIndex(task);
  if (i < 0) return false;
  if (i == 2 && task == "cal.commutation") {
    const QSignalBlocker b(ui_->encoderTableCheck);
    ui_->encoderTableCheck->setChecked(false);
  } else if (i == 2 && (task == "cal.encoder-basic" || task == "cal.encoder")) {
    const QSignalBlocker b(ui_->encoderTableCheck);
    ui_->encoderTableCheck->setChecked(true);
  }
  ui_->select(i);
  return true;
}
void GuideCalibrationPanel::setAppearance(const AppearanceTheme& theme) {
  ui_->plot->lineColor = theme.semanticInk(theme.accent(), theme.surface());
  ui_->plot->update();
}
void GuideCalibrationPanel::setSnapshot(const QJsonObject& snapshot,
                                        const QString& completedTask) {
  const bool sameDevice =
      snapshot.isEmpty() || (ui_->snapshotUid == snapshot["board_uid"] &&
                             ui_->snapshotSource == snapshot["source"]);
  const auto pending = sameDevice ? ui_->dirtyParamValues() : QJsonObject{};
  const auto previous = sameDevice ? ui_->parameters : QJsonObject{};
  if (!sameDevice) {
    ui_->lastReadbacks.clear();
    ui_->clearWriteFeedback();
  }
  if (!snapshot.isEmpty()) {
    ui_->snapshotUid = snapshot["board_uid"];
    ui_->snapshotSource = snapshot["source"];
  }
  ui_->snapshot = snapshot;
  ui_->parameters = snapshot["source"] == "simulation"
                        ? snapshot["parameters"].toObject()
                        : guide::configurationParameters(snapshot);
  const int i = taskIndex(completedTask);
  if (i >= 0 && !snapshot.isEmpty()) {
    auto change = summary(i, ui_->parameters);
    if (!previous.isEmpty() && summary(i, previous) != change)
      change = summary(i, previous) + u" → "_s + change;
    const QString& key = items[i].task;
    ui_->lastReadbacks[key] =
        QTime::currentTime().toString("HH:mm:ss") + u" 已读回 · "_s + change;
    if (i == ui_->index) showMessage(ui_->lastReadbacks[key]);
  }
  const bool dialogOpen = ui_->paramsDialog && ui_->paramsDialog->isVisible();
  if (dialogOpen && ui_->hasFreshSnapshot()) {
    ui_->syncBaselineFromSnapshot();
    for (auto it = ui_->paramBaseline.begin(); it != ui_->paramBaseline.end();
         ++it) {
      if (!pending.contains(it.key()))
        ui_->paramDraft.insert(it.key(), it.value());
    }
  }
  ui_->refresh();
  if (dialogOpen && ui_->hasFreshSnapshot()) {
    ui_->syncParamsDialogUi(true);
  }
}
void GuideCalibrationPanel::setSavedSnapshot(const QJsonObject& snapshot) {
  if (snapshot == ui_->saved) return;
  ui_->saved = snapshot;
  ui_->refresh();
}
void GuideCalibrationPanel::setState(const QJsonObject& device, bool available,
                                     bool busy, bool unknown,
                                     bool statusOrLocalWrite) {
  if (available == ui_->available && busy == ui_->busy &&
      unknown == ui_->unknown && device == ui_->device &&
      statusOrLocalWrite == ui_->quietOperation) {
    return;
  }
  const bool wasFresh = ui_->hasFreshSnapshot();
  const auto info = device["info"].toObject();
  const auto newUid = info.value("board_uid").toString();
  const auto oldUid =
      ui_->snapshotUid.isString()
          ? ui_->snapshotUid.toString()
          : ui_->device["info"].toObject().value("board_uid").toString();
  const bool readbackReset = info.isEmpty() &&
                             device["status"].toObject().isEmpty() &&
                             device["readiness"].toObject().isEmpty();
  const bool sourceChanged =
      ui_->available &&
      (!available || readbackReset ||
       (!oldUid.isEmpty() && !newUid.isEmpty() && oldUid != newUid));
  if (sourceChanged) {
    ui_->clearWriteFeedback();
    ui_->lastReadbacks.clear();
    if (ui_->snapshot["board_uid"] != newUid || !available) {
      ui_->snapshotUid = {};
      ui_->snapshotSource = {};
    }
  }
  ui_->device = device;
  ui_->available = available;
  ui_->busy = busy;
  ui_->unknown = unknown;
  ui_->quietOperation = statusOrLocalWrite;
  if (wasFresh == ui_->hasFreshSnapshot())
    ui_->refreshState();
  else
    ui_->refresh();
  if (sourceChanged) {
    ui_->paramDraft = ui_->paramBaseline;
    ui_->syncParamsDialogUi(true);
  }
}
void GuideCalibrationPanel::setExecuting(bool executing) {
  if (executing == ui_->executing) return;
  ui_->executing = executing;
  ui_->refreshState();
}
void GuideCalibrationPanel::showMessage(const QString& message) {
  ui_->feedback->setFullText(message);
}
void GuideCalibrationPanel::openParametersDialog() {
  if (!ui_) return;
  const bool fresh = ui_->hasFreshSnapshot();
  for (const auto& s : kCalParamSpecs) {
    const QString key = QString::fromLatin1(s.key);
    const auto v = ui_->parameters.value(key);
    const double base = fresh && v.isDouble() && std::isfinite(v.toDouble())
                            ? v.toDouble()
                            : s.defaultVal;
    ui_->paramBaseline.insert(key, base);
    ui_->paramDraft.insert(key, base);
  }
  ui_->syncParamsDialogUi(true);
  ui_->paramsDialog->open();
}
void GuideCalibrationPanel::setParameterWritePending() {
  ui_->clearWriteFeedback();
  ui_->writePending = true;
  ui_->writeFeedbackTimer->start(250);
  ui_->syncParamsDialogUi(false);
}
void GuideCalibrationPanel::notifyParameterWriteFailed(
    const QString& summary, bool verificationUncertain) {
  ui_->clearWriteFeedback();
  ui_->writeError = summary;
  ui_->writeUncertain = verificationUncertain;
  ui_->syncParamsDialogUi(false);
  showMessage(summary);
}
void GuideCalibrationPanel::notifyParametersWritten(const QJsonObject& params,
                                                    const QString& summary) {
  if (!ui_) return;
  for (auto it = params.begin(); it != params.end(); ++it) {
    ui_->parameters.insert(it.key(), it.value());
    ui_->paramBaseline.insert(it.key(), it.value());
    ui_->paramDraft.insert(it.key(), it.value());
  }
  const bool confirmWrite = ui_->writePending;
  ui_->clearWriteFeedback();
  ui_->writeConfirmed = confirmWrite;
  ui_->refresh();
  ui_->syncParamsDialogUi(true);
  ui_->paramsSyncLbl->setToolTip(summary);
}
void GuideCalibrationPanel::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  ui_->columns->setDirection(width() < 740 ? QBoxLayout::TopToBottom
                                           : QBoxLayout::LeftToRight);
}
