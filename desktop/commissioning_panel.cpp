/** @file commissioning_panel.cpp
 *  @brief 显示、推进及复核设备调试任务。
 */

#include "commissioning_panel.hpp"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QStringList>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

using namespace Qt::StringLiterals;

namespace {
using commissioning::Step;

struct Task {
  Step step;
  const char16_t* title;
  const char16_t* instruction;
  const char16_t* action;
};

constexpr std::array<Task, 5> kTasks{{
    {Step::Identify, u"识别板卡",
     u"使用已完成板级验收的驱动板。填写调试记录名称并选择证据目录后，重新读取板"
     u"卡 UID、固件和轴状态。",
     u"识别板卡"},
    {Step::Backup, u"备份配置",
     u"从当前板卡读出 RAM 配置，并将备份写到本次证据目录。", u"创建备份"},
    {Step::Parameters, u"读回参数",
     u"核对母线供电、限流、极对数和测阻参数。若需调整，按校准说明通过 CLI "
     u"设置后重新连接并读取。",
     u"读取板上参数"},
    {Step::Zero, u"校零",
     u"先核对实际输出已关闭，再确认三相电流均为零。任务通过后可查看固件读回的零"
     u"偏状态。",
     u"开始校零"},
    {Step::Resistance, u"测相电阻",
     u"本步会使能功率级。请核对已读参数与台架实测一致，确认转轴静止、台架限压限"
     u"流、独立断电手段可用，并确保只有本工作台控制该轴。",
     u"开始测阻"},
}};

constexpr int kTaskCount = static_cast<int>(kTasks.size());

QLabel* Line(QWidget* parent, const QString& name = {}) {
  auto* label = new QLabel(parent);
  label->setObjectName(name);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  return label;
}

QString ValuesText(const QJsonObject& values) {
  struct Field {
    const char* key;
    const char16_t* label;
    const char16_t* unit;
  };
  constexpr Field fields[] = {
      {"bus_voltage_v", u"母线电压", u" V"},
      {"current_limit_a", u"电流上限", u" A"},
      {"trip_current_a", u"过流阈值", u" A"},
      {"pole_pairs", u"极对数", u""},
      {"calibration_voltage_v", u"校准电压", u" V"},
      {"calibration_current_a", u"校准电流上限", u" A"},
      {"calibration_resistance_target_a", u"测阻目标电流", u" A"},
      {"calibration_settle_s", u"稳定等待", u" s"},
      {"phase_resistance_ohm", u"实测相电阻", u" Ω"},
  };
  QStringList lines;
  for (const auto& field : fields) {
    const auto value = values.value(QString::fromLatin1(field.key));
    if (value.isDouble()) {
      lines.push_back(
          u"%1  %2%3"_s.arg(QString::fromUtf16(field.label),
                            QString::number(value.toDouble(), 'g', 8),
                            QString::fromUtf16(field.unit)));
    }
  }
  return lines.join(u"   ·   "_s);
}

bool On(const QJsonValue& value) {
  return value.isBool() ? value.toBool() : value.toDouble() != 0.0;
}
}  // namespace

CommissioningPanel::CommissioningPanel(QWidget* parent) : QFrame(parent) {
  setObjectName(u"card"_s);
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(16, 14, 16, 14);
  layout->setSpacing(10);
  auto* header = new QHBoxLayout;
  context_ = Line(this, u"muted"_s);
  header->addWidget(context_, 1);
  count_ = Line(this, u"muted"_s);
  header->addWidget(count_);
  reset_ = new QPushButton(u"重新开始"_s, this);
  reset_->setObjectName(u"commissioningReset"_s);
  header->addWidget(reset_);
  layout->addLayout(header);

  body_ = new QBoxLayout(QBoxLayout::LeftToRight);
  body_->setSpacing(16);
  layout->addLayout(body_);

  steps_ = new QListWidget(this);
  steps_->setObjectName(u"commissioningSteps"_s);
  steps_->setAccessibleName(u"调试步骤"_s);
  steps_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  steps_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  steps_->setMinimumWidth(174);
  steps_->setMaximumWidth(220);
  for (const auto& task : kTasks) {
    auto* item = new QListWidgetItem(QString::fromUtf16(task.title), steps_);
    item->setSizeHint(QSize(0, std::max(29, fontMetrics().height() + 10)));
  }
  steps_->setFixedHeight(kTaskCount * steps_->sizeHintForRow(0) +
                         2 * steps_->frameWidth());
  body_->addWidget(steps_, 0, Qt::AlignTop);

  auto* detail = new QVBoxLayout;
  detail->setSpacing(7);
  body_->addLayout(detail, 1);
  title_ = Line(this, u"fieldValue"_s);
  instruction_ = Line(this);
  progress_ = Line(this, u"commissioningProgress"_s);
  values_ = Line(this, u"commissioningValues"_s);
  values_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  detail->addWidget(title_);
  detail->addWidget(instruction_);
  detail->addWidget(progress_);
  detail->addWidget(values_);

  intake_ = new QWidget(this);
  auto* profile = new QFormLayout(intake_);
  profile->setContentsMargins(0, 0, 0, 0);
  profile->setRowWrapPolicy(QFormLayout::WrapLongRows);
  assembly_ = new QLineEdit(intake_);
  assembly_->setObjectName(u"commissioningAssembly"_s);
  assembly_->setPlaceholderText(u"例如「台架 A 换电机」"_s);
  profile->addRow(u"调试记录名称"_s, assembly_);
  auto* directory_row = new QHBoxLayout;
  directory_row->setContentsMargins(0, 0, 0, 0);
  directory_ = new QLineEdit(intake_);
  directory_->setObjectName(u"commissioningDirectory"_s);
  directory_->setPlaceholderText(u"选择现有目录"_s);
  auto* browse = new QPushButton(u"选择目录…"_s, intake_);
  browse->setObjectName(u"commissioningBrowse"_s);
  directory_row->addWidget(directory_, 1);
  directory_row->addWidget(browse);
  profile->addRow(u"证据目录"_s, directory_row);
  detail->addWidget(intake_);

  timing_ = new QWidget(this);
  auto* time_row = new QHBoxLayout(timing_);
  time_row->setContentsMargins(0, 0, 0, 0);
  auto* timeout_label = Line(timing_);
  timeout_label->setText(u"测阻等待上限"_s);
  timeout_ = new QDoubleSpinBox(timing_);
  timeout_->setObjectName(u"commissioningTimeout"_s);
  timeout_->setDecimals(1);
  timeout_->setRange(0.5, 1800);
  timeout_->setValue(20);
  timeout_->setSuffix(u" s"_s);
  timeout_label->setBuddy(timeout_);
  time_row->addWidget(timeout_label);
  time_row->addWidget(timeout_);
  time_row->addStretch();
  detail->addWidget(timing_);

  confirm_ = new QCheckBox(this);
  confirm_->setObjectName(u"commissioningConfirm"_s);
  detail->addWidget(confirm_);
  feedback_ = Line(this, u"commissioningFeedback"_s);
  auto feedback_font = feedback_->font();
  feedback_font.setBold(true);
  feedback_->setFont(feedback_font);
  feedback_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  detail->addWidget(feedback_);
  auto* actions = new QHBoxLayout;
  start_ = new QPushButton(this);
  start_->setObjectName(u"primary"_s);
  stop_ = new QPushButton(u"停止"_s, this);
  stop_->setObjectName(u"commissioningStop"_s);
  evidence_ = new QPushButton(u"打开记录目录"_s, this);
  evidence_->setObjectName(u"commissioningEvidence"_s);
  actions->addWidget(start_);
  actions->addWidget(stop_);
  actions->addWidget(evidence_);
  actions->addStretch();
  detail->addLayout(actions);
  detail->addStretch();

  connect(steps_, &QListWidget::currentRowChanged, this, [this] {
    confirm_->setChecked(false);
    refresh();
  });
  const auto context_edited = [this] {
    if (completed_ > 0 && !working() && !output_unknown_) {
      resetRun(false);
    } else {
      refresh();
    }
  };
  connect(assembly_, &QLineEdit::textChanged, this, context_edited);
  connect(directory_, &QLineEdit::textChanged, this, context_edited);
  connect(confirm_, &QCheckBox::toggled, this, [this] { refresh(); });
  connect(browse, &QPushButton::clicked, this, [this] {
    const auto path = QFileDialog::getExistingDirectory(
        this, u"选择调试证据目录"_s, directory_->text().trimmed());
    if (!path.isEmpty()) {
      directory_->setText(path);
    }
  });
  connect(reset_, &QPushButton::clicked, this, [this] { resetRun(false); });
  connect(start_, &QPushButton::clicked, this, &CommissioningPanel::startStep);
  connect(stop_, &QPushButton::clicked, this, [this] {
    stopping_ = true;
    progress_->setText(u"正在停止，等待板卡状态确认。"_s);
    refresh();
    emit cancelRequested();
  });
  connect(evidence_, &QPushButton::clicked, this, [this] {
    const auto& result = results_[std::max(0, steps_->currentRow())];
    if (result && !result->artifact.isEmpty()) {
      QDesktopServices::openUrl(
          QUrl::fromLocalFile(QFileInfo(result->artifact).absolutePath()));
    }
  });
  steps_->setCurrentRow(0);
  refresh();
}

void CommissioningPanel::resizeEvent(QResizeEvent* event) {
  QFrame::resizeEvent(event);
  const bool narrow = width() < 565;
  body_->setDirection(narrow ? QBoxLayout::TopToBottom
                             : QBoxLayout::LeftToRight);
  steps_->setMaximumWidth(narrow ? QWIDGETSIZE_MAX : 220);
}

bool CommissioningPanel::working() const {
  return busy_ || pending_generation_.has_value();
}

void CommissioningPanel::setConnection(bool available, const QString& source,
                                       const QString& observedUid) {
  available_ = available;
  const bool switched = source_ != source ||
                        (!observedUid.isEmpty() && !observed_uid_.isEmpty() &&
                         observedUid != observed_uid_);
  if (switched || !observedUid.isEmpty()) {
    observed_uid_ = observedUid;
  }
  source_ = source;
  if (switched) {
    resetRun(true);
  } else {
    refresh();
  }
}

void CommissioningPanel::setBusy(bool busy) {
  busy_ = busy;
  refresh();
}

void CommissioningPanel::resetRun(bool clear_assembly) {
  ++generation_;
  completed_ = 0;
  board_uid_.clear();
  parameters_ = {};
  results_ = {};
  last_feedback_.clear();
  progress_->clear();
  if (clear_assembly) {
    const QSignalBlocker block(assembly_);
    assembly_->clear();
  }
  const QSignalBlocker block(steps_);
  steps_->setCurrentRow(0);
  confirm_->setChecked(false);
  refresh();
}

void CommissioningPanel::startStep() {
  if (!start_->isEnabled()) {
    return;
  }
  const bool recover = output_unknown_;
  const bool confirmed = confirm_->isChecked() && !recover;
  if (recover) {
    // 确认已独立断电后从识别开始，旧证据文件仍保存在用户选择的目录。
    resetRun(false);
  } else {
    const int row = steps_->currentRow();
    if (row < completed_ && kTasks[row].step == Step::Parameters) {
      // 参数改变后，下游的校零和测阻结果须重新核验。保留识别、备份及磁盘证据。
      completed_ = row;
      parameters_ = {};
      for (int i = row; i < kTaskCount; ++i) {
        results_[i].reset();
      }
      last_feedback_.clear();
    }
  }
  commissioning::Request request;
  request.step = kTasks[completed_].step;
  request.board_uid =
      request.step == Step::Identify ? observed_uid_ : board_uid_;
  request.assembly = assembly_->text().trimmed();
  request.directory = directory_->text().trimmed();
  request.parameters = parameters_;
  request.timeout_s = timeout_->value();
  request.confirmed = confirmed;
  pending_generation_ = generation_;
  stopping_ = false;
  progress_->setText(u"正在执行当前任务…"_s);
  confirm_->setChecked(false);
  refresh();
  emit stepRequested(request);
}

void CommissioningPanel::setResult(const commissioning::Request& request,
                                   const commissioning::Result& result) {
  const bool current = pending_generation_ == generation_ &&
                       completed_ < kTaskCount &&
                       request.step == kTasks[completed_].step;
  pending_generation_.reset();
  progress_->clear();
  stopping_ = false;
  output_unknown_ = output_unknown_ || result.output_unknown;
  if (!current) {
    refresh();
    return;
  }

  results_[completed_] = result;
  if (result.success && !result.output_unknown) {
    if (request.step == Step::Identify) {
      board_uid_ = result.board_uid;
      observed_uid_ = result.board_uid;
      output_unknown_ = false;
    } else if (request.step == Step::Parameters) {
      parameters_ = result.parameters;
    }
    last_feedback_ = result.message;
    ++completed_;
    const int next = std::min(completed_, kTaskCount - 1);
    steps_->item(next)->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    steps_->setCurrentRow(next);
  }
  refresh();
}

void CommissioningPanel::updateProgress(const QJsonObject& status) {
  if (!working() || stopping_) {
    return;
  }
  const auto state = status.value(u"state"_s).toString();
  if (state == u"calibration"_s && status.value(u"cal_progress"_s).isDouble()) {
    const int percent =
        qRound(100.0 * std::clamp(status.value(u"cal_progress"_s).toDouble(),
                                  0.0, 1.0));
    progress_->setText(u"测阻进度 %1%"_s.arg(percent));
  } else if (On(status.value(u"zero_active"_s))) {
    progress_->setText(u"正在采集零偏样点…"_s);
  }
}

void CommissioningPanel::refresh() {
  const bool active = working();
  const auto row = std::max(steps_->currentRow(), 0);
  const auto& task = kTasks[row];
  const bool current = row == completed_;
  const bool reread = row < completed_ && task.step == Step::Parameters;
  const bool simulated = source_.startsWith(u"simulation-"_s);
  count_->setText(u"已完成 %1 / %2"_s.arg(completed_).arg(kTaskCount));
  QString context = simulated ? u"模拟练习 · 结果为模拟记录"_s : u"实板调试"_s;
  if (!board_uid_.isEmpty()) {
    context +=
        u" · 板卡 UID %1 · %2"_s.arg(board_uid_, assembly_->text().trimmed());
  }
  context_->setText(context);
  for (int i = 0; i < kTaskCount; ++i) {
    const QString status = i < completed_    ? u"已通过"_s
                           : i != completed_ ? u"待完成"_s
                           : active          ? u"进行中"_s
                           : results_[i]     ? u"待重试"_s
                                             : u"下一步"_s;
    steps_->item(i)->setText(
        u"%1 · %2"_s.arg(QString::fromUtf16(kTasks[i].title), status));
    steps_->item(i)->setFlags(i <= completed_
                                  ? Qt::ItemIsEnabled | Qt::ItemIsSelectable
                                  : Qt::NoItemFlags);
  }
  steps_->setEnabled(!active && !output_unknown_);
  reset_->setEnabled(!active && !output_unknown_ &&
                     (completed_ != 0 || results_[0].has_value()));
  title_->setText(output_unknown_ ? u"确认功率级关断"_s
                                  : QString::fromUtf16(task.title));
  instruction_->setText(output_unknown_
                            ? u"独立断电后连接实板，从识别重新开始。"_s
                            : QString::fromUtf16(task.instruction));
  intake_->setVisible(row == 0 || output_unknown_);
  intake_->setEnabled(!active && (completed_ == 0 || output_unknown_));
  const bool powered_confirmation =
      current && (task.step == Step::Zero || task.step == Step::Resistance);
  timing_->setVisible(current && task.step == Step::Resistance &&
                      !output_unknown_);
  timing_->setEnabled(!active);
  confirm_->setVisible(output_unknown_ || powered_confirmation);
  confirm_->setEnabled(!active &&
                       (output_unknown_ ? source_ == u"serial"_s : available_));
  confirm_->setText(output_unknown_           ? u"我已使用台架的独立断电手段"_s
                    : task.step == Step::Zero ? u"我已确认三相实际电流为零"_s
                                              : u"我已核对本次带电测阻条件"_s);

  const auto& record = results_[row];
  const auto values = record                          ? record->parameters
                      : task.step == Step::Resistance ? parameters_
                                                      : QJsonObject{};
  values_->setText(ValuesText(values));
  values_->setVisible(!values_->text().isEmpty());
  feedback_->setText(
      output_unknown_
          ? u"无法确认功率级已关断。请立即使用台架的独立断电手段。"_s +
                (record && !record->message.isEmpty() ? u'\n' + record->message
                                                      : QString{})
      : active      ? QString{}
      : !available_ ? u"请连接板卡、停止实时示波，并等待诊断查询完成。"_s
      : record      ? record->message
                    : last_feedback_);
  feedback_->setVisible(!feedback_->text().isEmpty());
  progress_->setVisible(active && !progress_->text().isEmpty());
  start_->setText(output_unknown_ ? u"重新识别板卡"_s
                  : reread        ? u"重新读回参数"_s
                                  : QString::fromUtf16(task.action));
  start_->setVisible(!active && (output_unknown_ || current || reread));
  const bool inputs_ready = !assembly_->text().trimmed().isEmpty() &&
                            !directory_->text().trimmed().isEmpty();
  start_->setEnabled(!active && available_ && inputs_ready &&
                     (output_unknown_
                          ? source_ == u"serial"_s && confirm_->isChecked()
                          : reread || (current && (!powered_confirmation ||
                                                   confirm_->isChecked()))));
  stop_->setVisible(active);
  stop_->setEnabled(!stopping_);
  evidence_->setVisible(!active && record && !record->artifact.isEmpty());
  evidence_->setToolTip(record ? record->artifact : QString{});
}
