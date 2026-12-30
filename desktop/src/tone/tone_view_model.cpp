/** @file tone_view_model.cpp
 *  @brief 实现电机音频页的 QML 视图模型与安全预检格式化。
 */

#include "tone/tone_view_model.hpp"

#include <QFileInfo>
#include <QVariantMap>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

using namespace Qt::StringLiterals;

namespace {

struct FrequencySpec {
  const char* note;
  int hz;
};

constexpr std::array<FrequencySpec, 12> kFrequencies{{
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

constexpr std::array<int, 5> kFixedAudioRates{20000, 16000, 12000, 10000, 8000};

double ParseDouble(const QString& text) {
  bool ok = false;
  const double v = text.toDouble(&ok);
  return ok && std::isfinite(v) ? v : 0.0;
}

int ParseInt(const QString& text) {
  bool ok = false;
  const int v = text.toInt(&ok);
  return ok ? v : 0;
}

QString NoteName(double hz) {
  for (const auto& preset : kFrequencies) {
    if (preset.note && std::abs(hz - preset.hz) <= 1.0) {
      return QString::fromLatin1(preset.note) + u' ';
    }
  }
  return {};
}

std::pair<double, QString> ComputeRatioLevel(double value, double limit) {
  const double ratio = limit > 0.0 ? value / limit : (value > 0.0 ? 2.0 : 0.0);
  const double clamped = std::clamp(ratio, 0.0, 1.0);
  const QString level = ratio > 1.0    ? u"over"_s
                        : ratio >= 0.8 ? u"warn"_s
                                       : u"ok"_s;
  return {clamped, level};
}

}  // namespace

ToneViewModel::ToneViewModel(ToneController* controller, QObject* parent)
    : QObject(parent), controller_(controller) {
  connect(controller_, &ToneController::changed, this, [this] {
    if (active_) {
      refresh();
    }
  });
  connect(controller_, &ToneController::progressChanged, this, [this] {
    if (active_) {
      refreshProgress();
    }
  });
  refresh();
}

void ToneViewModel::setActive(bool active) {
  if (active_ == active) {
    return;
  }
  active_ = active;
  if (active_) {
    refresh();
  }
}

QStringList ToneViewModel::channelOptions() const {
  return {u"自动"_s, u"CH 0"_s, u"CH 1"_s, u"CH 2"_s, u"CH 3"_s};
}

void ToneViewModel::setSelectedChannelIndex(int index) {
  const int clamped = std::clamp(index, 0, 4);
  if (selected_channel_index_ == clamped) {
    return;
  }
  selected_channel_index_ = clamped;
  refresh();
}

void ToneViewModel::setFrequencyText(const QString& text) {
  if (frequency_text_ == text) {
    return;
  }
  frequency_text_ = text;
  refresh();
}

void ToneViewModel::setAmplitudeText(const QString& text) {
  if (amplitude_text_ == text) {
    return;
  }
  amplitude_text_ = text;
  refresh();
}

void ToneViewModel::setDurationText(const QString& text) {
  if (duration_text_ == text) {
    return;
  }
  duration_text_ = text;
  refresh();
}

void ToneViewModel::setAudioFilePath(const QString& path) {
  if (audio_file_path_ == path) {
    return;
  }
  audio_file_path_ = path;
  refresh();
}

void ToneViewModel::setAudioFileUrl(const QUrl& url) {
  const QString path = url.isLocalFile() ? url.toLocalFile() : url.toString();
  if (!path.isEmpty()) {
    setAudioFilePath(path);
  }
}

void ToneViewModel::setAudioRateIndex(int index) {
  const int max_index = audio_rate_override_hz_ > 0
                            ? static_cast<int>(kFixedAudioRates.size()) + 1
                            : static_cast<int>(kFixedAudioRates.size());
  const int clamped = std::clamp(index, 0, max_index);
  if (audio_rate_index_ == clamped) {
    return;
  }
  audio_rate_index_ = clamped;
  refresh();
}

void ToneViewModel::setAudioRateOverrideHz(int hz) {
  if (hz <= 0) {
    audio_rate_override_hz_ = 0;
    audio_rate_index_ = 0;
  } else {
    audio_rate_override_hz_ = hz;
    audio_rate_index_ = static_cast<int>(kFixedAudioRates.size()) + 1;
  }
  refresh();
}

QStringList ToneViewModel::audioCodecOptions() const {
  return {u"IMA-ADPCM"_s, u"PCM-8"_s, u"PCM-16"_s};
}

void ToneViewModel::setAudioCodecIndex(int index) {
  const int clamped = std::clamp(index, 0, 2);
  if (audio_codec_index_ == clamped) {
    return;
  }
  audio_codec_index_ = clamped;
  refresh();
}

QStringList ToneViewModel::audioAxisOptions() const {
  return {u"q 轴"_s, u"d 轴"_s};
}

void ToneViewModel::setAudioAxisIndex(int index) {
  const int clamped = std::clamp(index, 0, 1);
  if (audio_axis_index_ == clamped) {
    return;
  }
  audio_axis_index_ = clamped;
  refresh();
}

void ToneViewModel::setAudioVoltsText(const QString& text) {
  if (audio_volts_text_ == text) {
    return;
  }
  audio_volts_text_ = text;
  refresh();
}

void ToneViewModel::setAudioMinHzText(const QString& text) {
  if (audio_min_hz_text_ == text) {
    return;
  }
  audio_min_hz_text_ = text;
  refresh();
}

int ToneViewModel::resolvedChannel(
    const ToneController::Snapshot& state) const {
  if (selected_channel_index_ > 0) {
    return selected_channel_index_ - 1;
  }
  for (int i = 0; i < static_cast<int>(state.channels.size()); ++i) {
    if (!state.channels[i].active && !state.channels[i].releasing) {
      return i;
    }
  }
  return 0;
}

int ToneViewModel::resolvedAudioRateHz(
    const ToneController::Snapshot& state) const {
  if (audio_rate_override_hz_ > 0 &&
      audio_rate_index_ == static_cast<int>(kFixedAudioRates.size()) + 1) {
    return audio_rate_override_hz_;
  }
  if (audio_rate_index_ >= 1 &&
      audio_rate_index_ <= static_cast<int>(kFixedAudioRates.size())) {
    return kFixedAudioRates[audio_rate_index_ - 1];
  }
  return state.pwmHz >= 4000.0 ? static_cast<int>(std::llround(state.pwmHz))
                               : 20000;
}

AudioCodec ToneViewModel::resolvedCodec() const {
  if (audio_codec_index_ == 2) {
    return AUDIO_CODEC_PCM16;
  }
  if (audio_codec_index_ == 1) {
    return AUDIO_CODEC_PCM8;
  }
  return AUDIO_CODEC_IMA_ADPCM;
}

void ToneViewModel::playCustomTone() {
  const auto state = controller_->snapshot();
  controller_->playTone({resolvedChannel(state), ParseDouble(frequency_text_),
                         ParseDouble(amplitude_text_),
                         ParseInt(duration_text_)});
}

void ToneViewModel::playPresetFrequency(int hz) {
  frequency_text_ = QString::number(hz);
  const auto state = controller_->snapshot();
  controller_->playTone({resolvedChannel(state), static_cast<double>(hz),
                         ParseDouble(amplitude_text_),
                         ParseInt(duration_text_)});
  refresh();
}

void ToneViewModel::playChord(int chord_index) {
  if (chord_index < 0 || chord_index >= static_cast<int>(kChords.size())) {
    return;
  }
  QList<ToneController::Note> notes;
  const auto& frequencies = kChords[chord_index].frequencies;
  const double amp = ParseDouble(amplitude_text_);
  const int dur = ParseInt(duration_text_);
  for (int ch = 0; ch < static_cast<int>(frequencies.size()); ++ch) {
    if (frequencies[ch] > 0) {
      notes.append({ch, static_cast<double>(frequencies[ch]), amp, dur});
    }
  }
  controller_->playChord(notes);
}

void ToneViewModel::replayChannel(int channel_index) {
  if (channel_index < 0 || channel_index >= 4) {
    return;
  }
  auto note = controller_->snapshot().channels[channel_index].note;
  note.channel = channel_index;
  controller_->playTone(note);
}

void ToneViewModel::playMelody(const QString& id) {
  controller_->playMelody(id, ParseDouble(amplitude_text_));
}

void ToneViewModel::toggleAudioStream() {
  const auto snap = controller_->snapshot();
  const auto& st = snap.stream;
  if (st.active || st.preparing) {
    controller_->stopAudioStream();
    return;
  }
  ToneController::AudioStreamConfig cfg;
  cfg.filePath = audio_file_path_.trimmed();
  cfg.sampleRateHz = resolvedAudioRateHz(snap);
  cfg.codec = resolvedCodec();
  cfg.dAxis = (audio_axis_index_ == 1);
  cfg.volts = ParseDouble(audio_volts_text_);
  cfg.minHz = ParseDouble(audio_min_hz_text_);
  controller_->startAudioStream(cfg);
}

void ToneViewModel::stopTone() { controller_->stop(); }

QString ToneViewModel::voltsName() const {
  return playing_ ? u"合计电压"_s : u"下一音电压"_s;
}

QString ToneViewModel::rippleName() const {
  return playing_ ? u"合计纹波"_s : u"下一音纹波"_s;
}

QString ToneViewModel::audioFileName() const {
  return QFileInfo(audio_file_path_.trimmed()).fileName();
}

void ToneViewModel::updateProgressFields(
    const ToneController::Snapshot& state) {
  QVariantList next_ch;
  next_ch.reserve(4);
  for (std::size_t i = 0; i < state.channels.size(); ++i) {
    const auto& ch = state.channels[i];
    const bool active = ch.active && !state.unknown;
    const double ratio = (active && ch.note.durationMs > 0)
                             ? std::clamp(static_cast<double>(ch.remainingMs) /
                                              ch.note.durationMs,
                                          0.0, 1.0)
                             : 0.0;
    const QString sec =
        active ? u"%1 s"_s.arg(ch.remainingMs / 1000.0, 0, 'f', 1) : QString{};
    next_ch.append(QVariantMap{
        {u"ratio"_s, ratio},
        {u"secondsText"_s, sec},
    });
  }
  channel_progress_ = std::move(next_ch);

  const auto& st = state.stream;
  audio_progress_ratio_ =
      (st.active && st.totalDurationS > 0.0)
          ? std::clamp(st.elapsedS / st.totalDurationS, 0.0, 1.0)
          : 0.0;
  audio_time_text_ = st.active ? u"%1 / %2 s"_s.arg(st.elapsedS, 0, 'f', 1)
                                     .arg(st.totalDurationS, 0, 'f', 1)
                               : QString{};
  audio_buffer_ratio_ =
      st.active && st.capacitySamples > 0
          ? std::clamp(double(st.bufferedSamples) / st.capacitySamples, 0.0,
                       1.0)
          : 0.0;
  audio_telemetry_text_ =
      st.active
          ? u"缓冲 %1/%2，欠载 %3，丢包 %4，热限 %5%"_s.arg(st.bufferedSamples)
                .arg(st.capacitySamples)
                .arg(st.underruns)
                .arg(st.drops)
                .arg(qRound(st.thermalScale * 100.0))
          : QString{};
}

void ToneViewModel::refreshProgress() {
  const auto state = controller_->snapshot();
  updateProgressFields(state);
  emit progressChanged();
}

void ToneViewModel::refresh() {
  const auto preview = controller_->preview();
  const auto& state = preview.state;
  const int selected = resolvedChannel(state);
  const auto active_count =
      std::count_if(state.channels.begin(), state.channels.end(),
                    [](const auto& channel) { return channel.active; });
  const double custom_hz = ParseDouble(frequency_text_);
  const double custom_volts = ParseDouble(amplitude_text_);
  const int custom_ms = ParseInt(duration_text_);
  const auto custom = controller_->checkTone(
      {selected, custom_hz, custom_volts, custom_ms}, preview);
  const bool can_attempt = state.connected && state.supported &&
                           !state.unknown && state.ready && !state.busy;

  playing_ = active_count > 0 || state.stream.active;
  can_stop_ = state.canStop && state.outputLocked;

  const bool has_budget = state.connected && state.supported &&
                          !state.unknown && state.parametersKnown;
  band_context_ = u"PWM 频率的 1/4"_s;
  band_hint_ =
      has_budget
          ? u"低于电流环带宽 %1 Hz 的音会变轻；幅值接近 %2 mV 的音会被 PWM 量化掉。"_s
                .arg(state.bandwidthHz, 0, 'f', 0)
                .arg(state.quantFloorV * 1000, 0, 'f', 0)
          : QString{};
  band_value_ =
      has_budget ? u"100–%1 Hz"_s.arg(state.maxHz, 0, 'f', 0) : u"—"_s;

  const double max_volts = state.maxVolts;
  const double volts = playing_ ? state.activeVolts : custom.totalVolts;
  const double milliamps =
      1000 * (playing_ ? state.activeRippleA : custom.totalRippleA);
  const double ripple_limit = 1000 * state.rippleLimitA;
  volts_context_ =
      has_budget ? (state.idleBudget ? u"空闲相压 75%"_s : u"闭环相压 25%"_s)
                 : QString{};
  ripple_context_ =
      has_budget ? (state.idleBudget ? u"空闲限流 75%"_s : u"过流余量 50%"_s)
                 : QString{};
  volts_value_ =
      has_budget
          ? u"%1 / %2 V"_s.arg(volts, 0, 'f', 2).arg(max_volts, 0, 'f', 2)
          : u"—"_s;
  ripple_value_ = has_budget ? u"%1 / %2 mA"_s.arg(milliamps, 0, 'f', 0)
                                   .arg(ripple_limit, 0, 'f', 0)
                             : u"—"_s;
  std::tie(volts_ratio_, volts_level_) =
      ComputeRatioLevel(has_budget ? volts : 0.0, max_volts);
  std::tie(ripple_ratio_, ripple_level_) =
      ComputeRatioLevel(has_budget ? milliamps : 0.0, ripple_limit);

  // 未连接/全局阻塞时优先校验本地输入语法与基础范围，避免重复弹出连接告警。
  freq_invalid_ =
      custom.code == u"tone_frequency"_s ||
      (!custom.ok && !(custom_hz >= 100.0 &&
                       (state.maxHz <= 0.0 || custom_hz <= state.maxHz)));
  dur_invalid_ =
      custom.code == u"tone_duration"_s ||
      (!custom.ok && !freq_invalid_ && !(custom_ms >= 1 && custom_ms <= 10000));
  amp_invalid_ =
      custom.code == u"tone_voltage"_s || custom.code == u"tone_current"_s ||
      (!custom.ok && !freq_invalid_ && !dur_invalid_ && !(custom_volts > 0.0));
  can_play_tone_ = custom.ok;
  const QString custom_error =
      freq_invalid_  ? u"频率要在 100 Hz 到允许上限之间。"_s
      : dur_invalid_ ? u"时长要在 1 到 10000 ms 之间。"_s
      : amp_invalid_
          ? (custom_volts > 0.0 ? custom.message : u"幅值要大于 0 V。"_s)
          : QString{};
  note_tone_.clear();
  if (state.unknown) {
    // 原因和处理办法由外壳提示条给出。
    note_text_ = u"确认输出状态之前不能播放。"_s;
    note_tone_ = u"danger"_s;
  } else if (state.connected && !state.supported) {
    note_text_ = u"当前固件不支持电机音频，需要先升级固件。"_s;
    note_tone_ = u"danger"_s;
  } else if (!custom_error.isEmpty() && !playing_ && !state.busy) {
    note_text_ = custom_error;
    note_tone_ = u"danger"_s;
  } else if (!state.connected) {
    note_text_ = u"还没有连接板卡，先到设备页连接。"_s;
  } else if (state.busy) {
    note_text_ =
        state.message.isEmpty() ? u"正在等待设备应答。"_s : state.message;
  } else if (!state.ready) {
    note_text_ = state.reason.isEmpty()
                     ? u"设备还没有就绪。"_s
                     : u"设备还没有就绪：%1。"_s.arg(state.reason);
    note_tone_ = u"warn"_s;
  } else if (!state.message.isEmpty()) {
    note_text_ = state.message;
  } else if (state.axisState == u"current" || state.axisState == u"position") {
    note_text_ = u"闭环正在运行，声音叠加在 q 轴电压上。"_s;
  } else if (custom.ok) {
    note_text_ = u"可以播放，估算纹波 %1 mA。"_s.arg(custom.worstRippleA * 1000,
                                                     0, 'f', 0);
  } else {
    note_text_ = custom.message;
    note_tone_ = u"warn"_s;
  }

  command_hint_ = u"指令 tone %1 %2 %3 %4"_s.arg(selected).arg(
      frequency_text_.trimmed(), amplitude_text_.trimmed(),
      duration_text_.trimmed());
  if (!state.lastCommand.isEmpty()) {
    command_hint_ += u"\n最近发出 "_s + state.lastCommand;
  }

  presets_enabled_ = can_attempt;
  scale_keys_.clear();
  eng_presets_.clear();
  for (std::size_t i = 0; i < kFrequencies.size(); ++i) {
    const auto& preset = kFrequencies[i];
    const bool playing =
        !state.unknown &&
        std::any_of(state.channels.begin(), state.channels.end(),
                    [&preset](const auto& ch) {
                      return ch.active &&
                             std::abs(ch.note.hz - preset.hz) < 2.0;
                    });
    if (preset.note) {
      const QString note = QString::fromLatin1(preset.note);
      scale_keys_.append(QVariantMap{
          {u"hz"_s, preset.hz},
          {u"note"_s, note},
          {u"label"_s, u"%1 Hz"_s.arg(preset.hz)},
          {u"playing"_s, playing},
      });
    } else {
      eng_presets_.append(QVariantMap{
          {u"hz"_s, preset.hz},
          {u"label"_s, u"%1 Hz"_s.arg(preset.hz)},
          {u"playing"_s, playing},
      });
    }
  }

  chords_.clear();
  for (std::size_t i = 0; i < kChords.size(); ++i) {
    bool chord_playing = !state.unknown;
    for (int hz : kChords[i].frequencies) {
      if (hz <= 0) {
        continue;
      }
      const bool matched = std::any_of(
          state.channels.begin(), state.channels.end(), [hz](const auto& ch) {
            return ch.active && std::abs(ch.note.hz - hz) < 2.0;
          });
      if (!matched) {
        chord_playing = false;
        break;
      }
    }
    chords_.append(QVariantMap{
        {u"index"_s, static_cast<int>(i)},
        {u"name"_s, QString::fromUtf16(kChords[i].name)},
        {u"playing"_s, chord_playing},
    });
  }

  channel_count_text_ = state.unknown      ? u"状态未知"_s
                        : active_count > 0 ? u"%1 个在响"_s.arg(active_count)
                                           : u"全部空闲"_s;
  channels_.clear();
  for (int i = 0; i < static_cast<int>(state.channels.size()); ++i) {
    const auto& ch = state.channels[i];
    const bool active = ch.active && !state.unknown;
    const bool releasing = ch.releasing && !state.unknown;
    const QString text =
        state.unknown ? u"未知"_s
        : releasing   ? u"%1%2 Hz，正在收尾"_s.arg(NoteName(ch.note.hz))
                            .arg(ch.note.hz, 0, 'f', 0)
        : active      ? u"%1%2 Hz，%3 V"_s.arg(NoteName(ch.note.hz))
                            .arg(ch.note.hz, 0, 'f', 0)
                            .arg(ch.note.volts, 0, 'f', 2)
        : ch.hasNote  ? u"上次 %1 Hz"_s.arg(ch.note.hz, 0, 'f', 0)
                      : u"还没有播放"_s;
    channels_.append(QVariantMap{
        {u"active"_s, active || releasing},
        {u"text"_s, text},
        {u"ripple"_s, active || releasing
                          ? u"%1 mA"_s.arg(ch.rippleA * 1000, 0, 'f', 0)
                          : QString{}},
        {u"canReplay"_s, can_attempt && ch.hasNote},
    });
  }

  // 采样率下拉项组装（含可选测试自定义覆盖采样率）
  QStringList rates;
  rates.append(state.pwmHz >= 4000.0
                   ? u"跟随 PWM (%1 Hz)"_s.arg(
                         static_cast<int>(std::llround(state.pwmHz)))
                   : u"跟随 PWM"_s);
  for (int hz : kFixedAudioRates) {
    rates.append(u"%1 Hz"_s.arg(hz));
  }
  if (audio_rate_override_hz_ > 0) {
    rates.append(u"%1 Hz"_s.arg(audio_rate_override_hz_));
  }
  audio_rate_options_ = std::move(rates);
  audio_rate_index_ = std::clamp(
      audio_rate_index_, 0, static_cast<int>(audio_rate_options_.size()) - 1);

  ToneController::AudioStreamConfig stream_cfg;
  stream_cfg.filePath = audio_file_path_.trimmed();
  stream_cfg.sampleRateHz = resolvedAudioRateHz(state);
  stream_cfg.codec = resolvedCodec();
  stream_cfg.dAxis = (audio_axis_index_ == 1);
  stream_cfg.volts = ParseDouble(audio_volts_text_);
  stream_cfg.minHz = ParseDouble(audio_min_hz_text_);
  const auto stream_check = controller_->checkAudioStream(stream_cfg);
  const auto& st = state.stream;
  audio_supported_ = !state.supported || state.audioStreamSupported;
  audio_active_ = st.active;
  audio_locked_ = st.active || st.preparing;
  audio_play_text_ = st.active      ? u"停止播放"_s
                     : st.preparing ? u"取消准备"_s
                                    : u"播放"_s;
  can_play_audio_ =
      st.active ? state.canStop : (st.preparing ? true : stream_check.ok);
  audio_validation_invalid_ = !audio_locked_ && can_attempt && !stream_check.ok;
  if (st.active) {
    audio_validation_text_ = (st.releasing ? u"正在收尾，估算纹波 %1 mA。"_s
                              : st.priming ? u"正在预缓冲，估算纹波 %1 mA。"_s
                                           : u"正在播放，估算纹波 %1 mA。"_s)
                                 .arg(st.rippleA * 1000.0, 0, 'f', 0);
  } else if (st.preparing) {
    audio_validation_text_ = u"正在解码和重采样…"_s;
  } else if (audio_validation_invalid_) {
    audio_validation_text_ = stream_check.message;
  } else if (stream_check.ok) {
    audio_validation_text_ = u"可以播放，估算纹波 %1 mA。"_s.arg(
        stream_check.worstRippleA * 1000.0, 0, 'f', 0);
  } else {
    audio_validation_text_.clear();
  }
  const bool check_fields = !audio_locked_ && can_attempt;
  audio_rate_invalid_ =
      check_fields && (stream_check.code == u"audio_sample_rate"_s ||
                       stream_check.code == u"audio_bandwidth"_s);
  audio_codec_invalid_ =
      check_fields && (stream_check.code == u"audio_bandwidth"_s);
  audio_volts_invalid_ =
      check_fields && (stream_check.code == u"tone_voltage"_s ||
                       stream_check.code == u"tone_current"_s);
  audio_min_hz_invalid_ =
      check_fields && (stream_check.code == u"audio_frequency"_s);

  melodies_.clear();
  for (std::size_t i = 0; i < kMelodies.size(); ++i) {
    const QString id = QString::fromUtf16(kMelodies[i].id);
    const auto check = controller_->checkMelody(id, custom_volts, preview);
    const bool playing = !state.unknown && state.melodyId == id;
    const auto sequence = ToneController::melodyNotes(id);
    int total_ms = 0;
    QVariantList notes;
    for (int n = 0; n < sequence.size(); ++n) {
      notes.append(QVariantMap{
          {u"startMs"_s, total_ms},
          {u"hz"_s, sequence[n].hz},
          {u"durationMs"_s, sequence[n].durationMs},
          {u"playing"_s, playing && state.melodyStep == n},
      });
      total_ms += sequence[n].durationMs;
    }
    const bool invalid = can_attempt && !check.ok;
    melodies_.append(QVariantMap{
        {u"id"_s, id},
        {u"name"_s, QString::fromUtf16(kMelodies[i].name)},
        {u"notes"_s, notes},
        {u"playing"_s, playing},
        {u"enabled"_s, can_attempt && state.melodySupported},
        {u"text"_s,
         invalid ? check.message
                 : u"%1 个音，%2 ms"_s.arg(sequence.size()).arg(total_ms) +
                       (can_attempt ? u"，%1 mA"_s.arg(
                                          check.worstRippleA * 1000, 0, 'f', 0)
                                    : QString{})},
        {u"invalid"_s, invalid},
    });
  }

  updateProgressFields(state);
  emit stateChanged();
  emit progressChanged();
}
