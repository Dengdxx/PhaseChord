/** @file appearance_page.cpp
 *  @brief 实现工作台外观设置、配色预览和草稿应用。
 */

#include "appearance_page.hpp"

#include <qwt_plot.h>
#include <qwt_plot_canvas.h>
#include <qwt_plot_curve.h>
#include <qwt_plot_grid.h>
#include <qwt_scale_engine.h>
#include <qwt_scale_widget.h>
#include <qwt_text.h>

#include <QAbstractItemView>
#include <QButtonGroup>
#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStyle>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>

#include "appearance_color_picker.hpp"
#include "shell/elided_label.hpp"
#include "wave/wave_data.hpp"

using namespace Qt::StringLiterals;

namespace {
constexpr int kPageMargin = 24;
constexpr int kPanelInset = 16;
constexpr int kEditorWidth = 356;
constexpr int kWheelDiameter = 264;
constexpr int kToneStripWidth = 36;
constexpr int kPreviewWidth = 250;
constexpr int kPanelGap = 16;
constexpr int kAccentRole = AppearanceColorPicker::ColorCount - 1;

constexpr std::pair<const char16_t*, AppearanceHarmony> kHarmonyOptions[]{
    {u"自定义", AppearanceHarmony::Custom},
    {u"类似色", AppearanceHarmony::Analogous},
    {u"单色", AppearanceHarmony::Monochromatic},
    {u"三色", AppearanceHarmony::Triad},
    {u"互补色", AppearanceHarmony::Complementary},
    {u"分裂互补色", AppearanceHarmony::SplitComplementary},
    {u"双分裂互补色", AppearanceHarmony::DoubleSplitComplementary},
    {u"方形", AppearanceHarmony::Square},
    {u"复合色", AppearanceHarmony::Compound},
    {u"色调", AppearanceHarmony::Shades},
};

QLabel* Heading(const QString& title, QWidget* parent) {
  auto* heading = new QLabel(title, parent);
  heading->setObjectName(u"heading"_s);
  return heading;
}

QString Hex(const QColor& color) { return color.name(QColor::HexRgb).toUpper(); }

QIcon Swatch(const QColor& color, const QColor& outline) {
  QPixmap pixmap(40, 28);
  pixmap.setDevicePixelRatio(2.0);
  pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(outline);
  painter.setBrush(color);
  painter.drawRoundedRect(QRectF(0.5, 0.5, 19, 13), 2, 2);
  return QIcon(pixmap);
}
}  // namespace

class AppearancePage::PaletteStrip : public QWidget {
 public:
  explicit PaletteStrip(QWidget* parent) : QWidget(parent) {
    setObjectName(u"appearancePaletteStrip"_s);
    setAccessibleName(u"整套配色预览"_s);
    setFixedHeight(34);
  }

  void setColors(const AppearanceColorPicker::Colors& colors) {
    if (colors_ == colors) { return; }
    colors_ = colors;
    update();
  }

  void setOutline(const QColor& outline) {
    outline_ = outline;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    const QRectF bounds = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath shape;
    shape.addRoundedRect(bounds, 5, 5);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setClipPath(shape);
    const qreal width = bounds.width() / colors_.size();
    for (std::size_t index = 0; index < colors_.size(); ++index) {
      painter.fillRect(QRectF(bounds.left() + index * width, bounds.top(), width, bounds.height()), colors_[index]);
    }
    painter.setClipping(false);
    painter.strokePath(shape, QPen(outline_));
  }

 private:
  AppearanceColorPicker::Colors colors_;
  QColor outline_;
};

AppearancePage::AppearancePage(const AppearanceOverrides& saved,
                               std::function<bool(const AppearanceOverrides&)> apply,
                               QWidget* parent)
    : QWidget(parent), apply_(std::move(apply)), saved_(AppearanceTheme(saved).overrides()),
      fields_{{
          {u"窗口背景"_s, "appearanceBackground", &AppearanceOverrides::background, &AppearanceTheme::background},
          {u"面板背景"_s, "appearanceSurface", &AppearanceOverrides::surface, &AppearanceTheme::surface},
          {u"文字颜色"_s, "appearanceText", &AppearanceOverrides::text, &AppearanceTheme::text},
          {u"强调色"_s, "appearanceAccent", &AppearanceOverrides::accent, &AppearanceTheme::accent},
      }} {
  setObjectName(u"appearancePage"_s);

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(kPageMargin, 16, kPageMargin, 16);

  auto* scroll = new QScrollArea(this);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidgetResizable(true);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll->viewport()->setObjectName(u"scrollViewport"_s);
  auto* content = new QWidget;
  content->setObjectName(u"scrollContent"_s);
  auto* content_layout = new QVBoxLayout(content);
  content_layout->setContentsMargins(0, 0, 0, 0);
  panels_ = new QBoxLayout(QBoxLayout::LeftToRight);
  panels_->setSpacing(kPanelGap);
  editor_ = BuildForm();
  editor_->setFixedWidth(kEditorWidth);
  panels_->addWidget(editor_);
  panels_->addWidget(BuildPreview(), 1);
  content_layout->addLayout(panels_, 1);
  scroll->setWidget(content);
  layout->addWidget(scroll, 1);

  UpdatePageStyle();
  SelectColor(kAccentRole);
  UpdateHarmonyControls();
  SetDraft(saved_);
}

void AppearancePage::UpdatePageStyle() {
  const AppearanceTheme active(saved_);
  const auto normal_border = active.panelMuted(QColor(u"#c9c6b9"_s));
  const auto focus_border =
      active.semanticInk(active.accent(), active.surface(), 3.0);
  const auto error_ink =
      active.semanticInk(QColor(u"#a13a32"_s), active.surface());
  const auto subtle_bg = active.subtleBackground();
  const auto muted_ink = active.panelMuted(QColor(u"#66645c"_s));
  const QWidget* top = parentWidget() ? parentWidget()->window() : this;
  const QString base = (top == this || top->styleSheet().isEmpty())
                           ? active.styleSheet()
                           : QString{};
  const auto sheet =
      base +
      uR"(
    QLineEdit[appearanceColorInput="true"] { background: %1; color: %2; border: 1px solid %3;
      border-radius: 5px; padding: 5px 8px; selection-background-color: %4; selection-color: %5; }
    QLineEdit[appearanceColorInput="true"]:focus, QPushButton#appearanceSwatch:focus { border-color: %6; }
    QPushButton#appearanceSwatch:checked, QPushButton#appearanceLinkHues:checked {
      background: %4; color: %5; border-color: %6; }
    QFrame#appearanceSlotRow { border: 1px solid transparent; border-radius: 6px; background: transparent; }
    QFrame#appearanceSlotRow[activeSlot="true"] { background: %8; border-color: %6; }
    QLabel#appearanceValueLabel { font-size: 13px; font-weight: 600; }
    QLabel#appearanceContrastHint { color: %9; font-size: 12px; font-family: Consolas; }
    QLabel#appearanceFeedback { color: %7; }
  )"_s.arg(Hex(active.surface()), Hex(active.text()), Hex(normal_border),
           Hex(active.selectionBackground()),
           Hex(active.selectionText(QColor(u"#141413"_s))), Hex(focus_border),
           Hex(error_ink), Hex(subtle_bg), Hex(muted_ink));
  if (styleSheet() != sheet) setStyleSheet(sheet);
  color_picker_->setOutlineColors(active.panelMuted(QColor(u"#c9c6b9"_s)),
                                  focus_border);
  palette_strip_->setOutline(active.panelMuted(QColor(u"#e2e0d6"_s)));
}

QFrame* AppearancePage::BuildForm() {
  auto* form = new QFrame(this);
  form->setObjectName(u"card"_s);
  auto* layout = new QVBoxLayout(form);
  layout->setContentsMargins(kPanelInset, 14, kPanelInset, kPanelInset);
  layout->setSpacing(12);
  auto* heading = new QHBoxLayout;
  heading->addWidget(Heading(u"界面配色"_s, form));
  heading->addStretch();
  auto* random = new QPushButton(u"随机"_s, form);
  random->setObjectName(u"appearanceRandom"_s);
  random->setAccessibleName(u"随机配色"_s);
  random->setToolTip(u"生成一套随机配色"_s);
  connect(random, &QPushButton::clicked, this, [this] {
    SetDraft(randomAppearancePalette(AppearanceTheme(draft_), CurrentHarmony()));
  });
  heading->addWidget(random);
  link_hues_ = new QPushButton(u"联动色相"_s, form);
  link_hues_->setObjectName(u"appearanceLinkHues"_s);
  link_hues_->setCheckable(true);
  link_hues_->setToolTip(u"拖动色轮时，其余颜色跟着旋转色相。"_s);
  heading->addWidget(link_hues_);
  layout->addLayout(heading);

  auto* harmony_row = new QHBoxLayout;
  auto* harmony_label = new QLabel(u"色彩和谐"_s, form);
  harmony_ = new QComboBox(form);
  harmony_->setObjectName(u"appearanceHarmony"_s);
  harmony_->setAccessibleName(harmony_label->text());
  harmony_label->setBuddy(harmony_);
  for (const auto& [label, mode] : kHarmonyOptions) {
    harmony_->addItem(QString::fromUtf16(label), static_cast<int>(mode));
  }
  connect(harmony_, &QComboBox::currentIndexChanged, this, [this] {
    UpdateHarmonyControls();
    const auto mode = CurrentHarmony();
    if (mode != AppearanceHarmony::Custom) {
      SelectColor(kAccentRole);
      SetDraft(makeHarmonyPalette(AppearanceTheme(draft_), mode));
    }
  });
  harmony_row->addWidget(harmony_label);
  harmony_row->addWidget(harmony_, 1);
  layout->addLayout(harmony_row);

  auto* fields = new QVBoxLayout;
  fields->setSpacing(2);
  auto* swatches = new QButtonGroup(form);
  for (int row = 0; row < static_cast<int>(fields_.size()); ++row) {
    auto& field = fields_[row];
    field.row = new QFrame(form);
    field.row->setObjectName(u"appearanceSlotRow"_s);
    field.row->setProperty("activeSlot", false);
    field.row->setProperty("slotIndex", row);
    field.row->setCursor(Qt::PointingHandCursor);
    field.row->installEventFilter(this);
    auto* row_layout = new QHBoxLayout(field.row);
    row_layout->setContentsMargins(6, 2, 6, 2);
    row_layout->setSpacing(8);
    auto* label =
        new QLabel(u"%1  %2"_s.arg(row + 1).arg(field.label), field.row);
    row_layout->addWidget(label, 1);
    field.swatch = new QPushButton(field.row);
    field.swatch->setObjectName(u"appearanceSwatch"_s);
    field.swatch->setCheckable(true);
    swatches->addButton(field.swatch, row);
    field.swatch->setFixedWidth(44);
    field.swatch->setIconSize(QSize(20, 14));
    field.swatch->setAccessibleName(u"选择%1"_s.arg(field.label));
    field.swatch->setToolTip(field.swatch->accessibleName());
    row_layout->addWidget(field.swatch);
    field.input = new QLineEdit(field.row);
    field.input->setObjectName(QString::fromLatin1(field.name));
    field.input->setAccessibleName(field.label);
    field.input->setProperty("appearanceColorInput", true);
    field.input->setFixedWidth(104);
    label->setBuddy(field.input);
    row_layout->addWidget(field.input);
    fields->addWidget(field.row);
    connect(field.input, &QLineEdit::textEdited, this,
            [this, row] { SelectColor(row); });
    connect(field.input, &QLineEdit::textChanged, this, [this] {
      harmony_->setCurrentIndex(0);
      RefreshPreview();
    });
    connect(field.input, &QLineEdit::editingFinished, this, [input = field.input] {
      const auto color = parseAppearanceColor(input->text());
      if (color.isValid()) { input->setText(Hex(color)); }
    });
  }
  connect(swatches, &QButtonGroup::idClicked, this, &AppearancePage::SelectColor);
  layout->addLayout(fields);

  color_picker_ = new AppearanceColorPicker(form);
  color_picker_->setObjectName(u"appearanceColorPicker"_s);
  color_picker_->setWheelSize(kWheelDiameter);
  layout->addWidget(color_picker_, 0, Qt::AlignHCenter);
  connect(link_hues_, &QPushButton::toggled, this, &AppearancePage::UpdateHarmonyControls);
  connect(color_picker_, &AppearanceColorPicker::activeColorChanged, this, &AppearancePage::SelectColor);
  connect(color_picker_, &AppearanceColorPicker::colorsChanged, this,
          [this](const AppearanceColorPicker::Colors& colors, AppearanceColorPicker::ColorEdit edit) {
    if (edit == AppearanceColorPicker::ColorEdit::Manual) { harmony_->setCurrentIndex(0); }
    const AppearanceTheme before(draft_);
    for (std::size_t index = 0; index < fields_.size(); ++index) {
      const auto& field = fields_[index];
      if (colors[index] == (before.*field.color)()) { continue; }
      const QSignalBlocker blocked(field.input);
      field.input->setText(Hex(colors[index]));
    }
    RefreshPreview();
  });

  feedback_ = new ElidedLabel(Qt::ElideRight, form);
  feedback_->setObjectName(u"appearanceFeedback"_s);
  auto feedback_policy = feedback_->sizePolicy();
  feedback_policy.setRetainSizeWhenHidden(true);
  feedback_->setSizePolicy(feedback_policy);
  layout->addWidget(feedback_);

  palette_strip_ = new PaletteStrip(form);
  layout->addWidget(palette_strip_);

  auto* actions = new QHBoxLayout;
  actions->setSpacing(8);
  restore_button_ = new QPushButton(u"恢复默认"_s, form);
  restore_button_->setObjectName(u"appearanceReset"_s);
  connect(restore_button_, &QPushButton::clicked, this, [this] { ResetDraft({}); });
  actions->addWidget(restore_button_);
  actions->addStretch();
  undo_button_ = new QPushButton(u"撤销更改"_s, form);
  undo_button_->setObjectName(u"appearanceUndo"_s);
  connect(undo_button_, &QPushButton::clicked, this, [this] { ResetDraft(saved_); });
  actions->addWidget(undo_button_);
  apply_button_ = new QPushButton(u"应用"_s, form);
  apply_button_->setObjectName(u"primary"_s);
  apply_button_->setProperty("appearanceApply", true);
  connect(apply_button_, &QPushButton::clicked, this, [this] {
    if (!apply_(draft_)) {
      feedback_->setFullText(
          u"无法保存配色。请检查本机设置的写入权限后重试。"_s);
      feedback_->show();
      return;
    }
    saved_ = draft_;
    UpdatePageStyle();
    SetDraft(saved_);
  });
  actions->addWidget(apply_button_);
  layout->addLayout(actions);
  layout->addStretch();
  return form;
}

QWidget* AppearancePage::BuildPreview() {
  preview_ = new QFrame(this);
  preview_->setObjectName(u"root"_s);
  preview_->setAttribute(Qt::WA_StyledBackground);
  preview_->setAttribute(Qt::WA_TransparentForMouseEvents);
  preview_->setMinimumWidth(kPreviewWidth);
  auto* layout = new QVBoxLayout(preview_);
  layout->setContentsMargins(kPanelInset, 14, kPanelInset, kPanelInset);
  layout->setSpacing(12);

  auto* header = new QHBoxLayout;
  header->addWidget(Heading(u"实时预览"_s, preview_));
  header->addStretch();
  auto* primary = new QPushButton(u"刷新状态"_s, preview_);
  primary->setObjectName(u"primary"_s);
  primary->setFocusPolicy(Qt::NoFocus);
  primary->setAutoDefault(false);
  header->addWidget(primary);
  layout->addLayout(header);

  sample_status_ = new QTableWidget(2, 2, preview_);
  sample_status_->setFocusPolicy(Qt::NoFocus);
  sample_status_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  sample_status_->setSelectionBehavior(QAbstractItemView::SelectRows);
  sample_status_->setShowGrid(false);
  sample_status_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  sample_status_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  sample_status_->setHorizontalHeaderLabels({u"动作"_s, u"状态"_s});
  auto* table_header = sample_status_->horizontalHeader();
  table_header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  table_header->setSectionResizeMode(0, QHeaderView::Stretch);
  table_header->setSectionResizeMode(1, QHeaderView::Fixed);
  table_header->resizeSection(1, 116);
  sample_status_->verticalHeader()->hide();
  const int row_height = sample_status_->fontMetrics().height() + 12;
  table_header->setFixedHeight(row_height);
  sample_status_->verticalHeader()->setDefaultSectionSize(row_height);
  sample_status_->setFixedHeight(row_height * 3 + 2);
  sample_status_->setItem(0, 0, new QTableWidgetItem(u"电流闭环"_s));
  sample_status_->setItem(0, 1, new QTableWidgetItem(u"待处理"_s));
  sample_status_->setItem(1, 0, new QTableWidgetItem(u"相电阻标定"_s));
  sample_status_->setItem(1, 1, new QTableWidgetItem(u"已就绪"_s));
  sample_status_->selectRow(0);
  layout->addWidget(sample_status_);

  QString error;
  const auto model = wave::load(u":/wave-demo.csv"_s, error);
  auto* plot_title = new QLabel(u"Iq 电流 · 模型演示"_s, preview_);
  plot_title->setObjectName(u"muted"_s);
  layout->addWidget(plot_title);
  sample_plot_ = new QwtPlot(preview_);
  sample_plot_->setObjectName(u"appearanceSamplePlot"_s);
  sample_plot_->setMinimumHeight(168);
  sample_plot_->setAttribute(Qt::WA_StyledBackground);
  auto* canvas = new QwtPlotCanvas(sample_plot_);
  canvas->setObjectName(u"appearancePlotCanvas"_s);
  canvas->setFrameStyle(QFrame::NoFrame);
  sample_plot_->setCanvas(canvas);
  QFont axis_font = font();
  axis_font.setPointSize(9);
  for (auto axis : {QwtAxis::XBottom, QwtAxis::YLeft}) {
    sample_plot_->setAxisFont(axis, axis_font);
    sample_plot_->setAxisMaxMinor(axis, 0);
  }
  sample_plot_->axisScaleEngine(QwtAxis::YLeft)->setMargins(0, 0.02);
  QwtText time_title(u"时间 (ms)"_s, QwtText::PlainText);
  time_title.setFont(axis_font);
  sample_plot_->setAxisTitle(QwtAxis::XBottom, time_title);
  QwtText current_title(u"电流 (A)"_s, QwtText::PlainText);
  current_title.setFont(axis_font);
  sample_plot_->setAxisTitle(QwtAxis::YLeft, current_title);
  sample_grid_ = new QwtPlotGrid;
  sample_grid_->attach(sample_plot_);
  sample_curve_ = new QwtPlotCurve;
  sample_curve_->setRenderHint(QwtPlotItem::RenderAntialiased);
  if (model && !model->captures.isEmpty()) {
    auto samples = model->captures.first().series(wave::Signal::Iq);
    for (auto& sample : samples) { sample.setX(sample.x() * 1000); }
    sample_curve_->setSamples(samples);
  }
  sample_curve_->attach(sample_plot_);
  layout->addWidget(sample_plot_, 1);
  return preview_;
}

void AppearancePage::SetDraft(const AppearanceOverrides& colors) {
  draft_ = colors;
  const AppearanceTheme theme(draft_);
  for (const auto& field : fields_) {
    const QSignalBlocker blocked(field.input);
    field.input->setText(Hex((theme.*field.color)()));
  }
  RefreshPreview();
}

void AppearancePage::ResetDraft(const AppearanceOverrides& colors) {
  harmony_->setCurrentIndex(0);
  SetDraft(colors);
}

void AppearancePage::SelectColor(int index) {
  fields_[index].swatch->setChecked(true);
  color_picker_->setActiveColor(index);
  color_picker_->setActiveColorLabel(fields_[index].label);
  for (int row = 0; row < static_cast<int>(fields_.size()); ++row) {
    if (!fields_[row].row) {
      continue;
    }
    const bool active = row == index;
    if (fields_[row].row->property("activeSlot").toBool() == active) {
      continue;
    }
    fields_[row].row->setProperty("activeSlot", active);
    fields_[row].row->style()->unpolish(fields_[row].row);
    fields_[row].row->style()->polish(fields_[row].row);
  }
}

bool AppearancePage::eventFilter(QObject* watched, QEvent* event) {
  if (event->type() == QEvent::MouseButtonPress) {
    if (const auto* mouse = static_cast<QMouseEvent*>(event);
        mouse->button() == Qt::LeftButton) {
      const QVariant idx = watched->property("slotIndex");
      if (idx.isValid()) {
        SelectColor(idx.toInt());
      }
    }
  }
  return QWidget::eventFilter(watched, event);
}

AppearanceHarmony AppearancePage::CurrentHarmony() const {
  return static_cast<AppearanceHarmony>(harmony_->currentData().toInt());
}

void AppearancePage::UpdateHarmonyControls() {
  const bool custom = CurrentHarmony() == AppearanceHarmony::Custom;
  link_hues_->setVisible(custom);
  color_picker_->setLinkedHues(custom && link_hues_->isChecked());
  color_picker_->setHueAnchor(custom ? -1 : kAccentRole);
}

void AppearancePage::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape && undo_button_->isEnabled()) {
    ResetDraft(saved_);
    event->accept();
    return;
  }
  QWidget::keyPressEvent(event);
}

void AppearancePage::resizeEvent(QResizeEvent* event) {
  UpdateLayout();
  QWidget::resizeEvent(event);
}

void AppearancePage::UpdateLayout() {
  const int scroll_extent = style()->pixelMetric(QStyle::PM_ScrollBarExtent);
  const int content_width = width() - 2 * kPageMargin - scroll_extent;
  const bool stacked = content_width < kEditorWidth + kPanelGap + kPreviewWidth;
  panels_->setDirection(stacked ? QBoxLayout::TopToBottom
                                : QBoxLayout::LeftToRight);
  if (stacked) {
    editor_->setMinimumWidth(0);
    editor_->setMaximumWidth(QWIDGETSIZE_MAX);
  } else {
    editor_->setFixedWidth(kEditorWidth);
  }
  const int editor_width = stacked ? content_width : kEditorWidth;
  const int wheel_width = editor_width -
                          2 * (kPanelInset + editor_->frameWidth()) -
                          kToneStripWidth;
  int diameter = std::clamp(wheel_width, 168, kWheelDiameter);
  if (!stacked) {
    const auto margins = layout()->contentsMargins();
    const int available_height = height() - margins.top() - margins.bottom();
    const int editor_controls =
        editor_->sizeHint().height() - color_picker_->wheelSize();
    diameter =
        std::min(diameter, std::max(184, available_height - editor_controls));
  }
  color_picker_->setWheelSize(diameter);
}

void AppearancePage::RefreshPreview() {
  const AppearanceTheme defaults;
  QString feedback;
  for (const auto& field : fields_) {
    const QColor value = parseAppearanceColor(field.input->text());
    if (value.isValid()) {
      draft_.*field.override_color = value == (defaults.*field.color)() ? QColor{} : value;
    } else if (feedback.isEmpty()) {
      feedback = u"%1的色值应为 #RRGGBB 格式。"_s.arg(field.label);
    }
  }
  const AppearanceTheme theme(draft_);
  UpdatePreviewTheme(theme);

  const bool invalid_input = !feedback.isEmpty();
  const bool has_changes = invalid_input || !(theme.overrides() == saved_);
  if (!invalid_input) {
    feedback = theme.contrastError();
    const double win_ratio =
        AppearanceTheme::contrastRatio(theme.text(), theme.background());
    const double surf_ratio =
        AppearanceTheme::contrastRatio(theme.text(), theme.surface());
    color_picker_->setContrastSummary(
        u"窗口 %1:1 · 面板 %2:1"_s.arg(win_ratio, 0, 'f', 1)
            .arg(surf_ratio, 0, 'f', 1));
  } else {
    color_picker_->setContrastSummary(u"色值格式待修正"_s);
  }
  feedback_->setFullText(feedback);
  feedback_->setVisible(!feedback.isEmpty());
  restore_button_->setEnabled(invalid_input ||
                              !(theme.overrides() == AppearanceOverrides{}));
  undo_button_->setEnabled(has_changes);
  apply_button_->setEnabled(has_changes && feedback.isEmpty());
}

void AppearancePage::UpdatePreviewTheme(const AppearanceTheme& theme) {
  const auto swatch_outline = palette().color(QPalette::Mid);
  const bool colors_changed =
      !preview_colors_ || !(theme.overrides() == *preview_colors_);
  if (!colors_changed && swatch_outline_ == swatch_outline) return;

  const AppearanceTheme previous(
      preview_colors_.value_or(AppearanceOverrides{}));
  AppearanceColorPicker::Colors colors;
  for (std::size_t index = 0; index < fields_.size(); ++index) {
    const auto& field = fields_[index];
    colors[index] = (theme.*field.color)();
    if (!preview_colors_ || swatch_outline_ != swatch_outline ||
        colors[index] != (previous.*field.color)()) {
      field.swatch->setIcon(Swatch(colors[index], swatch_outline));
    }
  }
  swatch_outline_ = swatch_outline;
  if (!colors_changed) return;
  color_picker_->setColors(colors);
  palette_strip_->setColors(colors);
  const auto outline = theme.panelMuted(QColor(u"#e2e0d6"_s));
  const auto canvas = theme.plotCanvas();
  const auto sheet = theme.previewStyleSheet() +
                     uR"(
    QFrame#root { border: 1px solid %1; border-radius: 6px; }
    QFrame#appearancePlotCanvas { background: %2; }
    QWidget#appearanceSamplePlot { background: %3; border: 1px solid %1; border-radius: 5px; }
  )"_s.arg(Hex(outline), Hex(canvas), Hex(theme.surface()));
  if (preview_->styleSheet() != sheet) {
    preview_->setStyleSheet(sheet);
  }
  const bool plot_changed =
      !preview_colors_ ||
      preview_colors_->surface != theme.overrides().surface ||
      preview_colors_->text != theme.overrides().text;
  preview_colors_ = theme.overrides();
  if (!plot_changed) return;
  sample_status_->item(0, 1)->setForeground(
      theme.semanticInk(QColor(u"#86572d"_s), theme.surface()));
  sample_status_->item(1, 1)->setForeground(theme.semanticInk(QColor(u"#3e5632"_s), theme.surface()));
  sample_grid_->setMajorPen(theme.plotGrid(), 0, Qt::SolidLine);
  sample_curve_->setPen(theme.semanticInk(QColor(u"#26725e"_s), canvas, 3.0), 1.5);
  const auto axis_ink = theme.panelMuted(QColor(u"#66645c"_s));
  for (auto axis : {QwtAxis::XBottom, QwtAxis::YLeft}) {
    auto* widget = sample_plot_->axisWidget(axis);
    auto palette = widget->palette();
    palette.setColor(QPalette::WindowText, axis_ink);
    palette.setColor(QPalette::Text, axis_ink);
    widget->setPalette(palette);
    auto title = widget->title();
    title.setColor(axis_ink);
    widget->setTitle(title);
  }
  sample_plot_->replot();
}
