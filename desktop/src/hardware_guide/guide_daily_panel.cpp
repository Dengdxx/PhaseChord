/** @file guide_daily_panel.cpp
 *  @brief 使用任务目录、设备读回和会话准入呈现单项试验与补证入口。
 */
#include "hardware_guide/guide_daily_panel.hpp"

#include <QBoxLayout>
#include <QButtonGroup>
#include <QCheckBox>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QStyle>
#include <QTabBar>
#include <cmath>

#include "hardware_guide/guide_workflow.hpp"
#include "hardware_guide/hardware_guide_page.hpp"
#include "shell/proportional_ui.hpp"

using namespace Qt::StringLiterals;

namespace {
enum class Step {
  Positive,
  Negative,
  Hold,
  Forward,
  Reverse,
  Result,
  Save,
  Verify
};

QString TaskId(Step s) {
  switch (s) {
    case Step::Positive:
    case Step::Negative:
      return u"current.step"_s;
    case Step::Hold:
      return u"position.hold"_s;
    case Step::Forward:
    case Step::Reverse:
      return u"position.small-move"_s;
    default:
      return u"config.save"_s;
  }
}
QString MeasurementId(Step s) {
  if (s == Step::Positive) return u"positive"_s;
  if (s == Step::Negative) return u"negative"_s;
  return u"result"_s;
}
QString StepName(Step s) {
  switch (s) {
    case Step::Positive:
      return u"正向小电流"_s;
    case Step::Negative:
      return u"负向小电流"_s;
    case Step::Hold:
      return u"当前位置保持"_s;
    case Step::Forward:
      return u"正向小位移"_s;
    case Step::Reverse:
      return u"反向小位移"_s;
    case Step::Result:
      return u"本轮结果"_s;
    case Step::Save:
      return u"保存配置"_s;
    case Step::Verify:
      return u"重启复验"_s;
  }
  return {};
}

QLabel* Label(const QString& text = {}, const QString& name = {}) {
  auto* label = new QLabel(text);
  label->setObjectName(name);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  return label;
}
QPushButton* Button(const QString& text, const QString& name) {
  auto* button = new QPushButton(text);
  button->setObjectName(name);
  return button;
}
QFrame* Card(const QString& name) {
  auto* card = new QFrame;
  card->setObjectName(name);
  return card;
}
void Mark(QWidget* widget, const char* key, bool on) {
  widget->setProperty(key, on);
  widget->style()->unpolish(widget);
  widget->style()->polish(widget);
  widget->update();
}
class GoalGlyph : public QLabel {
 public:
  explicit GoalGlyph(bool position) : position_(position) {
    setObjectName(u"dailyGoalGlyph"_s);
    setFixedSize(26, 26);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter paint(this);
    paint.setRenderHint(QPainter::Antialiasing);
    paint.setPen(QPen(palette().color(QPalette::WindowText), 1.7, Qt::SolidLine,
                      Qt::RoundCap, Qt::RoundJoin));
    QPainterPath path;
    if (position_) {
      path.moveTo(3, 13);
      path.lineTo(23, 13);
      path.moveTo(7, 9);
      path.lineTo(3, 13);
      path.lineTo(7, 17);
      path.moveTo(19, 9);
      path.lineTo(23, 13);
      path.lineTo(19, 17);
    } else {
      path.moveTo(2, 14);
      path.lineTo(7, 14);
      path.lineTo(10, 5);
      path.lineTo(14, 21);
      path.lineTo(17, 11);
      path.lineTo(23, 11);
    }
    paint.drawPath(path);
  }

 private:
  bool position_;
};
class BenchBoard : public QWidget {
 public:
  BenchBoard() : image_(u":/hardware-guide/assets/pcb-front.png"_s) {
    setAccessibleName(u"PhaseChord PCB 正面工程图"_s);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMinimumHeight(100);
  }
  QSize sizeHint() const override { return {220, 200}; }

 protected:
  void paintEvent(QPaintEvent*) override {
    if (image_.isNull()) return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF bounds = QRectF(rect()).adjusted(.5, .5, -.5, -.5);
    QPainterPath clip;
    clip.addRoundedRect(bounds, 7, 7);
    painter.setClipPath(clip);
    const bool light = palette().color(QPalette::Window).lightness() > 128;
    painter.fillPath(
        clip, light ? QColor(239, 240, 231) : palette().color(QPalette::Base));
    painter.setPen(
        QPen(light ? QColor(211, 215, 200) : palette().color(QPalette::Mid),
             1.5, Qt::SolidLine, Qt::RoundCap));
    for (int y = 6; y < height(); y += 11)
      for (int x = 6; x < width(); x += 11) painter.drawPoint(x, y);
    const auto size = image_.size().scaled(
        contentsRect().adjusted(11, 11, -11, -11).size(), Qt::KeepAspectRatio);
    QRect target(QPoint{}, size);
    target.moveCenter(contentsRect().center());
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawPixmap(target, image_, image_.rect());
    painter.setPen(light ? QColor(224, 223, 212)
                         : palette().color(QPalette::Mid));
    painter.drawPath(clip);
  }

 private:
  QPixmap image_;
};
struct Issue {
  QString text;
  QString task;
  bool openSession = false;
  bool operator==(const Issue& other) const {
    return text == other.text && task == other.task &&
           openSession == other.openSession;
  }
};
}  // namespace

struct GuideDailyPanel::Ui {
  GuideDailyPanel* const page;
  const guide::Catalog& catalog;
  const guide::Session* session = nullptr;
  bool connected = false;
  bool simulation = false;
  bool busy = false;
  bool unknown = false;
  bool positionGoal = false;
  bool localPreparation = false;
  Step step = Step::Positive;
  QString preparedTask;
  QJsonObject device;
  QJsonObject sessionContext;
  guide::Evaluation evaluation;
  QString saveAttempt;
  QString verificationError;
  QList<Issue> issues;

  QBoxLayout* columns;
  QBoxLayout* goals;
  QTabBar* steps;
  QHBoxLayout* stepRail;
  QList<QPushButton*> chips;
  QWidget* hero;
  QLabel* caption;
  QLabel* value;
  QWidget* toolsRow;
  QWidget* setupRows;
  QLabel* wiring;
  QLabel* support;
  QLabel* stageText;
  QLabel* title;
  QLabel* fixture;
  QLabel* fixtureLimits;
  QLabel* evidence;
  QPushButton* correct;
  QPushButton* more;
  QWidget* others;
  QVBoxLayout* otherRows;
  QWidget* parameters;
  QPushButton* advanced;
  struct Field {
    QString key;
    QLabel* label;
    QLineEdit* input;
  };
  QList<Field> fields;
  QCheckBox* manual;
  QCheckBox* confirm;
  QPushButton* prepare;
  QPushButton* execute;
  QPushButton* cancel;
  QLabel* optionHint;
  QLabel* feedback;
  QPushButton* detail;
  QWidget* archive;
  QPushButton* sessionHint;

  Ui(GuideDailyPanel* parent, const guide::Catalog& tasks)
      : page(parent), catalog(tasks) {
    auto* root = new QVBoxLayout(page);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);
    root->addWidget(Label(u"本次目标"_s, u"dailyGoalLegend"_s));
    goals = new QHBoxLayout;
    goals->setContentsMargins(0, 0, 0, 6);
    goals->setSpacing(10);
    auto* group = new QButtonGroup(page);
    for (const bool position : {false, true}) {
      const auto name = position ? u"验证位置"_s : u"验证小电流"_s;
      auto* button =
          Button({}, position ? u"dailyGoalPosition"_s : u"dailyGoalCurrent"_s);
      button->setProperty("dailyGoal", true);
      button->setAccessibleName(name);
      button->setCheckable(true);
      button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
      button->setFixedHeight(66);
      auto* row = new QHBoxLayout(button);
      row->setContentsMargins(18, 6, 16, 6);
      row->setSpacing(15);
      auto* glyph = new GoalGlyph(position);
      row->addWidget(glyph);
      auto* copy = new QVBoxLayout;
      copy->setSpacing(1);
      auto* heading = Label(name, u"dailyGoalTitle"_s);
      auto* hint = Label(position ? u"保持与双向小位移"_s : u"正向、负向阶跃"_s,
                         u"dailyGoalHint"_s);
      copy->addWidget(heading);
      copy->addWidget(hint);
      row->addLayout(copy);
      row->addStretch();
      auto* radio = Label({}, u"dailyGoalRadio"_s);
      radio->setFixedSize(14, 14);
      row->addWidget(radio);
      const QList<QLabel*> parts{glyph, heading, hint, radio};
      for (auto* part : parts)
        part->setAttribute(Qt::WA_TransparentForMouseEvents);
      QObject::connect(button, &QPushButton::toggled, page, [parts](bool on) {
        for (auto* part : parts) Mark(part, "selected", on);
      });
      group->addButton(button, int(position));
      goals->addWidget(button, 1);
      for (auto* part : parts) Mark(part, "selected", !position);
      button->setChecked(!position);
    }
    root->addLayout(goals);
    auto* body = Card(u"dailyBody"_s);
    root->addWidget(body, 1);
    columns = new QBoxLayout(QBoxLayout::LeftToRight, body);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(0);
    auto* mainCard = Card(u"dailyStage"_s);
    auto* left = new QVBoxLayout(mainCard);
    left->setContentsMargins(0, 0, 0, 0);
    left->setSpacing(0);
    auto* rail = Card(u"dailyRail"_s);
    rail->setMinimumHeight(55);
    stepRail = new QHBoxLayout(rail);
    stepRail->setContentsMargins(24, 7, 12, 7);
    stepRail->setSpacing(9);
    stepRail->addWidget(Label(u"本轮步骤"_s, u"dailyRailTitle"_s));
    left->addWidget(rail);
    steps = new QTabBar(page);
    steps->setObjectName(u"dailySteps"_s);
    steps->hide();
    auto* main = new QVBoxLayout;
    left->addLayout(main, 1);
    main->setContentsMargins(27, 24, 27, 24);
    main->setSpacing(6);
    title = Label({}, u"dailyStageTitle"_s);
    main->addWidget(title);
    stageText = Label({}, u"dailyStageText"_s);
    main->addWidget(stageText);
    evidence = Label({}, u"dailyEvidence"_s);
    main->addWidget(evidence);
    archive = new QWidget;
    auto* archiveRow = new QHBoxLayout(archive);
    archiveRow->setContentsMargins(0, 0, 0, 0);
    for (Step choice : {Step::Save, Step::Verify}) {
      auto* open = Button(
          choice == Step::Save ? u"按需保存配置"_s : u"保存后重启复验"_s,
          choice == Step::Save ? u"dailyOpenSave"_s : u"dailyOpenVerify"_s);
      archiveRow->addWidget(open);
      QObject::connect(open, &QPushButton::clicked, page,
                       [this, choice] { select(choice); });
    }
    archiveRow->addStretch();
    main->addWidget(archive);

    auto* fixes = new QHBoxLayout;
    correct = Button({}, u"dailyResolve"_s);
    correct->setProperty("guidePrimary", true);
    more = Button({}, u"dailyOtherBlockers"_s);
    more->setCheckable(true);
    fixes->addWidget(correct);
    fixes->addWidget(more);
    fixes->addStretch();
    main->addLayout(fixes);
    others = new QWidget;
    otherRows = new QVBoxLayout(others);
    otherRows->setContentsMargins(0, 0, 0, 0);
    main->addWidget(others);

    main->addStretch(1);
    hero = new QWidget;
    auto* reading = new QVBoxLayout(hero);
    reading->setContentsMargins(0, 0, 0, 0);
    reading->setSpacing(2);
    caption = Label({}, u"dailyFieldCaption"_s);
    value = Label({}, u"dailyTargetValue"_s);
    reading->addWidget(caption);
    reading->addWidget(value);
    auto* divider = Card(u"dailyDivider"_s);
    divider->setFixedHeight(1);
    reading->addWidget(divider);
    auto* stop = new QHBoxLayout;
    stop->addWidget(Label(u"动作结束"_s, u"dailyFieldCaption"_s));
    stop->addStretch();
    stop->addWidget(Label(u"读回空闲与 PWM 关断"_s, u"dailyRowValue"_s));
    reading->addLayout(stop);
    main->addWidget(hero);
    parameters = new QWidget;
    auto* parameterGrid = new QGridLayout(parameters);
    parameterGrid->setContentsMargins(0, 0, 0, 0);
    const auto add = [&](const QString& key, const QString& name,
                         const QString& value = {}) {
      auto* input = new QLineEdit(value, parameters);
      input->setObjectName(u"dailyOption-"_s + key);
      input->setPlaceholderText(u"按本次条件填写"_s);
      input->setAccessibleName(name);
      auto* label = Label(name);
      label->setParent(parameters);
      label->setBuddy(input);
      fields.append({key, label, input});
      QObject::connect(input, &QLineEdit::textChanged, page, [this] {
        confirm->setChecked(false);
        updateButtons();
      });
    };
    add(u"amps"_s, u"目标电流幅值（A）"_s);
    add(u"move_turns"_s, u"相对位移幅值（圈）"_s);
    add(u"hold_s"_s, u"保持时间（s）"_s, u"0.5"_s);
    add(u"timeout"_s, u"停机超时（s）"_s);
    add(u"trace_decimation"_s, u"录波分频"_s, u"16"_s);
    add(u"max_iq_error_a"_s, u"Iq 误差上限（A）"_s);
    add(u"max_id_a"_s, u"Id 峰值上限（A）"_s);
    add(u"max_position_error_turns"_s, u"位置误差上限（圈）"_s);
    main->addWidget(parameters);
    advanced = Button(u"高级参数 ▸"_s, u"dailyAdvanced"_s);
    advanced->setCheckable(true);
    main->addWidget(advanced, 0, Qt::AlignLeft);
    optionHint = Label({}, u"dailyOptionHint"_s);
    main->addWidget(optionHint);

    manual = new QCheckBox;
    manual->setObjectName(u"dailyManualConfirmation"_s);
    prepare = Button(u"只读核对本项"_s, u"dailyPrepare"_s);
    confirm = new QCheckBox;
    confirm->setObjectName(u"dailyExecutionConfirmation"_s);
    execute = Button({}, u"dailyExecute"_s);
    execute->setProperty("guidePrimary", true);
    cancel = Button(u"取消并收尾"_s, u"dailyCancel"_s);
    feedback = Label({}, u"dailyFeedback"_s);
    main->addWidget(feedback);
    feedback->hide();
    sessionHint = Button(u"创建会话后可记录"_s, u"dailySessionLink"_s);
    sessionHint->setFlat(true);
    sessionHint->setCursor(Qt::PointingHandCursor);
    QObject::connect(sessionHint, &QPushButton::clicked, page,
                     &GuideDailyPanel::sessionRequested);
    toolsRow = new QWidget;
    auto* tools = new QHBoxLayout(toolsRow);
    tools->setContentsMargins(0, 0, 0, 0);
    detail = Button(u"测项与证据"_s, u"dailyTaskDetail"_s);
    auto* wave = Button(u"查看波形"_s, u"dailyWave"_s);
    tools->addWidget(detail);
    tools->addWidget(wave);
    tools->addStretch();
    main->addWidget(toolsRow);
    main->addStretch(1);
    auto* rule = Card(u"dailyDivider"_s);
    rule->setFixedHeight(1);
    main->addWidget(rule);
    auto* actions = new QHBoxLayout;
    actions->setContentsMargins(0, 7, 0, 0);
    actions->addWidget(manual);
    actions->addWidget(confirm);
    actions->addStretch();
    actions->addWidget(sessionHint);
    actions->addWidget(prepare);
    actions->addWidget(execute);
    actions->addWidget(cancel);
    main->addLayout(actions);
    columns->addWidget(mainCard, 2);
    auto* right = Card(u"dailyEquipment"_s);
    auto* bench = new QVBoxLayout(right);
    bench->setContentsMargins(18, 16, 18, 12);
    bench->setSpacing(9);
    auto* benchHeading = new QHBoxLayout;
    benchHeading->setContentsMargins(0, 0, 0, 8);
    benchHeading->addWidget(Label(u"台架要求"_s, u"dailyRailTitle"_s));
    benchHeading->addStretch();
    benchHeading->addWidget(Label(u"PCB · 正面"_s, u"dailyBoardMeta"_s));
    bench->addLayout(benchHeading);
    bench->addWidget(new BenchBoard, 1);
    auto* captionRow = new QHBoxLayout;
    captionRow->addWidget(Label(u"PhaseChord"_s, u"dailyBoardName"_s));
    captionRow->addStretch();
    captionRow->addWidget(Label(u"STM32G431"_s, u"dailyBoardMeta"_s));
    bench->addLayout(captionRow);
    setupRows = new QWidget;
    auto* setup = new QVBoxLayout(setupRows);
    setup->setContentsMargins(0, 0, 0, 0);
    setup->setSpacing(6);
    for (int i = 0; i < 2; ++i) {
      auto* pair = new QHBoxLayout;
      pair->setContentsMargins(0, 3, 0, 3);
      pair->addWidget(
          Label(i == 0 ? u"接线"_s : u"夹具"_s, u"dailyFieldCaption"_s));
      pair->addStretch();
      auto* item = Label({}, u"dailyRowValue"_s);
      pair->addWidget(item);
      if (i == 0)
        wiring = item;
      else
        support = item;
      setup->addLayout(pair);
      auto* line = Card(u"dailyDivider"_s);
      line->setFixedHeight(1);
      setup->addWidget(line);
    }
    bench->addWidget(setupRows);
    fixture = Label({}, u"dailyStageText"_s);
    fixtureLimits = Label({}, u"muted"_s);
    bench->addWidget(fixture);
    bench->addWidget(fixtureLimits);
    columns->addWidget(right, 1);
    QObject::connect(
        advanced, &QPushButton::toggled, page, [this](bool expanded) {
          advanced->setText(expanded ? u"收起高级参数 ▾"_s : u"高级参数 ▸"_s);
          layoutFields();
          updateButtons();
        });

    QObject::connect(group, &QButtonGroup::idClicked, page, [this](int id) {
      if (positionGoal == bool(id)) return;
      positionGoal = bool(id);
      rebuildSteps(true);
    });
    QObject::connect(steps, &QTabBar::currentChanged, page, [this](int index) {
      if (index < 0) return;
      select(static_cast<Step>(steps->tabData(index).toInt()));
    });
    QObject::connect(steps, &QTabBar::tabBarClicked, page, [this](int index) {
      if (index >= 0 &&
          static_cast<Step>(steps->tabData(index).toInt()) == Step::Result &&
          (step == Step::Save || step == Step::Verify))
        select(Step::Result);
    });
    QObject::connect(manual, &QCheckBox::toggled, page, [this](bool checked) {
      if (!checked) {
        localPreparation = false;
        confirm->setChecked(false);
      }
      updateButtons();
    });
    QObject::connect(confirm, &QCheckBox::toggled, page,
                     [this] { updateButtons(); });
    QObject::connect(prepare, &QPushButton::clicked, page, [this] {
      localPreparation = true;
      confirm->setChecked(false);
      emit page->prepareRequested(TaskId(step), MeasurementId(step),
                                  manual->isChecked());
    });
    QObject::connect(execute, &QPushButton::clicked, page, [this] {
      const bool accepted = confirm->isChecked();
      confirm->setChecked(false);
      if (step == Step::Verify) {
        emit page->verifyRequested(saveAttempt, accepted);
      } else {
        QJsonObject options;
        const auto error = readOptions(options);
        if (!error.isEmpty()) {
          page->showMessage(error);
          return;
        }
        localPreparation = false;
        emit page->executeRequested(TaskId(step), MeasurementId(step), options,
                                    accepted);
      }
    });
    QObject::connect(more, &QPushButton::toggled, others, &QWidget::setVisible);
    QObject::connect(correct, &QPushButton::clicked, page, [this] {
      if (!issues.isEmpty())
        resolve(issues.first());
      else if (!session)
        emit page->sessionRequested();
    });
    QObject::connect(detail, &QPushButton::clicked, page, [this] {
      emit page->taskRequested(TaskId(step), MeasurementId(step));
    });
    QObject::connect(wave, &QPushButton::clicked, page,
                     &GuideDailyPanel::waveRequested);
    QObject::connect(cancel, &QPushButton::clicked, page,
                     &GuideDailyPanel::cancelRequested);
    rebuildSteps(true);
  }

  int stepGroup(Step s) const {
    if (s == Step::Positive || s == Step::Negative) return 0;
    if (s == Step::Hold || s == Step::Forward || s == Step::Reverse) return 1;
    return 2;
  }
  void drawRail(const QList<Step>& order) {
    while (stepRail->count() > 1) {
      auto* item = stepRail->takeAt(1);
      if (auto* widget = item->widget()) {
        widget->hide();
        widget->deleteLater();
      }
      delete item;
    }
    chips.clear();
    for (int section = 0; section < 3; ++section) {
      QList<int> nodes;
      for (int i = 0; i < order.size(); ++i)
        if (stepGroup(order[i]) == section) nodes.append(i);
      if (nodes.isEmpty()) continue;
      if (!chips.isEmpty()) {
        auto* link = Card(u"dailyDivider"_s);
        link->setFixedSize(20, 1);
        stepRail->addWidget(link);
      }
      const auto text = section == 0   ? u"正负小电流"_s
                        : section == 1 ? u"位置验证"_s
                                       : u"本轮结果"_s;
      auto* chip = Button({}, u"dailyStepChip"_s);
      chip->setAccessibleName(text);
      chip->setFlat(true);
      chip->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Expanding);
      chip->setProperty("section", section);
      auto* pair = new QHBoxLayout(chip);
      pair->setContentsMargins(2, 3, 3, 3);
      pair->setSpacing(7);
      auto* number =
          Label(QString::number(chips.size() + 1), u"dailyStepNumber"_s);
      number->setAlignment(Qt::AlignCenter);
      number->setFixedSize(22, 22);
      auto* name = Label(text, u"dailyStepLabel"_s);
      for (auto* label : {number, name}) {
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        pair->addWidget(label);
      }
      chip->setMinimumWidth(37 + name->fontMetrics().horizontalAdvance(text));
      if (nodes.size() > 1) {
        auto* menu = new QMenu(chip);
        for (const int i : nodes)
          menu->addAction(StepName(order[i]), page,
                          [this, i] { steps->setCurrentIndex(i); });
        chip->setMenu(menu);
      } else {
        const int i = nodes.first();
        QObject::connect(chip, &QPushButton::clicked, page, [this, i] {
          steps->setCurrentIndex(i);
          select(static_cast<Step>(steps->tabData(i).toInt()));
        });
      }
      chips.append(chip);
      stepRail->addWidget(chip);
    }
    stepRail->addStretch();
  }
  void rebuildSteps(bool first) {
    const bool includeCurrent =
        !positionGoal || !session ||
        session->evaluate(u"current.step"_s).state != guide::State::Pass;
    QList<Step> order;
    if (includeCurrent) order << Step::Positive << Step::Negative;
    if (positionGoal) order << Step::Hold << Step::Forward << Step::Reverse;
    order << Step::Result;
    const bool changed =
        steps->count() != order.size() ||
        static_cast<Step>(steps->tabData(0).toInt()) != order.first();
    if (!first && !changed) return;
    const QSignalBlocker block(steps);
    while (steps->count()) steps->removeTab(0);
    for (Step s : order) steps->setTabData(steps->addTab(StepName(s)), int(s));
    drawRail(order);
    const auto group =
        (step == Step::Save || step == Step::Verify) ? Step::Result : step;
    const int index = first ? 0 : std::max(0, int(order.indexOf(group)));
    steps->setCurrentIndex(index);
    select(order.at(index));
  }
  bool current() const {
    return step == Step::Positive || step == Step::Negative;
  }
  bool motion() const {
    return step == Step::Forward || step == Step::Reverse || step == Step::Hold;
  }
  bool fieldUsed(const QString& key) const {
    if (key == u"hold_s" || key == u"timeout") return current() || motion();
    if (key == u"max_position_error_turns") return motion();
    if (key == u"move_turns")
      return step == Step::Forward || step == Step::Reverse;
    return current();
  }
  void clearConfirmation() {
    localPreparation = false;
    manual->setChecked(false);
    confirm->setChecked(false);
  }
  void layoutFields() {
    auto* grid = static_cast<QGridLayout*>(parameters->layout());
    int index = 0;
    for (const auto& f : fields) {
      const bool optional = f.key == u"trace_decimation" ||
                            (f.key == u"hold_s" && step != Step::Hold);
      const bool used =
          fieldUsed(f.key) && (!optional || advanced->isChecked());
      grid->removeWidget(f.label);
      grid->removeWidget(f.input);
      f.label->setVisible(used);
      f.input->setVisible(used);
      if (used) {
        if (f.key == u"amps" || f.key == u"move_turns") {
          grid->addWidget(f.label, 0, 0);
          grid->addWidget(f.input, 0, 1, 1, 3);
          index = 2;
          continue;
        }
        const int col = (index % 2) * 2;
        grid->addWidget(f.label, index / 2, col);
        grid->addWidget(f.input, index / 2, col + 1);
        ++index;
      }
    }
  }
  void select(Step s) {
    step = s;
    for (auto* chip : chips) {
      const bool active = chip->property("section").toInt() == stepGroup(step);
      for (auto* label : chip->findChildren<QLabel*>())
        Mark(label, "active", active);
    }
    clearConfirmation();
    feedback->clear();
    feedback->hide();
    more->setChecked(false);
    advanced->setChecked(false);
    layoutFields();
    manual->setVisible(step != Step::Verify);
    prepare->setVisible(step != Step::Verify);
    manual->setText(step == Step::Save ? u"已核对独立保存批准、关桥与完整快照"_s
                    : current()
                        ? u"锁轴夹具已固定，限流和独立断电手段已核对。"_s
                        : u"已核对可用行程、机械参考、限位与独立断电手段"_s);
    manual->setToolTip(
        u"逐项核对本次接线、装配、仪器与探头、夹具及独立断电手段。"_s);
    confirm->setText(step == Step::Verify
                         ? u"已人工重启并重新连接本板"_s
                         : u"仅确认本次“%1”"_s.arg(StepName(step)));
    refresh();
  }

  QString readOptions(QJsonObject& options) const {
    for (const auto& f : fields) {
      if (!fieldUsed(f.key)) continue;
      bool ok = false;
      const auto text = f.input->text().trimmed();
      double value = text.toDouble(&ok);
      if (text.isEmpty() && (f.key == u"amps" || f.key == u"move_turns") &&
          simulation && session && session->context().simulation) {
        value = f.key == u"amps" ? .1 : .02;
        ok = true;
      }
      if (!ok || !std::isfinite(value) || value <= 0)
        return u"请填写有效的“%1”。"_s.arg(f.label->text());
      if (f.key == u"hold_s" &&
          (value < (current() ? .2 : .5) || value > (current() ? 5 : 20)))
        return current() ? u"保持时间须在 0.2–5 s 内。"_s
                         : u"保持时间须在 0.5–20 s 内。"_s;
      if (f.key == u"timeout" && (value < .1 || value > 30))
        return u"停机超时须在 0.1–30 s 内。"_s;
      if (f.key == u"trace_decimation" &&
          (std::floor(value) != value || value > 500))
        return u"录波分频须为 1–500 的整数。"_s;
      if (f.key == u"amps") {
        const auto params = device[u"parameters"_s].toObject();
        const auto limit =
            params.value(u"current_limit_a"_s)
                .toDouble(session ? session->context()
                                        .parameters[u"current_limit_a"_s]
                                        .toDouble()
                                  : 0);
        if (limit <= 0 || value > limit || value > 100)
          return u"电流幅值须在本次读回的电流上限内（%1 A）。"_s.arg(limit);
      }
      if (f.key == u"move_turns" && value > 1000)
        return u"相对位移幅值不能超过 1000 圈。"_s;
      if ((step == Step::Negative && f.key == u"amps") ||
          (step == Step::Reverse && f.key == u"move_turns"))
        value = -value;
      const QString key =
          f.key == u"timeout"
              ? (current() ? u"timeout_s"_s : u"stop_timeout_s"_s)
              : f.key;
      options.insert(key, value);
    }
    return {};
  }

  const guide::Attempt* latest() const {
    if (!session) return nullptr;
    for (auto it = session->attempts().crbegin();
         it != session->attempts().crend(); ++it)
      if (it->task_id == TaskId(step) &&
          it->measurement_id == MeasurementId(step))
        return &*it;
    return nullptr;
  }

  QJsonObject modeReadiness() const {
    const auto replies = device[u"readiness"_s].toObject();
    const auto mode = current() ? u"current"_s : u"position"_s;
    return replies.contains(mode) ? replies[mode].toObject() : replies;
  }

  QList<Issue> blockers() const {
    if (unknown || (session && session->outputUnknown()))
      return {
          {u"输出状态未知。先独立断电，再通过设备状态完成恢复。"_s, {}, false}};
    if (busy) return {{u"当前设备任务进行中，等待收尾。"_s, {}, false}};
    if (!connected) return {{u"请连接设备，再核对本次单项。"_s, {}, false}};
    if (session && session->context().simulation != simulation)
      return {{u"会话与连接的数据来源不匹配。"_s, {}, true}};
    if (step == Step::Verify && session) {
      if (!verificationError.isEmpty())
        return {{verificationError, TaskId(step), false}};
      return {};
    }
    QList<Issue> result;
    const auto ready = modeReadiness();
    if ((current() || motion()) && ready[u"ready"_s] == false) {
      const QString reason = ready[u"reason"_s].toString();
      const auto target = HardwareGuidePage::taskForReason(reason);
      const auto* next = catalog.task(target);
      result.append({next ? u"设备尚未就绪：%1（%2）"_s.arg(next->title, reason)
                          : u"设备尚未就绪：%1"_s.arg(reason),
                     target, false});
    }
    if (!session) return result;
    for (const auto& reason : evaluation.blockers) {
      // 本项的人工确认和只读准备已有实际控件；展开列表只列需另行处理的条件。
      if (reason.startsWith(u"人工准备待确认") ||
          reason.startsWith(u"设备准备待核对") ||
          reason.startsWith(u"缺当前身份、参数、健康/就绪及关桥读回"))
        continue;
      QString target;
      for (const auto& id : evaluation.next_steps) {
        if (catalog.task(id) && reason.contains(id)) {
          target = id;
          break;
        }
      }
      const bool needsSession =
          reason.contains(u"批准") || reason.contains(u"工况");
      result.append({reason, target, needsSession && target.isEmpty()});
    }
    return result;
  }

  void resolve(const Issue& issue) {
    if (!issue.task.isEmpty()) {
      emit page->taskRequested(issue.task, issue.task == TaskId(step)
                                               ? MeasurementId(step)
                                               : QString{});
    } else if (issue.openSession) {
      emit page->sessionRequested();
    }
  }
  QString actionLabel(const Issue& issue) const {
    if (const auto* task = catalog.task(issue.task)) return task->title;
    return issue.openSession ? u"会话 / 工况…"_s : QString{};
  }
  void refreshBlockers() {
    const auto next = step == Step::Result ? QList<Issue>{} : blockers();
    const auto* nextTask = catalog.task(
        !next.isEmpty() && !next.first().task.isEmpty() ? next.first().task
                                                        : TaskId(step));
    const bool showSetup = !next.isEmpty() && nextTask;
    fixture->setVisible(showSetup);
    fixtureLimits->setVisible(showSetup);
    if (showSetup) {
      fixture->setText(nextTask->bench[u"setup"_s].toString());
      fixtureLimits->setText(nextTask->bench[u"limitations"_s].toString());
    }
    setupRows->setVisible(!showSetup);
    const bool saving = step == Step::Save || step == Step::Verify;
    wiring->setText(saving ? u"主功率断开"_s : u"接好三相线"_s);
    support->setText(saving     ? u"可控逻辑电源"_s
                     : motion() ? u"解锁转轴，留足行程"_s
                                : u"锁住电机轴"_s);
    title->setText(next.isEmpty() ? StepName(step) : next.first().text);
    stageText->setText(!next.isEmpty() ? u"当前目标 · %1"_s.arg(StepName(step))
                       : step == Step::Result ? QString{}
                       : step == Step::Verify
                           ? u"人工重启并重连，核对保存前后的完整配置。"_s
                           : u"按当前台架条件单独确认本次动作。"_s);
    const auto label = next.isEmpty() ? QString{} : actionLabel(next.first());
    correct->setText(label);
    correct->setVisible(!label.isEmpty());
    if (issues == next) return;
    issues = next;
    more->setVisible(issues.size() > 1);
    more->setText(u"其余条件（%1）"_s.arg(std::max(0, int(issues.size()) - 1)));
    if (issues.size() <= 1) more->setChecked(false);
    others->setVisible(issues.size() > 1 && more->isChecked());
    while (auto* item = otherRows->takeAt(0)) {
      item->widget()->hide();
      item->widget()->deleteLater();
      delete item;
    }
    for (qsizetype i = 1; i < issues.size(); ++i) {
      const auto issue = issues[i];
      auto* row = new QWidget;
      auto* layout = new QHBoxLayout(row);
      layout->setContentsMargins(0, 0, 0, 0);
      layout->addWidget(Label(issue.text), 1);
      const auto action = actionLabel(issue);
      if (!action.isEmpty()) {
        auto* go = new QPushButton(action);
        layout->addWidget(go);
        QObject::connect(go, &QPushButton::clicked, page,
                         [this, issue] { resolve(issue); });
      }
      otherRows->addWidget(row);
    }
  }
  void refresh() {
    evaluation = {};
    verificationError.clear();
    saveAttempt.clear();
    if (session) {
      evaluation =
          session->evaluateMeasurement(TaskId(step), MeasurementId(step));
      if (step == Step::Verify) {
        if (session->context().simulation)
          verificationError = u"跨重启复验需要实板会话和新的实板连接。"_s;
        else if (const auto* a = latest()) {
          saveAttempt = a->id;
          guide::makeSaveVerificationRequest(*session, saveAttempt, true,
                                             &verificationError);
        } else
          verificationError = u"请先保存完整配置，再重启并读回。"_s;
      }
    }
    if (step == Step::Result) {
      QStringList lines;
      if (session) {
        for (Step item :
             {Step::Positive, Step::Negative, Step::Hold, Step::Forward}) {
          if (!positionGoal && (item == Step::Hold || item == Step::Forward))
            continue;
          const auto state =
              session->evaluateMeasurement(TaskId(item), MeasurementId(item))
                  .state;
          lines.append((item == Step::Forward ? u"小幅定位（共用测项）"_s
                                              : StepName(item)) +
                       u" · "_s + guide::stateName(state));
        }
      }
      evidence->setText(lines.isEmpty() ? u"尚无本会话试验记录。"_s
                                        : lines.join(u'\n'));
      evidence->show();
    } else if (const auto* a = latest()) {
      const auto status = !a->terminal                  ? u"未收尾"_s
                          : a->execution.output_unknown ? u"输出未知"_s
                          : a->execution.stop_confirmed ? u"已确认关桥"_s
                                                        : u"未确认关桥"_s;
      evidence->setText(u"最近执行：%1 · 测项判定：%2"_s.arg(
          status, guide::stateName(evaluation.state)));
      evidence->show();
    } else
      evidence->hide();
    refreshBlockers();
    updateButtons();
  }
  void updateButtons() {
    const bool available = session && connected && !busy && !unknown &&
                           !session->outputUnknown() &&
                           session->context().simulation == simulation;
    const bool prepared = available && localPreparation &&
                          manual->isChecked() && preparedTask == TaskId(step);
    QJsonObject options;
    const QString invalid = prepared ? readOptions(options) : QString{};
    optionHint->setText(invalid);
    optionHint->setVisible(!invalid.isEmpty());
    const bool permitted =
        step == Step::Verify
            ? available && !saveAttempt.isEmpty() && verificationError.isEmpty()
            : prepared && evaluation.action_permitted && invalid.isEmpty() &&
                  (!(current() || motion()) ||
                   modeReadiness()[u"ready"_s] != false);
    // 有独立硬前置时先显示其处理入口，保留当前连接的只读核对能力。
    const bool showAction =
        available && (issues.isEmpty() || evaluation.action_permitted) && !busy;
    const bool browse = !session && !busy && !unknown && issues.isEmpty();
    const bool canViewAction = showAction || browse;
    const bool isMotion = current() || motion();
    const bool preview = canViewAction && isMotion;
    hero->setVisible(preview);
    const bool editing = advanced->isChecked();
    parameters->setVisible(preview && editing);
    advanced->setVisible(preview && (session || !simulation));
    toolsRow->setVisible(editing);
    sessionHint->setVisible(!session && !unknown && !busy);
    archive->setVisible(step == Step::Result || step == Step::Save ||
                        step == Step::Verify);
    archive->setEnabled(!busy);
    detail->setVisible(step != Step::Result);
    if (preview) {
      const bool currentTarget = current();
      QString text;
      if (step == Step::Hold)
        text = u"当前位置"_s;
      else {
        QString key = currentTarget ? u"amps"_s : u"move_turns"_s;
        for (const auto& field : fields)
          if (field.key == key) text = field.input->text().trimmed();
        const bool suggestion = text.isEmpty() && simulation;
        if (suggestion) text = currentTarget ? u"0.10"_s : u"0.02"_s;
        if (text.isEmpty())
          text = u"—"_s;
        else
          text = (step == Step::Negative || step == Step::Reverse ? u"−"_s
                                                                  : u"+"_s) +
                 text;
        text += currentTarget ? u" A"_s : u" 圈"_s;
      }
      caption->setText((currentTarget ? u"电流目标"_s : u"位置目标"_s) +
                       (simulation ? u"（演练值）"_s : QString{}));
      value->setText(text);
    }
    const bool showExecution = step != Step::Result && canViewAction;
    const bool verifying = step == Step::Verify;
    manual->setVisible(showExecution && !verifying && !prepared);
    confirm->setVisible(showExecution && (verifying || prepared));
    execute->setVisible(showExecution && (!session || verifying || prepared));
    prepare->setVisible(showExecution && session && !verifying && !prepared);
    execute->setToolTip(!session ? u"执行前需创建或打开会话。"_s : QString{});
    manual->setEnabled(available);
    prepare->setEnabled(available && manual->isChecked());
    confirm->setEnabled(permitted);
    if (!permitted && confirm->isChecked()) {
      const QSignalBlocker block(confirm);
      confirm->setChecked(false);
    }
    execute->setText(step == Step::Verify ? u"重启后全量读回"_s
                     : step == Step::Save ? u"保存整份 RAM"_s
                                          : u"执行本次单项"_s);
    execute->setEnabled(permitted && confirm->isChecked());
    const auto* a = latest();
    cancel->setVisible(busy && a && !a->terminal && a->controlled && !unknown);
    parameters->setEnabled(!busy);
    if (step == Step::Positive || step == Step::Negative) {
      execute->setText(step == Step::Positive ? u"执行正向 Iq 阶跃"_s
                                              : u"执行负向 Iq 阶跃"_s);
    } else if (motion())
      execute->setText(u"执行"_s + StepName(step));
    for (auto* chip : chips) chip->setEnabled(!busy);
    for (int i = 0; i < goals->count(); ++i)
      if (auto* widget = goals->itemAt(i)->widget()) widget->setEnabled(!busy);
    steps->setEnabled(!busy);
    detail->setEnabled(!busy);
  }
};

GuideDailyPanel::GuideDailyPanel(const guide::Catalog& catalog, QWidget* parent)
    : QWidget(parent), ui_(std::make_unique<Ui>(this, catalog)) {
  setObjectName(u"guideDailyPanel"_s);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}
GuideDailyPanel::~GuideDailyPanel() = default;

void GuideDailyPanel::setState(const guide::Session* session,
                               bool connectionAvailable, bool simulation,
                               bool busy, bool unknown,
                               const QString& preparedTask,
                               const QJsonObject& readback) {
  const bool replaced = session != ui_->session;
  const auto context =
      session ? guide::contextJson(session->context()) : QJsonObject{};
  const bool acceptedPreparation = ui_->localPreparation &&
                                   ui_->preparedTask.isEmpty() &&
                                   preparedTask == TaskId(ui_->step);
  // 已发起的新准备可清除旧任务；忙状态保留本次人工核对。
  const bool invalidate =
      replaced || simulation != ui_->simulation || unknown ||
      (!connectionAvailable && !busy) ||
      (context != ui_->sessionContext && !acceptedPreparation) ||
      (!ui_->preparedTask.isEmpty() && preparedTask.isEmpty() &&
       !(ui_->localPreparation && busy));
  if (ui_->simulation && !simulation) {
    // 实板切换时不携带演练幅值和人工设定的判据。
    for (const auto& field : ui_->fields) {
      const QSignalBlocker block(field.input);
      if (field.key != u"hold_s" && field.key != u"trace_decimation")
        field.input->clear();
    }
  }
  ui_->session = session;
  ui_->connected = connectionAvailable;
  ui_->simulation = simulation;
  ui_->busy = busy;
  ui_->unknown = unknown;
  ui_->preparedTask = preparedTask;
  ui_->device = readback;
  ui_->sessionContext = context;
  if (invalidate) ui_->clearConfirmation();
  ui_->rebuildSteps(replaced);
  ui_->refresh();
}
void GuideDailyPanel::showMessage(const QString& message) {
  ui_->feedback->setText(message);
  ui_->feedback->setVisible(!message.isEmpty());
}
void GuideDailyPanel::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  if (ui_)
    ui_->columns->setDirection(width() / ProportionalUi::factorFor(this) < 720
                                   ? QBoxLayout::TopToBottom
                                   : QBoxLayout::LeftToRight);
}
