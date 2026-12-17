/** @file tone_page.cpp
 *  @brief 构建电机音频页，并按控制器状态更新反馈和播放进度。
 */

#include "tone/tone_page.hpp"

#include <QBoxLayout>
#include <QComboBox>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QStyle>
#include <algorithm>
#include <cmath>

#include "appearance/appearance.hpp"
#include "tone/tone_controller.hpp"

using namespace Qt::StringLiterals;

namespace {
int SelectedChannel(const ToneController::Snapshot& state, int preferred) {
  if (preferred >= 0) return preferred;
  for (int i = 0; i < static_cast<int>(state.channels.size()); ++i) {
    if (!state.channels[i].active && !state.channels[i].releasing) return i;
  }
  return 0;
}

struct Frequency {
  const char* note;
  int hz;
};

constexpr std::array<Frequency, 12> kFrequencies{{
    {"C5", 523},
    {"D5", 587},
    {"E5", 659},
    {"F5", 698},
    {"G5", 784},
    {"A5", 880},
    {"B5", 988},
    {"C6", 1047},
    {nullptr, 440},
    {nullptr, 1000},
    {nullptr, 2000},
    {nullptr, 4000},
}};

struct ChordPreset {
  const char16_t* name;
  std::array<int, 3> frequencies;
};

constexpr std::array<ChordPreset, 3> kChords{{
    {u"C 大三", {523, 659, 784}},
    {u"A 小三", {440, 523, 659}},
    {u"五度", {523, 784, 0}},
}};

struct MelodyPreset {
  const char16_t* id;
  const char16_t* name;
};

constexpr std::array<MelodyPreset, 3> kMelodies{{
    {u"startup", u"开机提示音"},
    {u"done", u"校准完成音"},
    {u"alert", u"状态提醒音"},
}};

class MelodyButton final : public QPushButton {
 public:
  QSize sizeHint() const override {
    const auto hint = QPushButton::sizeHint();
    return layout() ? hint.expandedTo(layout()->sizeHint()) : hint;
  }
  QSize minimumSizeHint() const override {
    const auto hint = QPushButton::minimumSizeHint();
    return layout() ? hint.expandedTo(layout()->minimumSize()) : hint;
  }
};

QLabel* Label(const QString& text = {}, const char* role = nullptr) {
  auto* label = new QLabel(text);
  label->setTextFormat(Qt::PlainText);
  if (role) label->setProperty("toneRole", QString::fromLatin1(role));
  return label;
}

QLabel* Message(const char* role = "muted") {
  auto* label = Label({}, role);
  label->setWordWrap(true);
  return label;
}

QFrame* Frame(const char* role) {
  auto* frame = new QFrame;
  frame->setProperty("toneRole", QString::fromLatin1(role));
  return frame;
}

QProgressBar* Meter(const char* role) {
  auto* bar = new QProgressBar;
  bar->setProperty("toneRole", QString::fromLatin1(role));
  bar->setTextVisible(false);
  bar->setRange(0, 100);
  bar->setFixedHeight(4);
  bar->setMinimumWidth(24);
  return bar;
}

QPushButton* Button(const QString& text, const QString& name = {}) {
  auto* button = new QPushButton(text);
  button->setObjectName(name);
  return button;
}

QBoxLayout* CompactRow(int spacing = 8) {
  auto* row = new QHBoxLayout;
  row->setSpacing(spacing);
  return row;
}

QVBoxLayout* PanelLayout(QWidget* panel) {
  auto* layout = new QVBoxLayout(panel);
  layout->setContentsMargins(14, 12, 14, 12);
  layout->setSpacing(8);
  return layout;
}

QWidget* NumberField(QLineEdit*& editor, const QString& value,
                     const QString& unit, const QString& accessible_name,
                     const QString& name) {
  auto* field = Frame("field");
  auto* layout = new QHBoxLayout(field);
  layout->setContentsMargins(5, 0, 7, 0);
  layout->setSpacing(3);
  editor = new QLineEdit(value);
  editor->setObjectName(name);
  editor->setAccessibleName(accessible_name);
  editor->setAlignment(Qt::AlignRight);
  layout->addWidget(editor);
  layout->addWidget(Label(unit, "muted"));
  return field;
}

void SetState(QWidget* widget, const char* name, const QVariant& value) {
  if (widget->property(name) == value) return;
  widget->setProperty(name, value);
  widget->style()->unpolish(widget);
  widget->style()->polish(widget);
  widget->update();
}

void SetText(QLabel* label, const QString& text) {
  if (label->text() != text) label->setText(text);
}

void SetRatio(QProgressBar* meter, double value, double limit) {
  const double ratio = limit > 0.0 ? value / limit : (value > 0.0 ? 2.0 : 0.0);
  meter->setValue(qRound(100 * std::clamp(ratio, 0.0, 1.0)));
  SetState(meter, "level",
           ratio > 1.0    ? u"over"_s
           : ratio >= 0.8 ? u"warn"_s
                          : u"ok"_s);
}

double Number(const QLineEdit* input) {
  bool ok = false;
  const double number = input->text().toDouble(&ok);
  return ok && std::isfinite(number) ? number : 0.0;
}

int Duration(const QLineEdit* input) {
  bool ok = false;
  const int duration = input->text().toInt(&ok);
  return ok ? duration : 0;
}

QString FieldText(const QLineEdit* input) {
  const auto text = input->text().trimmed();
  return text.isEmpty() ? u"?"_s : text;
}

QString NoteName(double hz) {
  for (const auto& preset : kFrequencies) {
    if (preset.note && std::abs(hz - preset.hz) <= 1.0)
      return QString::fromLatin1(preset.note) + u' ';
  }
  return {};
}

int SelectedAudioRateHz(const QComboBox* combo,
                        const ToneController::Snapshot& state) {
  const int raw = combo->currentData().toInt();
  if (raw > 0) return raw;
  return state.pwmHz >= 4000.0 ? static_cast<int>(std::llround(state.pwmHz))
                               : 20000;
}

QString AudioCodecLabel(AudioCodec codec) {
  if (codec == AUDIO_CODEC_PCM16) return u"PCM16"_s;
  if (codec == AUDIO_CODEC_PCM8) return u"PCM8"_s;
  return u"ADPCM"_s;
}

}  // namespace

TonePage::TonePage(ToneController* controller, QWidget* parent)
    : QWidget(parent), controller_(controller) {
  setObjectName(u"tonePage"_s);
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);

  auto* scroll = new QScrollArea;
  scroll->setObjectName(u"toneScroll"_s);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidgetResizable(true);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto* scroll_content = new QWidget;
  scroll_content->setObjectName(u"scrollContent"_s);
  auto* centering = new QHBoxLayout(scroll_content);
  centering->setContentsMargins(16, 12, 16, 14);

  content_ = new QWidget;
  content_->setMaximumWidth(1320);
  auto* content = new QVBoxLayout(content_);
  content->setContentsMargins(0, 0, 0, 0);
  content->setSpacing(10);
  content->addWidget(buildHeader());

  banner_ = Frame("banner");
  auto* banner_layout = new QHBoxLayout(banner_);
  banner_layout->setContentsMargins(10, 4, 8, 4);
  banner_message_ = Message();
  banner_layout->addWidget(banner_message_, 1);
  recover_ = Button(u"恢复核对"_s, u"toneRecover"_s);
  banner_layout->addWidget(recover_);
  connect(recover_, &QPushButton::clicked, this, &TonePage::recoveryRequested);
  content->addWidget(banner_);
  content->addWidget(buildBudgets());

  panels_ = new QHBoxLayout;
  panels_->setSpacing(12);
  panels_->addWidget(buildToneControls(), 62);
  panels_->addWidget(buildMelodies(), 38);
  content->addLayout(panels_);
  centering->addStretch();
  centering->addWidget(content_, 1, Qt::AlignTop);
  centering->addStretch();
  centering->setAlignment(content_, Qt::AlignHCenter | Qt::AlignTop);
  content_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  scroll->setWidget(scroll_content);
  layout->addWidget(scroll);

  connect(controller_, &ToneController::changed, this, [this] {
    if (isVisible()) refresh();
  });
  connect(channel_, &QComboBox::currentIndexChanged, this, &TonePage::refresh);
  for (auto* editor : {frequency_, amplitude_, duration_, melody_amplitude_,
                       audio_file_, audio_volts_, audio_min_hz_})
    connect(editor, &QLineEdit::textChanged, this, &TonePage::refresh);
  for (auto* box : {audio_rate_, audio_codec_, audio_axis_})
    connect(box, &QComboBox::currentIndexChanged, this, &TonePage::refresh);
  setAppearance(AppearanceTheme());
  refresh();
}

QWidget* TonePage::buildHeader() {
  auto* header = new QWidget;
  auto* row = new QHBoxLayout(header);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(8);
  row->addWidget(Label(u"电机音频"_s, "title"));
  capability_ = Label({}, "badge");
  readiness_ = Message();
  row->addWidget(capability_);
  row->addWidget(readiness_, 1);
  stop_ = Button(u"停止发声"_s, u"toneStop"_s);
  emergency_ = Button(u"急停"_s, u"toneEmergencyStop"_s);
  row->addWidget(stop_);
  row->addWidget(emergency_);
  connect(stop_, &QPushButton::clicked, controller_, &ToneController::stop);
  connect(emergency_, &QPushButton::clicked, this,
          &TonePage::emergencyStopRequested);
  return header;
}

QWidget* TonePage::buildBudgets() {
  auto* frame = Frame("panel");
  frame->setObjectName(u"toneBudgets"_s);
  frame->setAccessibleName(u"实时安全预算"_s);
  auto* row = new QHBoxLayout(frame);
  budget_layout_ = row;
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(0);
  const std::array<QString, 3> captions{u"允许频段"_s, u"总注入电压"_s,
                                        u"估算电流纹波"_s};
  for (std::size_t i = 0; i < budgets_.size(); ++i) {
    auto* cell = Frame(i == 0 ? "budgetFirst" : "budgetCell");
    auto* column = new QVBoxLayout(cell);
    column->setContentsMargins(12, 7, 12, 7);
    column->setSpacing(3);
    auto& budget = budgets_[i];
    auto* headings = CompactRow(4);
    headings->addWidget(Label(captions[i], "muted"));
    budget.context = Label({}, "muted");
    headings->addWidget(budget.context, 1, Qt::AlignRight);
    column->addLayout(headings);
    budget.value = Label({}, "budgetValue");
    column->addWidget(budget.value);
    if (i == 0) {
      budget.hint = Label({}, "muted");
      column->addWidget(budget.hint);
    } else {
      budget.meter = Meter("budgetMeter");
      column->addSpacing(3);
      column->addWidget(budget.meter);
      column->addStretch();
    }
    row->addWidget(cell, 1);
  }
  budgets_[1].context->setText(u"相压预算"_s);
  budgets_[2].context->setText(u"电流纹波预算"_s);
  return frame;
}

QWidget* TonePage::buildToneControls() {
  auto* panel = Frame("panel");
  auto* column = PanelLayout(panel);
  auto* heading = CompactRow();
  heading->addWidget(Label(u"即时发声与 4 通道合成"_s, "heading"));
  heading->addWidget(Label(u"音阶与和弦沿用幅值和时长"_s, "muted"), 1,
                     Qt::AlignRight);
  column->addLayout(heading);

  auto* controls = new QGridLayout;
  controls->setHorizontalSpacing(6);
  controls->setVerticalSpacing(3);
  channel_ = new QComboBox;
  channel_->setObjectName(u"toneChannel"_s);
  channel_->setAccessibleName(u"音频通道"_s);
  channel_->addItem(u"自动"_s, -1);
  for (int channel = 0; channel < 4; ++channel)
    channel_->addItem(u"CH %1"_s.arg(channel), channel);
  const std::array<QString, 4> captions{u"通道"_s, u"频率"_s, u"幅值"_s,
                                        u"时长"_s};
  const std::array<QWidget*, 4> fields{
      channel_,
      NumberField(frequency_, u"1000"_s, u"Hz"_s, u"音频频率"_s,
                  u"toneFrequency"_s),
      NumberField(amplitude_, u"0.30"_s, u"V"_s, u"音频幅值"_s,
                  u"toneAmplitude"_s),
      NumberField(duration_, u"500"_s, u"ms"_s, u"音频时长"_s,
                  u"toneDuration"_s),
  };
  for (int i = 0; i < static_cast<int>(fields.size()); ++i) {
    controls->addWidget(Label(captions[i], "muted"), 0, i);
    controls->addWidget(fields[i], 1, i);
    controls->setColumnStretch(i, i == 0 ? 0 : 1);
  }
  play_ = Button(u"播放单音"_s, u"tonePlay"_s);
  play_->setProperty("guidePrimary", true);
  controls->addWidget(play_, 1, 4);
  column->addLayout(controls);
  connect(play_, &QPushButton::clicked, this,
          [this] { playFrequency(Number(frequency_)); });

  auto* validation = CompactRow(5);
  validation_ = Message();
  validation_->setObjectName(u"toneValidation"_s);
  validation->addWidget(validation_, 1);
  preview_ = Label({}, "commandBadge");
  preview_->setMinimumWidth(165);
  preview_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  validation->addWidget(preview_, 1, Qt::AlignTop);
  column->addLayout(validation);

  keys_layout_ = new QGridLayout;
  keys_layout_->setSpacing(5);
  for (int i = 0; i < 8; ++i) keys_layout_->setColumnStretch(i, 1);
  presets_layout_ = new QHBoxLayout;
  presets_layout_->setSpacing(8);
  auto* presets = CompactRow(4);
  presets_layout_->addLayout(presets);
  presets->addWidget(Label(u"工程频点"_s, "muted"));
  for (std::size_t i = 0; i < kFrequencies.size(); ++i) {
    const auto& preset = kFrequencies[i];
    auto* button = Button(
        preset.note ? u"%1\n%2 Hz"_s.arg(QString::fromLatin1(preset.note))
                          .arg(preset.hz)
                    : u"%1 Hz"_s.arg(preset.hz),
        u"tonePreset%1"_s.arg(preset.hz));
    quick_[i] = button;
    button->setProperty("toneRole", preset.note ? u"key"_s : u"chip"_s);
    if (preset.note) {
      button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
      keys_layout_->addWidget(button, 0, static_cast<int>(i));
    } else {
      presets->addWidget(button);
    }
    connect(button, &QPushButton::clicked, this, [this, hz = preset.hz] {
      frequency_->setText(QString::number(hz));
      playFrequency(hz);
    });
  }
  presets->addStretch();
  auto* chord_row = CompactRow(4);
  presets_layout_->addLayout(chord_row);
  chord_row->addWidget(Label(u"多音和弦"_s, "muted"));
  for (std::size_t i = 0; i < kChords.size(); ++i) {
    auto* button =
        Button(QString::fromUtf16(kChords[i].name), u"toneChord%1"_s.arg(i));
    chords_[i] = button;
    button->setProperty("toneRole", u"chip"_s);
    chord_row->addWidget(button);
    connect(button, &QPushButton::clicked, this, [this, i] {
      QList<ToneController::Note> notes;
      const auto& frequencies = kChords[i].frequencies;
      for (int channel = 0; channel < static_cast<int>(frequencies.size());
           ++channel) {
        if (frequencies[channel] > 0)
          notes.append({channel, static_cast<double>(frequencies[channel]),
                        Number(amplitude_), Duration(duration_)});
      }
      controller_->playChord(notes);
    });
  }
  chord_row->addStretch();
  column->addLayout(keys_layout_);
  column->addLayout(presets_layout_);
  auto* divider = Frame("divider");
  divider->setFixedHeight(1);
  column->addWidget(divider);

  auto* monitor_heading = CompactRow();
  monitor_heading->addWidget(Label(u"4 通道状态"_s, "heading"));
  channel_count_ = Label({}, "muted");
  monitor_heading->addWidget(channel_count_, 1, Qt::AlignRight);
  column->addLayout(monitor_heading);
  auto* grid = new QGridLayout;
  grid->setSpacing(6);
  channels_layout_ = grid;
  for (int i = 0; i < static_cast<int>(channels_.size()); ++i) {
    auto& view = channels_[i];
    view.frame = Frame("channel");
    view.frame->setObjectName(u"toneChannel%1"_s.arg(i));
    auto* channel_layout = new QVBoxLayout(view.frame);
    channel_layout->setContentsMargins(8, 5, 8, 6);
    channel_layout->setSpacing(4);
    auto* top = CompactRow(5);
    auto* bottom = CompactRow(6);
    view.id = Label(u"● CH %1"_s.arg(i), "muted");
    view.frequency = Label({}, "channelValue");
    view.detail = Label({}, "codeMuted");
    view.remaining = Meter("channelMeter");
    view.seconds = Label({}, "codeMuted");
    view.seconds->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    view.seconds->setMinimumWidth(45);
    view.replay = Button(u"重播"_s, u"toneReplay%1"_s.arg(i));
    view.replay->setProperty("toneRole", u"chip"_s);
    top->addWidget(view.id);
    top->addWidget(view.frequency, 1);
    top->addWidget(view.replay);
    bottom->addWidget(view.detail);
    bottom->addWidget(view.remaining, 1);
    bottom->addWidget(view.seconds);
    channel_layout->addLayout(top);
    channel_layout->addLayout(bottom);
    grid->addWidget(view.frame, i / 2, i % 2);
    connect(view.replay, &QPushButton::clicked, this, [this, i] {
      auto note = controller_->snapshot().channels[i].note;
      note.channel = i;
      controller_->playTone(note);
    });
  }
  grid->setColumnStretch(0, 1);
  grid->setColumnStretch(1, 1);
  column->addLayout(grid);
  column->addStretch();
  return panel;
}

QWidget* TonePage::buildMelodies() {
  auto* panel = Frame("panel");
  auto* column = PanelLayout(panel);
  auto* heading = CompactRow(6);
  heading->addWidget(Label(u"内置提示音"_s, "heading"), 1);
  heading->addWidget(Label(u"幅值"_s, "muted"));
  auto* field = NumberField(melody_amplitude_, u"0.30"_s, u"V"_s,
                            u"提示音统一幅值"_s, u"toneMelodyAmplitude"_s);
  field->setFixedWidth(84);
  heading->addWidget(field);
  column->addLayout(heading);

  for (std::size_t i = 0; i < kMelodies.size(); ++i) {
    const auto& preset = kMelodies[i];
    const auto id = QString::fromUtf16(preset.id);
    auto& view = melodies_[i];
    view.button = new MelodyButton;
    view.button->setObjectName(u"toneMelody-"_s + id);
    view.button->setProperty("toneRole", u"melody"_s);
    view.button->setAccessibleName(QString::fromUtf16(preset.name));
    auto* card = new QVBoxLayout(view.button);
    card->setContentsMargins(9, 6, 9, 6);
    card->setSpacing(4);

    auto* heading_row = CompactRow(5);
    heading_row->addWidget(
        Label(QString::fromUtf16(preset.name), "melodyTitle"), 1);
    heading_row->addWidget(Label(u"tone play "_s + id, "codeMuted"));
    card->addLayout(heading_row);
    view.note_grid = new QGridLayout;
    view.note_grid->setSpacing(4);
    const auto sequence = ToneController::melodyNotes(id);
    for (const auto& note : sequence) {
      auto* label =
          Label(u"%1Hz·%2ms"_s.arg(note.hz).arg(note.durationMs), "pill");
      view.note_grid->addWidget(label, 0, static_cast<int>(view.notes.size()),
                                Qt::AlignLeft);
      view.notes.append(label);
    }
    view.note_grid->setColumnStretch(4, 1);
    card->addLayout(view.note_grid);
    view.check = Message();
    card->addWidget(view.check);
    const auto labels = view.button->findChildren<QLabel*>();
    for (auto* label : labels)
      label->setAttribute(Qt::WA_TransparentForMouseEvents);
    column->addWidget(view.button);
    connect(view.button, &QPushButton::clicked, this, [this, id] {
      controller_->playMelody(id, Number(melody_amplitude_));
    });
  }
  column->addStretch();
  auto* stream_divider = Frame("divider");
  stream_divider->setFixedHeight(1);
  column->addWidget(stream_divider);

  auto* stream_head = CompactRow(6);
  stream_head->addWidget(Label(u"实时长音频流"_s, "heading"), 1);
  stream_head->addWidget(Label(u"! ADPCM / PCM8 / PCM16"_s, "muted"));
  column->addLayout(stream_head);

  auto* file_row = CompactRow(6);
  auto* file_field = Frame("field");
  auto* file_layout = new QHBoxLayout(file_field);
  file_layout->setContentsMargins(6, 0, 6, 0);
  audio_file_ = new QLineEdit;
  audio_file_->setObjectName(u"toneAudioFile"_s);
  audio_file_->setAccessibleName(u"音频文件路径"_s);
  audio_file_->setPlaceholderText(u"选择 WAV / M4A / 音频文件..."_s);
  audio_file_->setAlignment(Qt::AlignLeft);
  audio_file_->setMinimumWidth(40);
  file_layout->addWidget(audio_file_);
  file_row->addWidget(file_field, 1);
  audio_browse_ = Button(u"选择"_s, u"toneAudioBrowse"_s);
  audio_browse_->setProperty("toneRole", u"chip"_s);
  file_row->addWidget(audio_browse_);
  column->addLayout(file_row);
  connect(audio_browse_, &QPushButton::clicked, this,
          &TonePage::browseAudioFile);

  auto* stream_grid = new QGridLayout;
  stream_grid->setHorizontalSpacing(6);
  stream_grid->setVerticalSpacing(3);
  audio_rate_ = new QComboBox;
  audio_rate_->setObjectName(u"toneAudioRate"_s);
  audio_rate_->addItem(u"跟随 PWM"_s, 0);
  for (int hz : {20000, 16000, 12000, 10000, 8000})
    audio_rate_->addItem(u"%1 Hz"_s.arg(hz), hz);
  audio_codec_ = new QComboBox;
  audio_codec_->setObjectName(u"toneAudioCodec"_s);
  audio_codec_->addItem(u"IMA-ADPCM"_s, AUDIO_CODEC_IMA_ADPCM);
  audio_codec_->addItem(u"PCM-8"_s, AUDIO_CODEC_PCM8);
  audio_codec_->addItem(u"PCM-16"_s, AUDIO_CODEC_PCM16);
  audio_axis_ = new QComboBox;
  audio_axis_->setObjectName(u"toneAudioAxis"_s);
  audio_axis_->addItem(u"q 轴"_s, false);
  audio_axis_->addItem(u"d 轴"_s, true);
  stream_grid->addWidget(Label(u"采样率"_s, "muted"), 0, 0);
  stream_grid->addWidget(Label(u"编码"_s, "muted"), 0, 1);
  stream_grid->addWidget(Label(u"轴"_s, "muted"), 0, 2);
  stream_grid->addWidget(audio_rate_, 1, 0);
  stream_grid->addWidget(audio_codec_, 1, 1);
  stream_grid->addWidget(audio_axis_, 1, 2);
  stream_grid->addWidget(Label(u"幅值"_s, "muted"), 2, 0);
  stream_grid->addWidget(Label(u"最低频"_s, "muted"), 2, 1);
  stream_grid->addWidget(NumberField(audio_volts_, u"0.80"_s, u"V"_s,
                                     u"音频流幅值"_s, u"toneAudioVolts"_s),
                         3, 0);
  stream_grid->addWidget(
      NumberField(audio_min_hz_, u"180"_s, u"Hz"_s, u"音频流最低估计频率"_s,
                  u"toneAudioMinHz"_s),
      3, 1);
  audio_volts_->setMinimumWidth(28);
  audio_min_hz_->setMinimumWidth(28);
  audio_play_ = Button(u"播放音频"_s, u"toneAudioPlay"_s);
  audio_play_->setProperty("guidePrimary", true);
  stream_grid->addWidget(audio_play_, 3, 2);
  for (int c = 0; c < 3; ++c) stream_grid->setColumnStretch(c, 1);
  column->addLayout(stream_grid);
  connect(audio_play_, &QPushButton::clicked, this,
          &TonePage::toggleAudioStream);

  audio_validation_ = Message();
  audio_validation_->setObjectName(u"toneAudioValidation"_s);
  column->addWidget(audio_validation_);

  auto* prog_row = CompactRow(6);
  audio_progress_ = Meter("channelMeter");
  audio_progress_->setObjectName(u"toneAudioProgress"_s);
  audio_time_ = Label(u"0.0 / 0.0 s"_s, "codeMuted");
  prog_row->addWidget(audio_progress_, 1);
  prog_row->addWidget(audio_time_);
  column->addLayout(prog_row);

  auto* buf_row = CompactRow(6);
  audio_buffer_ = Meter("budgetMeter");
  audio_buffer_->setObjectName(u"toneAudioBuffer"_s);
  audio_telemetry_ = Label(u"缓冲 0/1024 · 欠载 0 · 丢包 0"_s, "codeMuted");
  audio_telemetry_->setObjectName(u"toneAudioTelemetry"_s);
  buf_row->addWidget(audio_buffer_, 1);
  buf_row->addWidget(audio_telemetry_);
  column->addLayout(buf_row);

  auto* divider = Frame("divider");
  divider->setFixedHeight(1);
  column->addWidget(divider);
  auto* metadata = new QGridLayout;
  metadata->setHorizontalSpacing(8);
  metadata->setVerticalSpacing(4);
  metadata->addWidget(Label(u"轴状态与链路"_s, "muted"), 0, 0);
  metadata->addWidget(Label(u"最近指令"_s, "muted"), 1, 0, Qt::AlignTop);
  axis_state_ = Label({}, "codeMuted");
  last_command_ = Message("codeMuted");
  last_command_->setObjectName(u"toneLastCommand"_s);
  axis_state_->setAlignment(Qt::AlignRight);
  last_command_->setAlignment(Qt::AlignRight);
  metadata->addWidget(axis_state_, 0, 1);
  metadata->addWidget(last_command_, 1, 1);
  metadata->setColumnStretch(1, 1);
  column->addLayout(metadata);
  feedback_ = Message();
  feedback_->setObjectName(u"toneFeedback"_s);
  column->addWidget(feedback_);
  return panel;
}

void TonePage::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  refresh();
}

void TonePage::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  const int width =
      std::min(event->size().width() - 46, content_->maximumWidth());
  const bool side_by_side = width >= 974;
  panels_->setDirection(side_by_side ? QBoxLayout::LeftToRight
                                     : QBoxLayout::TopToBottom);
  panels_->setStretch(0, side_by_side ? 62 : 0);
  panels_->setStretch(1, side_by_side ? 38 : 0);
  const bool stack_budgets = width < 800;
  budget_layout_->setDirection(stack_budgets ? QBoxLayout::TopToBottom
                                             : QBoxLayout::LeftToRight);
  for (int i = 1; i < budget_layout_->count(); ++i)
    SetState(budget_layout_->itemAt(i)->widget(), "stacked", stack_budgets);
  const int left_panel_width = side_by_side ? (width - 12) * 62 / 100 : width;
  const int left_content_width = left_panel_width - 30;
  const int preset_width = presets_layout_->itemAt(0)->minimumSize().width() +
                           presets_layout_->itemAt(1)->minimumSize().width() +
                           presets_layout_->spacing();
  presets_layout_->setDirection(left_content_width < preset_width
                                    ? QBoxLayout::TopToBottom
                                    : QBoxLayout::LeftToRight);

  const int max_key_width =
      (*std::max_element(quick_.begin(), quick_.begin() + 8,
                         [](const auto* first, const auto* second) {
                           return first->sizeHint().width() <
                                  second->sizeHint().width();
                         }))
          ->sizeHint()
          .width();
  const int keys =
      left_content_width < 8 * max_key_width + 7 * keys_layout_->spacing() ? 4
                                                                           : 8;
  if (keys != key_columns_) {
    key_columns_ = keys;
    for (int i = 0; i < 8; ++i) {
      keys_layout_->setColumnStretch(i, i < keys ? 1 : 0);
      keys_layout_->removeWidget(quick_[i]);
      keys_layout_->addWidget(quick_[i], i / keys, i % keys);
    }
  }
  const int channels = width < 700 ? 1 : 2;
  if (channels != channel_columns_) {
    channel_columns_ = channels;
    for (int i = 0; i < static_cast<int>(channels_.size()); ++i) {
      channels_layout_->removeWidget(channels_[i].frame);
      channels_layout_->addWidget(channels_[i].frame, i / channels,
                                  i % channels);
    }
    channels_layout_->setColumnStretch(1, channels == 2 ? 1 : 0);
  }

  const int melody_width =
      (side_by_side ? width - panels_->spacing() - left_panel_width : width) -
      48;
  for (auto& melody : melodies_) {
    int notes_width = 0;
    for (const auto* label : melody.notes)
      notes_width += label->sizeHint().width() + melody.note_grid->spacing();
    const bool wrap = notes_width > melody_width;
    if (wrap == melody.notes_wrap) continue;
    melody.notes_wrap = wrap;
    const int columns = wrap ? 2 : 4;
    melody.note_grid->setColumnStretch(2, wrap ? 1 : 0);
    melody.note_grid->setColumnStretch(4, wrap ? 0 : 1);
    for (int i = 0; i < melody.notes.size(); ++i) {
      melody.note_grid->removeWidget(melody.notes[i]);
      melody.note_grid->addWidget(melody.notes[i], i / columns, i % columns,
                                  Qt::AlignLeft);
    }
  }
}

int TonePage::selectedChannel() const {
  const int selected = channel_->currentData().toInt();
  return selected >= 0 ? selected
                       : SelectedChannel(controller_->snapshot(), selected);
}

void TonePage::playFrequency(double hz) {
  controller_->playTone(
      {selectedChannel(), hz, Number(amplitude_), Duration(duration_)});
}

void TonePage::browseAudioFile() {
  const auto path = QFileDialog::getOpenFileName(
      this, u"选择音频文件"_s, {},
      u"音频文件 (*.wav *.m4a *.mp3 *.flac *.ogg);;所有文件 (*)"_s);
  if (!path.isEmpty()) {
    audio_file_->setText(path);
  }
}

void TonePage::toggleAudioStream() {
  const auto snap = controller_->snapshot();
  const auto& st = snap.stream;
  if (st.active || st.preparing) {
    controller_->stopAudioStream();
    return;
  }
  ToneController::AudioStreamConfig cfg;
  cfg.filePath = audio_file_->text().trimmed();
  cfg.sampleRateHz = SelectedAudioRateHz(audio_rate_, snap);
  cfg.codec = static_cast<AudioCodec>(audio_codec_->currentData().toInt());
  cfg.dAxis = audio_axis_->currentData().toBool();
  cfg.volts = Number(audio_volts_);
  cfg.minHz = Number(audio_min_hz_);
  controller_->startAudioStream(cfg);
}

void TonePage::refresh() {
  const auto preview = controller_->preview();
  const auto& state = preview.state;
  const int selected = SelectedChannel(state, channel_->currentData().toInt());
  const auto active_count =
      std::count_if(state.channels.begin(), state.channels.end(),
                    [](const auto& channel) { return channel.active; });
  const auto custom = controller_->checkTone(
      {selected, Number(frequency_), Number(amplitude_), Duration(duration_)},
      preview);
  const bool can_attempt =
      state.connected && state.supported && !state.unknown && !state.busy;

  SetText(capability_,
          state.stream.active ? (state.stream.dAxis ? u"实时流 · d 轴注入"_s
                                                    : u"实时流 · q 轴注入"_s)
          : state.connected && !state.supported ? u"音频能力不可用"_s
                                                : u"4 通道 · q 轴注入"_s);
  if (state.unknown)
    SetText(readiness_, u"输出状态未知"_s);
  else if (!state.connected)
    SetText(readiness_, u"未连接"_s);
  else if (state.stream.preparing)
    SetText(readiness_, u"音频预处理中"_s);
  else if (state.busy)
    SetText(readiness_, u"指令处理中"_s);
  else if (state.stream.active)
    SetText(readiness_, state.stream.releasing ? u"音频流释放中"_s
                        : state.stream.priming ? u"音频流缓冲中"_s
                                               : u"实时播放中"_s);
  else if (active_count > 0)
    SetText(readiness_, u"发声中 · %1 通道"_s.arg(active_count));
  else if (state.reportedActive)
    SetText(readiness_, u"设备报告音频活动"_s);
  else
    SetText(readiness_, state.ready ? u"设备就绪"_s : u"设备待就绪"_s);
  stop_->setEnabled(state.canStop && state.outputLocked);
  emergency_->setEnabled(state.connected);

  QString notice;
  if (state.unknown) {
    notice = u"已禁止发送音频，请先独立断电并只读核对。"_s;
  } else if (state.connected && !state.supported) {
    notice = u"当前固件未启用音频功能（fw < 5 或 info.audio=false）。"_s;
  } else if (state.connected && !state.ready && !state.busy) {
    notice = state.reason.isEmpty() ? u"设备尚未就绪。"_s
                                    : u"设备尚未就绪（%1）"_s.arg(state.reason);
  } else if (state.connected && (state.axisState == u"current" ||
                                 state.axisState == u"position")) {
    notice = u"闭环运行中，音频叠加到 q 轴电压前馈。"_s;
  }
  SetText(banner_message_, notice);
  SetState(banner_, "danger",
           state.unknown || (state.connected && !state.supported));
  recover_->setVisible(state.unknown && state.connected);
  banner_->setVisible(!notice.isEmpty());

  const bool has_budget = state.connected && state.supported &&
                          !state.unknown && state.parametersKnown;
  SetText(budgets_[0].context,
          has_budget ? u"PWM/4 · 带宽 %1 Hz"_s.arg(state.bandwidthHz, 0, 'f', 0)
                     : u"PWM/4"_s);
  SetText(budgets_[0].value,
          has_budget ? u"100–%1 Hz"_s.arg(state.maxHz, 0, 'f', 0) : u"— Hz"_s);
  SetText(budgets_[0].hint, has_budget
                                ? u"PWM 量化底限约 %1 mV"_s.arg(
                                      state.quantFloorV * 1000, 0, 'f', 1)
                                : u"等待读取设备参数"_s);
  const bool active_output = active_count > 0 || state.stream.active;
  const double max_volts = state.maxVolts;
  const double volts = active_output ? state.activeVolts : custom.totalVolts;
  const double milliamps =
      1000 * (active_output ? state.activeRippleA : custom.totalRippleA);
  const double ripple_limit = 1000 * state.rippleLimitA;
  SetText(budgets_[1].context,
          has_budget
              ? (state.idleBudget ? u"空闲相压 75%"_s : u"闭环相压 25%"_s)
              : u"相压预算"_s);
  SetText(budgets_[2].context,
          has_budget
              ? (state.idleBudget ? u"空闲限流 75%"_s : u"过流余量 50%"_s)
              : u"电流纹波预算"_s);
  SetText(budgets_[1].value,
          has_budget
              ? u"%1 / %2 V"_s.arg(volts, 0, 'f', 2).arg(max_volts, 0, 'f', 2)
              : u"— V"_s);
  SetText(budgets_[2].value, has_budget
                                 ? u"%1 / %2 mA"_s.arg(milliamps, 0, 'f', 0)
                                       .arg(ripple_limit, 0, 'f', 0)
                                 : u"— mA"_s);
  SetRatio(budgets_[1].meter, has_budget ? volts : 0.0, max_volts);
  SetRatio(budgets_[2].meter, has_budget ? milliamps : 0.0, ripple_limit);

  play_->setEnabled(custom.ok);
  SetText(validation_, custom.ok ? u"预检通过 · 估算纹波 %1 mA"_s.arg(
                                       custom.worstRippleA * 1000, 0, 'f', 0)
                                 : custom.message);
  SetState(validation_, "invalid", !custom.ok && can_attempt);
  SetState(frequency_->parentWidget(), "invalid",
           custom.code == u"tone_frequency");
  SetState(amplitude_->parentWidget(), "invalid",
           custom.code == u"tone_voltage" || custom.code == u"tone_current");
  SetState(duration_->parentWidget(), "invalid",
           custom.code == u"tone_duration");
  SetText(preview_, u"tone %1 %2 %3 %4"_s.arg(selected).arg(
                        FieldText(frequency_), FieldText(amplitude_),
                        FieldText(duration_)));

  for (std::size_t i = 0; i < kFrequencies.size(); ++i) {
    quick_[i]->setEnabled(can_attempt);
    const bool playing =
        !state.unknown &&
        std::any_of(state.channels.begin(), state.channels.end(),
                    [i](const auto& channel) {
                      return channel.active &&
                             std::abs(channel.note.hz - kFrequencies[i].hz) <
                                 2.0;
                    });
    SetState(quick_[i], "playing", playing);
  }
  for (auto* chord : chords_) chord->setEnabled(can_attempt);

  SetText(channel_count_, state.unknown
                              ? u"活动状态未知"_s
                              : u"%1 / 4 活动 · 本地估算"_s.arg(active_count));
  for (std::size_t i = 0; i < channels_.size(); ++i) {
    auto& view = channels_[i];
    const auto& channel = state.channels[i];
    const bool active = channel.active && !state.unknown;
    const bool releasing = channel.releasing && !state.unknown;
    SetState(view.frame, "playing", active || releasing);
    SetState(view.id, "playing", active || releasing);
    SetText(view.frequency, state.unknown ? u"未知"_s
                            : releasing   ? u"释放中"_s
                            : active
                                ? u"%1%2 Hz"_s.arg(NoteName(channel.note.hz))
                                      .arg(channel.note.hz, 0, 'f', 0)
                                : u"空闲"_s);
    SetText(view.detail,
            active || releasing
                ? u"%1V · %2mA"_s.arg(channel.note.volts, 0, 'f', 2)
                      .arg(channel.rippleA * 1000, 0, 'f', 0)
            : channel.hasNote ? u"上次 %1 Hz"_s.arg(channel.note.hz, 0, 'f', 0)
                              : u"尚未播放"_s);
    view.remaining->setValue(
        active && channel.note.durationMs > 0
            ? std::clamp(
                  qRound(100.0 * channel.remainingMs / channel.note.durationMs),
                  0, 100)
            : 0);
    SetText(view.seconds,
            active ? u"%1s"_s.arg(channel.remainingMs / 1000.0, 0, 'f', 2)
                   : u"—"_s);
    view.replay->setEnabled(can_attempt && channel.hasNote);
  }

  for (std::size_t i = 0; i < melodies_.size(); ++i) {
    const auto id = QString::fromUtf16(kMelodies[i].id);
    const auto check =
        controller_->checkMelody(id, Number(melody_amplitude_), preview);
    auto& view = melodies_[i];
    const bool playing = !state.unknown && state.melodyId == id;
    view.button->setEnabled(can_attempt && state.melodySupported);
    SetState(view.button, "playing", playing);
    for (qsizetype n = 0; n < view.notes.size(); ++n) {
      if (auto* label = view.notes[n])
        SetState(label, "playing",
                 playing && state.melodyStep == static_cast<int>(n));
    }
    SetText(view.check, check.ok ? u"最坏纹波 %1 mA · 整段预检通过"_s.arg(
                                       check.worstRippleA * 1000, 0, 'f', 0)
                                 : check.message);
    SetState(view.check, "invalid", !check.ok && can_attempt);
  }

  ToneController::AudioStreamConfig stream_cfg;
  stream_cfg.filePath = audio_file_->text().trimmed();
  stream_cfg.sampleRateHz = SelectedAudioRateHz(audio_rate_, state);
  stream_cfg.codec =
      static_cast<AudioCodec>(audio_codec_->currentData().toInt());
  stream_cfg.dAxis = audio_axis_->currentData().toBool();
  stream_cfg.volts = Number(audio_volts_);
  stream_cfg.minHz = Number(audio_min_hz_);
  const auto stream_check = controller_->checkAudioStream(stream_cfg);
  const auto& st = state.stream;
  const bool stream_locked = st.active || st.preparing;
  audio_browse_->setEnabled(!stream_locked);
  audio_file_->setEnabled(!stream_locked);
  audio_rate_->setEnabled(!stream_locked);
  audio_codec_->setEnabled(!stream_locked);
  audio_axis_->setEnabled(!stream_locked);
  audio_volts_->setEnabled(!stream_locked);
  audio_min_hz_->setEnabled(!stream_locked);
  audio_play_->setText(st.active      ? u"停止音频"_s
                       : st.preparing ? u"取消准备"_s
                                      : u"播放音频"_s);
  audio_play_->setEnabled(st.active ? state.canStop
                                    : (st.preparing ? true : stream_check.ok));
  SetText(audio_validation_,
          st.active ? u"实时流 · %1 Hz · %2 · 纹波 %3 mA"_s.arg(st.sampleRateHz)
                          .arg(AudioCodecLabel(st.codec))
                          .arg(st.rippleA * 1000.0, 0, 'f', 0)
          : st.preparing ? u"正在后台解码与重采样：%1..."_s.arg(st.fileName)
          : stream_check.ok
              ? u"流预检通过 · %1 Hz · 估算纹波 %2 / %3 mA · 相压上限 %4 V"_s
                    .arg(stream_cfg.sampleRateHz)
                    .arg(stream_check.worstRippleA * 1000.0, 0, 'f', 0)
                    .arg(state.rippleLimitA * 1000.0, 0, 'f', 0)
                    .arg(state.maxVolts, 0, 'f', 2)
              : stream_check.message);
  SetState(audio_validation_, "invalid",
           !stream_locked && !stream_check.ok &&
               ((can_attempt && !stream_cfg.filePath.isEmpty()) ||
                stream_check.code == u"audio_can"_s));
  audio_progress_->setValue(
      st.active && st.totalDurationS > 0.0
          ? std::clamp(qRound(100.0 * st.elapsedS / st.totalDurationS), 0, 100)
          : 0);
  SetText(audio_time_, st.active ? u"%1 / %2 s"_s.arg(st.elapsedS, 0, 'f', 1)
                                       .arg(st.totalDurationS, 0, 'f', 1)
                                 : u"0.0 / 0.0 s"_s);
  SetRatio(audio_buffer_, st.active ? st.bufferedSamples : 0.0,
           std::max(1, st.capacitySamples));
  SetText(audio_telemetry_,
          st.active ? u"缓冲 %1/%2 · 欠载 %3 · 丢包 %4 · 热限 %5%"_s
                          .arg(st.bufferedSamples)
                          .arg(st.capacitySamples)
                          .arg(st.underruns)
                          .arg(st.drops)
                          .arg(qRound(st.thermalScale * 100.0))
                    : u"缓冲 0/1024 · 欠载 0 · 丢包 0 · 热限 100%"_s);

  const auto axis = state.axisState.isEmpty() ? u"—"_s : state.axisState;
  const auto link = !state.connected  ? u"未连接"_s
                    : state.simulated ? u"模拟"_s
                    : state.can       ? u"CAN ISO-TP"_s
                                      : u"串口 ASCII"_s;
  SetText(axis_state_, u"%1 · %2"_s.arg(axis, link));
  SetText(last_command_,
          state.lastCommand.isEmpty() ? u"—"_s : state.lastCommand);
  SetText(feedback_, state.message);
  SetState(feedback_, "invalid", state.unknown);
}

void TonePage::setAppearance(const AppearanceTheme& theme) {
  const auto muted = theme.panelMuted(QColor(u"#66645c"_s)).name();
  const auto border = theme.frameBorderColor().name();
  setStyleSheet(
      uR"(
    QWidget#tonePage QLabel { color: %1; font-size: 13px; }
    QWidget#tonePage QLabel[toneRole="title"] { font-size: 22px; font-weight: bold; }
    QWidget#tonePage QLabel[toneRole="heading"] { font-size: 15px; font-weight: bold; }
    QWidget#tonePage QLabel[toneRole="melodyTitle"] { font-size: 14px; font-weight: bold; }
    QWidget#tonePage QLabel[toneRole="muted"] { color: %2; font-size: 12px; }
    QWidget#tonePage QLabel[toneRole="codeMuted"] { color: %2; font: 12px Consolas; }
    QWidget#tonePage QLabel[toneRole="channelValue"] { font-weight: bold; }
    QWidget#tonePage QLabel[toneRole="budgetValue"] { font: bold 17px Consolas; }
    QWidget#tonePage QLabel[toneRole="badge"],
    QWidget#tonePage QLabel[toneRole="commandBadge"],
    QWidget#tonePage QLabel[toneRole="pill"] { background: %3; border: 1px solid %4; border-radius: 4px; padding: 1px 5px; color: %2; font-size: 12px; }
    QWidget#tonePage QLabel[toneRole="commandBadge"], QWidget#tonePage QLabel[toneRole="pill"] { font: 11px Consolas; }
    QWidget#tonePage QFrame[toneRole="panel"] { background: %5; border: 1px solid %4; border-radius: 8px; }
    QWidget#tonePage QFrame[toneRole="budgetCell"] { border-left: 1px solid %4; }
    QWidget#tonePage QFrame[toneRole="budgetCell"][stacked="true"] { border-left: 0; border-top: 1px solid %4; }
    QWidget#tonePage QFrame[toneRole="divider"] { background: %4; }
    QWidget#tonePage QFrame[toneRole="banner"] { background: %3; border: 1px solid %4; border-radius: 6px; }
    QWidget#tonePage QFrame[toneRole="banner"][danger="true"],
    QWidget#tonePage QPushButton#toneEmergencyStop:enabled { background: %6; color: %7; border: 1px solid %8; }
    QWidget#tonePage QLabel[invalid="true"] { color: %7; }
    QWidget#tonePage QFrame[toneRole="field"] { border: 1px solid %4; border-radius: 5px; background: %5; }
    QWidget#tonePage QFrame[toneRole="field"][invalid="true"] { border-color: %8; background: %6; }
    QWidget#tonePage QLineEdit { border: 1px solid transparent; background: transparent; padding: 2px 0; color: %1; font: 14px Consolas; }
    QWidget#tonePage QLineEdit:focus { border-bottom-color: %9; }
    QWidget#tonePage QComboBox { min-width: 68px; min-height: 25px; font-size: 13px; }
    QWidget#tonePage QPushButton { font-size: 13px; padding: 3px 9px; min-height: 19px; }
    QWidget#tonePage QPushButton[toneRole="key"] { font: 12px Consolas; min-height: 38px; padding: 2px 3px; }
    QWidget#tonePage QPushButton[toneRole="chip"] { font-size: 12px; min-height: 17px; padding: 1px 5px; }
    QWidget#tonePage QPushButton[toneRole="melody"] { padding: 0; text-align: left; border-radius: 6px; }
    QWidget#tonePage QFrame[toneRole="channel"],
    QWidget#tonePage QPushButton[toneRole="melody"]:enabled,
    QWidget#tonePage QPushButton[toneRole="key"]:enabled { background: %3; border: 1px solid %4; border-radius: 6px; }
    QWidget#tonePage QPushButton#toneEmergencyStop:hover,
    QWidget#tonePage QPushButton[toneRole="melody"]:hover,
    QWidget#tonePage QPushButton[toneRole="key"]:hover { border-color: %9; }
    QWidget#tonePage QPushButton[playing="true"],
    QWidget#tonePage QFrame[toneRole="channel"][playing="true"],
    QWidget#tonePage QLabel[toneRole="pill"][playing="true"] { background: %10; border: 1px solid %9; }
    QWidget#tonePage QLabel[toneRole="muted"][playing="true"] { color: %11; }
    QWidget#tonePage QProgressBar { background: %4; border: 0; border-radius: 2px; }
    QWidget#tonePage QProgressBar::chunk { background: %9; border-radius: 2px; }
    QWidget#tonePage QProgressBar[level="ok"]::chunk { background: %11; }
    QWidget#tonePage QProgressBar[level="warn"]::chunk { background: %12; }
    QWidget#tonePage QProgressBar[level="over"]::chunk { background: %7; }
  )"_s.arg(theme.panelText(QColor(u"#141413"_s)).name(), muted,
           theme.subtleBackground().name(), border, theme.surface().name(),
           theme.statusDangerBg().name(), theme.statusDangerInk().name(),
           theme.statusDangerBorder().name(), theme.accent().name(),
           theme.statusWarningBg().name(), theme.statusSuccessInk().name(),
           theme.statusWarningInk().name()));
}
