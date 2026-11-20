/** @file wave_page.cpp
 *  @brief 波形回放和实时示波页面。
 */

#include "wave_page.hpp"

#include "appearance.hpp"
#include "wave_data.hpp"
#include "wave_plot.hpp"

#include <QAction>
#include <QComboBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMap>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <optional>

using namespace Qt::StringLiterals;

namespace {
const QColor kChannelUnitColor("#716456");
constexpr double kLiveWindowSeconds = 5;
constexpr std::size_t kMaxLiveSamples = 2048;
constexpr int kLiveRepaintIntervalMs = 33;

// 让原生 item 样式绘制勾选框、焦点和文字。单位放在单独的右对齐列，
// 不参与选中和命中测试；文字可用宽度需先扣除单位宽度，否则长名称会盖住单位。
class ChannelDelegate : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  void setAppearance(const AppearanceTheme& theme) {
    unit_color_ = theme.panelMuted(kChannelUnitColor);
    selected_unit_color_ = theme.selectionText(kChannelUnitColor);
  }

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    QStyleOptionViewItem item(option);
    initStyleOption(&item, index);
    if (item.checkState == Qt::Checked) {
      item.font.setWeight(QFont::DemiBold);
      item.fontMetrics = QFontMetrics(item.font);
    }
    const auto unit = index.data(Qt::UserRole).toString();
    const int unitWidth = item.fontMetrics.horizontalAdvance(unit);
    const auto* style = item.widget->style();
    const QRect label = style->subElementRect(QStyle::SE_ItemViewItemText, &item, item.widget);
    item.text = item.fontMetrics.elidedText(item.text, Qt::ElideRight,
                                            label.width() - unitWidth - 12);
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, item.widget);
    painter->save();
    painter->setFont(option.font);
    painter->setPen(item.state.testFlag(QStyle::State_Selected) ? selected_unit_color_ : unit_color_);
    painter->drawText(item.rect.adjusted(0, 0, -6, 0), Qt::AlignRight | Qt::AlignVCenter, unit);
    painter->restore();
  }

 private:
  QColor unit_color_ = kChannelUnitColor;
  QColor selected_unit_color_ = kChannelUnitColor;
};

// 单行标签：按当前宽度省略文字，完整内容放进 tooltip；窗口缩放时重新计算，
// 避免长文件路径把布局撑宽。
class ElidedLabel : public QLabel {
 public:
  explicit ElidedLabel(Qt::TextElideMode mode = Qt::ElideMiddle) : mode_(mode) {
    setTextFormat(Qt::PlainText);
    setMinimumWidth(0);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  }
  void setFullText(const QString& text) {
    full_text_ = text;
    setToolTip(text);
    updateText();
  }
 protected:
  void resizeEvent(QResizeEvent* event) override {
    QLabel::resizeEvent(event);
    updateText();
  }
 private:
  void updateText() { setText(fontMetrics().elidedText(full_text_, mode_, width())); }
  Qt::TextElideMode mode_;
  QString full_text_;
};

QLabel* Text(const QString& text, QWidget* parent = nullptr) {
  auto* label = new QLabel(text, parent);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  return label;
}

// 内置模型数据只能靠资源路径识别；板上录波在触发源未知时使用固定标签。
QString RunTitle(const wave::Run& run) {
  if (run.csvPath == u":/wave-demo.csv"_s) { return u"电机模型演示 · 前馈关闭"_s; }
  if (run.csvPath == u":/wave-demo-candidate.csv"_s) { return u"同一电机模型 · 前馈开启"_s; }
  const bool board = !run.captures.isEmpty() && run.captures.first().label == u"board_trace_unknown"_s;
  return (board ? u"板上录波（触发源未知） · "_s : u"外部录波 · "_s) + run.csvPath;
}

// 动作标签转中文显示名；未知标签原样返回，使固件新增动作仍可辨认。
QString ActionName(const QString& label) {
  static const QMap<QString, QString> names{
      {u"iq_positive"_s, u"正向 Iq 阶跃"_s}, {u"iq_negative"_s, u"反向 Iq 阶跃"_s},
      {u"position_forward"_s, u"正向定位"_s}, {u"position_reverse"_s, u"反向定位"_s},
      {u"position_hold"_s, u"位置保持"_s}, {u"controlled_stop"_s, u"受控停止"_s},
      {u"saturation"_s, u"电压饱和"_s}, {u"board_trace_unknown"_s, u"板上录波（触发源未知）"_s}};
  return names.value(label, label);
}

// CSV 信号列名转中文显示名；未知列名原样返回。
QString SignalName(const QString& key) {
  static const QMap<QString, QString> names{
      {u"ia"_s, u"A 相电流"_s}, {u"ib"_s, u"B 相电流"_s},
      {u"id"_s, u"Id 电流"_s}, {u"iq"_s, u"Iq 电流"_s}, {u"iq_ref"_s, u"Iq 参考"_s},
      {u"da"_s, u"A 相占空比"_s}, {u"db"_s, u"B 相占空比"_s}, {u"dc"_s, u"C 相占空比"_s},
      {u"position"_s, u"位置"_s}, {u"velocity"_s, u"速度"_s},
      {u"velocity_ref"_s, u"参考速度"_s}, {u"acceleration_ref"_s, u"参考加速度"_s},
      {u"position_error"_s, u"跟随误差"_s}, {u"state"_s, u"轴状态"_s},
      {u"fault"_s, u"故障码"_s}, {u"voltage_limited"_s, u"电压限幅"_s},
      {u"current_limited"_s, u"电流限幅"_s}};
  return names.value(key, key);
}
}

// 页面状态：两轮录波、动作与通道控件，以及由勾选状态刷新波形图的逻辑。
struct WavePage::State {
  enum class View { Playback, Live, Stopped };
  struct LiveSample {
    double time;
    QVector<double> values;
    bool gap;
  };

  std::optional<wave::Run> baseline;
  std::optional<wave::Run> candidate;
  QComboBox* actions;
  QListWidget* channels;
  ChannelDelegate* channel_delegate;
  WavePlot* plot;
  ElidedLabel* baseline_text;
  ElidedLabel* candidate_text;
  ElidedLabel* status;
  QLabel* error;
  QLabel* action_label;
  QFrame* sources;
  QAction* clear;
  QToolButton* baseline_button;
  QToolButton* candidate_button;
  QPushButton* demo_button;
  QPushButton* live_button;
  QPushButton* replay_button;
  QPushButton* reset_button;
  QTimer* live_timer;
  std::function<void()> start_live;
  std::function<void()> stop_live;
  View view = View::Playback;
  bool live_available = false;
  bool live_dirty = false;
  double live_tick_hz = 0;
  unsigned live_decimation = 0;
  std::optional<quint32> last_live_tick;
  quint32 last_live_cycle = 0;
  quint64 elapsed_live_ticks = 0;
  quint64 missing_live_samples = 0;
  std::deque<LiveSample> live_samples;
  QSet<int> playback_checks;

  QSet<int> checkedChannels() const {
    QSet<int> checked;
    for (int i = 0; i < channels->count(); ++i) {
      if (channels->item(i)->checkState() == Qt::Checked) { checked.insert(i); }
    }
    return checked;
  }

  void updateControls() const {
    const bool playback = view == View::Playback;
    const std::array<QWidget*, 6> playback_widgets{baseline_button, candidate_button, demo_button,
                                                   sources, action_label, actions};
    for (auto* widget : playback_widgets) { widget->setVisible(playback); }
    replay_button->setVisible(!playback);
    replay_button->setEnabled(view != View::Live || live_available);
    reset_button->setVisible(view != View::Live);
    live_button->setText(view == View::Live ? u"停止示波"_s : u"实时示波"_s);
    live_button->setEnabled(live_available);
    live_button->setToolTip(live_available ? QString{} : u"连接板卡并等待当前查询结束后使用示波"_s);
  }

  // 采样只追加到上位机缓冲。按显示节奏取最近窗口，当中缺测或位置翻转时断线。
  void refreshLivePlot() {
    QVector<WavePlotChannel> visible;
    const auto& info = wave::signalsInfo();
    for (int i = 0; i < channels->count(); ++i) {
      if (channels->item(i)->checkState() != Qt::Checked) { continue; }
      const auto& signal = info[i];
      WavePlotChannel channel{SignalName(signal.name), signal.unit, {}, {}, signal.discrete,
                              static_cast<int>(signal.signal)};
      channel.baseline.reserve(static_cast<qsizetype>(live_samples.size()));
      for (const auto& sample : live_samples) {
        const double value = sample.values[i];
        const auto& points = channel.baseline;
        const bool wrapped = signal.signal == wave::Signal::Position && !points.empty() &&
                             std::abs(points.back().y() - value) > 0.5;
        if (!points.empty() && (sample.gap || wrapped)) {
          channel.baseline.append({sample.time, std::numeric_limits<double>::quiet_NaN()});
        }
        channel.baseline.append({sample.time, value});
      }
      visible.push_back(std::move(channel));
    }
    const QString state = view == View::Live ? u"正在示波"_s : u"示波已停止"_s;
    if (live_samples.empty()) {
      status->setFullText(view == View::Live ? u"等待首个样点"_s : u"未收到样点"_s);
    } else {
      status->setFullText(u"%1 · 最近 %2 秒 · %3 个样点 · 缺失 %4"_s
                              .arg(state).arg(kLiveWindowSeconds).arg(live_samples.size()).arg(missing_live_samples));
    }
    const double latest = live_samples.empty() ? 0 : live_samples.back().time;
    const double end = std::max(kLiveWindowSeconds, latest);
    plot->setLiveWindow(std::move(visible), end - kLiveWindowSeconds, end, view == View::Live);
    live_dirty = false;
  }

  void returnToPlayback() {
    if (view == View::Playback) { return; }
    const bool running = view == View::Live;
    live_timer->stop();
    live_samples.clear();
    view = View::Playback;
    if (running && stop_live) { stop_live(); }
    error->hide();
    updateControls();
    rebuildChannels(false, &playback_checks);
  }

  // 当前动作下拉框的索引对应基线 captures 的下标；候选不参与动作选择。
  const wave::Capture* selected() const {
    const int index = actions->currentIndex();
    return baseline && index >= 0 && index < baseline->captures.size()
        ? &baseline->captures[index] : nullptr;
  }

  // 候选按动作标签和同标签内的采集序号匹配；板上录波的触发源未知，
  // 无法确认与基线是同一动作，因此不参与叠加。
  const wave::Capture* matched() const {
    const auto* capture = selected();
    if (capture && candidate && capture->label != u"board_trace_unknown"_s) {
      for (const auto& other : candidate->captures) {
        if (other.label == capture->label && other.occurrence == capture->occurrence) {
          return &other;
        }
      }
    }
    return nullptr;
  }

  // 按勾选状态更新分图。colorIndex 取信号枚举值，保持通道显隐前后的颜色一致。
  void refreshPlot(bool reset_view) {
    if (view != View::Playback) { refreshLivePlot(); return; }
    QVector<WavePlotChannel> visible;
    const auto* capture = selected();
    const auto* other = matched();
    if (capture) {
      const auto& info = wave::signalsInfo();
      for (int i = 0; i < channels->count(); ++i) {
        if (channels->item(i)->checkState() != Qt::Checked) { continue; }
        const auto& signal = info[i];
        visible.push_back({SignalName(signal.name), signal.unit, capture->series(signal.signal),
                           other ? other->series(signal.signal) : QVector<QPointF>{}, signal.discrete, static_cast<int>(signal.signal)});
      }
      actions->setToolTip(u"%1 · 第 %2 次采集"_s.arg(capture->label).arg(capture->occurrence));
      QString detail = u"首个样点为 0 s"_s;
      if (!capture->command.isEmpty()) { detail += u" · 基线命令 %1"_s.arg(capture->command); }
      if (candidate) {
        if (other) {
          detail += u" · 同动作、同次采集"_s;
          if (!other->command.isEmpty()) { detail += u" · 候选命令 %1"_s.arg(other->command); }
        } else {
          const bool unknown = capture->label == u"board_trace_unknown"_s
              || (!candidate->captures.isEmpty() && candidate->captures.first().label == u"board_trace_unknown"_s);
          detail += unknown ? u" · 触发源未知，候选未叠加"_s : u" · 候选缺少匹配动作"_s;
        }
      }
      if (baseline->csvPath.startsWith(u":/"_s)) { detail += u" · 模型时基 170 MHz"_s; }
      // result.json 缺少 info.tick_hz 时按 G431 的 170 MHz 解释，需在界面上说明这一缺省。
      if (baseline->defaultTickHz && !baseline->csvPath.startsWith(u":/"_s)) {
        detail += u" · 基线时钟缺省 %1 MHz"_s.arg(baseline->tickHz / 1e6);
      }
      if (other && candidate->defaultTickHz && !candidate->csvPath.startsWith(u":/"_s)) {
        detail += u" · 候选时钟缺省 %1 MHz"_s.arg(candidate->tickHz / 1e6);
      }
      status->setFullText(detail);
    } else {
      status->setFullText(u"打开 CLI 试验目录或 trace CSV，或加载电机模型演示。"_s);
    }
    plot->setChannels(std::move(visible), reset_view);
  }

  // 依据基线数据重建通道清单。清单始终按 signalsInfo() 顺序生成，旧索引可直接沿用。
  // preserve 为 true 时保留用户已勾选的通道，用于替换或清除候选；
  // false 时按动作类型选择默认通道（定位类看位置/速度及其参考、误差，其余看 Iq/Id），
  // 无可用默认项时勾选首个可用通道。
  // 仅候选有样点的通道也可勾选，因为叠加后仍会显示。
  void rebuildChannels(bool preserve = false, const QSet<int>* restore = nullptr) {
    QSignalBlocker block(channels);
    const auto checked = restore ? *restore : preserve ? checkedChannels() : QSet<int>{};
    channels->clear();
    QListWidgetItem* first_available = nullptr;
    bool has_visible = false;
    const auto* capture = selected();
    const auto* other = matched();
    const bool live = view != View::Playback;
    const bool position = !live && capture && capture->label.contains(u"position"_s);
    for (const auto& signal : wave::signalsInfo()) {
      auto* item = new QListWidgetItem(SignalName(signal.name), channels);
      item->setData(Qt::UserRole, signal.unit);
      item->setData(Qt::AccessibleTextRole, (item->text() + u' ' + signal.unit).trimmed());
      item->setToolTip(signal.name);
      const bool available = live || (capture && (!capture->series(signal.signal).isEmpty()
                                               || (other && !other->series(signal.signal).isEmpty())));
      item->setFlags(available ? Qt::ItemIsEnabled | Qt::ItemIsUserCheckable : Qt::NoItemFlags);
      const bool preferred = position
          ? signal.signal == wave::Signal::Position || signal.signal == wave::Signal::Velocity
              || signal.signal == wave::Signal::VelocityRef || signal.signal == wave::Signal::PositionError
          : signal.signal == wave::Signal::Iq || signal.signal == wave::Signal::IqRef
              || signal.signal == wave::Signal::Id;
      const bool visible = preserve || restore ? checked.contains(channels->count() - 1) : preferred;
      item->setCheckState(available && visible ? Qt::Checked : Qt::Unchecked);
      if (available && !first_available) first_available = item;
      has_visible |= available && visible;
    }
    if (!preserve && !restore && !has_visible && first_available) first_available->setCheckState(Qt::Checked);
    refreshPlot(!preserve);
  }

  // 候选必须建立在基线之上；加载失败时只更新错误条，不破坏已加载的录波。
  bool open(const QString& path, bool as_candidate) {
    if (as_candidate && !baseline) {
      error->setText(u"请先打开基线，再叠加候选录波。"_s);
      error->show();
      return false;
    }
    QString problem;
    auto run = wave::load(path, problem);
    if (!run) {
      error->setText(u"打开失败 · %1"_s.arg(problem));
      error->show();
      return false;
    }
    applyRun(std::move(*run), as_candidate);
    return true;
  }

  void applyRun(wave::Run run, bool as_candidate) {
    returnToPlayback();
    error->hide();
    if (as_candidate) {
      candidate = std::move(run);
      candidate_text->setFullText(RunTitle(*candidate));
      clear->setEnabled(true);
      // 替换对照录波时，保留用户当前的可见通道。
      rebuildChannels(true);
    } else {
      // 外部基线替换内置模型基线时丢弃模型候选，避免两轮数据来源混杂。
      if (!run.csvPath.startsWith(u":/"_s) && candidate && candidate->csvPath.startsWith(u":/"_s)) {
        candidate.reset();
        candidate_text->setFullText(u"尚未叠加"_s);
        clear->setEnabled(false);
      }
      baseline = std::move(run);
      baseline_text->setFullText(RunTitle(*baseline));
      candidate_button->setEnabled(true);
      QSignalBlocker block(actions);
      // 按动作标签和采集序号恢复选择。首次打开优先选正向 Iq 阶跃，找不到时选首项。
      const QString old_label = actions->currentData().toString();
      actions->clear();
      int preferred = 0;
      for (const auto& capture : baseline->captures) {
        const QString key = u"%1/%2"_s.arg(capture.label).arg(capture.occurrence);
        actions->addItem(u"%1 · 第 %2 次"_s.arg(ActionName(capture.label)).arg(capture.occurrence), key);
        actions->setItemData(actions->count() - 1, capture.label, Qt::ToolTipRole);
        if (key == old_label || (old_label.isEmpty() && key == u"iq_positive/1"_s)) {
          preferred = actions->count() - 1;
        }
      }
      actions->setCurrentIndex(preferred);
      actions->setEnabled(true);
      rebuildChannels();
    }
  }
};

WavePage::WavePage(QWidget* parent) : QWidget(parent), state_(std::make_unique<State>()) {
  auto& s = *state_;
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(24, 12, 24, 12);
  layout->setSpacing(10);
  auto* toolbar = new QHBoxLayout;
  auto* title = Text(u"波形分析"_s);
  title->setObjectName(u"title"_s);
  toolbar->addWidget(title);
  toolbar->addStretch();
  s.live_button = new QPushButton(u"实时示波"_s);
  s.live_button->setObjectName(u"waveLive"_s);
  toolbar->addWidget(s.live_button);
  s.replay_button = new QPushButton(u"录波回放"_s);
  s.replay_button->setObjectName(u"waveReplay"_s);
  toolbar->addWidget(s.replay_button);
  // 基线与候选按钮共用创建流程；候选菜单多一项清除动作，且在基线就绪前保持禁用。
  auto addOpen = [this, toolbar](const QString& label, bool candidate) {
    auto* button = new QToolButton;
    button->setText(label);
    button->setObjectName(candidate ? u"waveOpenCandidate"_s : u"waveOpenBaseline"_s);
    button->setPopupMode(QToolButton::MenuButtonPopup);
    button->setMinimumWidth(button->fontMetrics().horizontalAdvance(label) + 54);
    auto* menu = new QMenu(button);
    auto* file = menu->addAction(u"打开 CSV…"_s);
    auto* directory = menu->addAction(u"打开 CLI 试验目录…"_s);
    button->setMenu(menu);
    toolbar->addWidget(button);
    auto open_file = [this, candidate] {
      const auto path = QFileDialog::getOpenFileName(this, u"打开波形 CSV"_s, {}, u"波形 CSV (*.csv);;所有文件 (*)"_s);
      if (!path.isEmpty()) { state_->open(path, candidate); }
    };
    connect(button, &QToolButton::clicked, this, open_file);
    connect(file, &QAction::triggered, this, open_file);
    connect(directory, &QAction::triggered, this, [this, candidate] {
      const auto path = QFileDialog::getExistingDirectory(this, u"打开 CLI 试验目录"_s);
      if (!path.isEmpty()) { state_->open(path, candidate); }
    });
    if (candidate) {
      menu->addSeparator();
      state_->clear = menu->addAction(u"清除候选"_s);
      state_->clear->setObjectName(u"waveClearCandidate"_s);
      state_->clear->setEnabled(false);
      state_->candidate_button = button;
      button->setEnabled(false);
    } else {
      state_->baseline_button = button;
    }
  };
  addOpen(u"打开基线"_s, false);
  addOpen(u"叠加候选"_s, true);
  s.demo_button = new QPushButton(u"模型演示"_s);
  toolbar->addWidget(s.demo_button);
  layout->addLayout(toolbar);
  s.baseline_text = new ElidedLabel;
  s.baseline_text->setObjectName(u"waveBaselineSource"_s);
  s.baseline_text->setFullText(u"尚未加载"_s);
  s.candidate_text = new ElidedLabel;
  s.candidate_text->setObjectName(u"waveCandidateSource"_s);
  s.candidate_text->setFullText(u"尚未叠加"_s);
  auto* files = new QFrame;
  s.sources = files;
  files->setObjectName(u"waveTools"_s);
  auto* sources = new QHBoxLayout(files);
  sources->setContentsMargins(16, 10, 16, 10);
  sources->setSpacing(8);
  for (auto* source : {s.baseline_text, s.candidate_text}) {
    const bool baseline = source == s.baseline_text;
    auto* sample = new QFrame;
    sample->setFixedSize(24, 2);
    sample->setObjectName(baseline ? u"baselineStroke"_s : u"candidateStroke"_s);
    sources->addWidget(sample);
    auto* role = new QLabel(baseline ? u"基线"_s : u"候选"_s);
    role->setObjectName(u"waveRunRole"_s);
    sources->addWidget(role);
    source->setAccessibleName(role->text());
    sources->addWidget(source, 1);
  }
  layout->addWidget(files);
  s.error = Text({});
  s.error->setObjectName(u"waveError"_s);
  s.error->hide();
  layout->addWidget(s.error);
  auto* controls = new QHBoxLayout;
  s.action_label = Text(u"动作"_s);
  controls->addWidget(s.action_label);
  s.actions = new QComboBox;
  s.actions->setObjectName(u"waveAction"_s);
  s.actions->setMinimumWidth(160);
  s.actions->setSizeAdjustPolicy(QComboBox::AdjustToContents);
  s.actions->setMaximumWidth(300);
  s.actions->setEnabled(false);
  controls->addWidget(s.actions);
  controls->addSpacing(8);
  s.status = new ElidedLabel(Qt::ElideRight);
  s.status->setObjectName(u"waveAlignment"_s);
  controls->addWidget(s.status, 1);
  s.reset_button = new QPushButton(u"复位视图"_s);
  controls->addWidget(s.reset_button);
  layout->addLayout(controls);
  auto* splitter = new QSplitter;
  auto* sidebar = new QWidget;
  auto* side_layout = new QVBoxLayout(sidebar);
  sidebar->setObjectName(u"channelPanel"_s);
  sidebar->setAttribute(Qt::WA_StyledBackground);
  side_layout->setContentsMargins(12, 10, 10, 10);
  auto* heading = Text(u"可见通道"_s);
  heading->setObjectName(u"waveChannelsHeading"_s);
  side_layout->addWidget(heading);
  s.channels = new QListWidget;
  s.channels->setObjectName(u"waveChannels"_s);
  s.channel_delegate = new ChannelDelegate(s.channels);
  s.channels->setItemDelegate(s.channel_delegate);
  s.channels->setMinimumWidth(145);
  side_layout->addWidget(s.channels);
  splitter->addWidget(sidebar);
  s.plot = new WavePlot;
  splitter->addWidget(s.plot);
  splitter->setStretchFactor(1, 1);
  splitter->setHandleWidth(10);
  splitter->setSizes({202, 900});
  layout->addWidget(splitter, 1);
  // 勾选变化只增删通道，保留当前缩放窗口和游标；切换动作才会复位视图。
  connect(s.channels, &QListWidget::itemChanged, this, [this] { state_->refreshPlot(false); });
  connect(s.actions, &QComboBox::currentIndexChanged, this, [this] { state_->rebuildChannels(); });
  connect(s.reset_button, &QPushButton::clicked, s.plot, &WavePlot::resetView);
  connect(s.demo_button, &QPushButton::clicked, this, [this] { openDemo(); });
  connect(s.live_button, &QPushButton::clicked, this, [this] {
    const auto& control = state_->view == State::View::Live ? state_->stop_live : state_->start_live;
    if (control) { control(); }
  });
  connect(s.replay_button, &QPushButton::clicked, this, [this] { state_->returnToPlayback(); });
  s.live_timer = new QTimer(this);
  s.live_timer->setInterval(kLiveRepaintIntervalMs);
  connect(s.live_timer, &QTimer::timeout, this, [this] {
    if (state_->live_dirty && isVisible()) { state_->refreshLivePlot(); }
  });
  // 清除候选时保留基线仍有样点的已勾选通道。
  connect(s.clear, &QAction::triggered, this, [this] {
    state_->candidate.reset();
    state_->candidate_text->setFullText(u"尚未叠加"_s);
    state_->clear->setEnabled(false);
    state_->rebuildChannels(true);
  });
  s.updateControls();
  s.rebuildChannels();
  setAppearance(AppearanceTheme{});
}

WavePage::~WavePage() = default;

void WavePage::setAppearance(const AppearanceTheme& theme) {
  auto& s = *state_;
  const QColor background = theme.semanticBackground(QColor("#fff0ed"), theme.surface());
  const QColor ink = theme.semanticInk(QColor("#a12626"), background);
  s.error->setStyleSheet(u"color: %1; background: %2; padding: 8px;"_s.arg(ink.name(), background.name()));
  s.channel_delegate->setAppearance(theme);
  s.channels->viewport()->update();
  s.plot->setAppearance(theme);
}

void WavePage::setLiveControls(std::function<void()> start, std::function<void()> stop) {
  state_->start_live = std::move(start);
  state_->stop_live = std::move(stop);
}

void WavePage::setLiveAvailable(bool available) {
  state_->live_available = available;
  state_->updateControls();
}

void WavePage::beginLive(double tick_hz, unsigned decimation) {
  auto& s = *state_;
  const bool from_playback = s.view == State::View::Playback;
  if (from_playback) { s.playback_checks = s.checkedChannels(); }
  s.view = State::View::Live;
  s.live_tick_hz = tick_hz;
  s.live_decimation = decimation;
  s.last_live_tick.reset();
  s.elapsed_live_ticks = 0;
  s.missing_live_samples = 0;
  s.live_samples.clear();
  s.error->hide();
  s.updateControls();
  s.rebuildChannels(!from_playback);
  s.live_timer->start();
}

void WavePage::appendLiveSample(const QJsonObject& row) {
  auto& s = *state_;
  if (s.view != State::View::Live) { return; }
  const auto tick = static_cast<quint32>(row.value(u"tick").toDouble());
  const auto cycle = static_cast<quint32>(row.value(u"cycle").toDouble());
  bool gap = false;
  if (s.last_live_tick) {
    // 用无符号差值展开板上 32 位计数器的回绕，不用串口到达时刻推测时间轴。
    s.elapsed_live_ticks += tick - *s.last_live_tick;
    const quint32 cycles = cycle - s.last_live_cycle;
    gap = cycles != s.live_decimation;
    if (cycles > s.live_decimation) { s.missing_live_samples += (cycles - 1) / s.live_decimation; }
  }
  s.last_live_tick = tick;
  s.last_live_cycle = cycle;
  State::LiveSample sample{static_cast<double>(s.elapsed_live_ticks) / s.live_tick_hz, {}, gap};
  sample.values.reserve(wave::signalsInfo().size());
  for (const auto& signal : wave::signalsInfo()) {
    const auto value = row.value(signal.name);
    sample.values.append(value.isBool() ? (value.toBool() ? 1.0 : 0.0)
                                        : value.toDouble(std::numeric_limits<double>::quiet_NaN()));
  }
  const double cutoff = sample.time - kLiveWindowSeconds;
  s.live_samples.push_back(std::move(sample));
  while (s.live_samples.size() > kMaxLiveSamples || s.live_samples.front().time < cutoff) {
    s.live_samples.pop_front();
  }
  s.live_dirty = true;
}

void WavePage::endLive(const QString& reason) {
  auto& s = *state_;
  if (s.view == State::View::Live) {
    s.view = State::View::Stopped;
    s.live_timer->stop();
    s.updateControls();
    s.refreshLivePlot();
  }
  if (!reason.isEmpty()) {
    s.error->setText(reason);
    s.error->show();
  }
}

bool WavePage::openBaseline(const QString& path) { return state_->open(path, false); }
bool WavePage::openCandidate(const QString& path) { return state_->open(path, true); }

bool WavePage::openDemo() {
  QString problem;
  // 两份资源必须同时可读，任一失败都不进入演示状态，避免留下半套对照。
  auto baseline = wave::load(u":/wave-demo.csv"_s, problem);
  auto candidate = baseline ? wave::load(u":/wave-demo-candidate.csv"_s, problem) : std::nullopt;
  if (!baseline || !candidate) {
    state_->error->setText(u"演示加载失败 · %1"_s.arg(problem));
    state_->error->show();
    return false;
  }
  state_->applyRun(std::move(*baseline), false);
  state_->applyRun(std::move(*candidate), true);
  const int index = state_->actions->findData(u"iq_positive/1"_s);
  state_->actions->setCurrentIndex(index >= 0 ? index : 0);
  return true;
}
