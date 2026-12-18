/** @file tone_view_model.hpp
 *  @brief 电机音频页面的 QML 视图模型，隔离高频进度刷新与全量控制状态更新。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <array>

#include "tone/tone_controller.hpp"

/** @brief 驱动 TonePage.qml 的音频预检、快捷键区、4
 * 通道监视与实时长音频流控制。 */
class ToneViewModel final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

  // 头部能力、就绪与安全横幅
  Q_PROPERTY(QString capabilityBadge READ capabilityBadge NOTIFY stateChanged)
  Q_PROPERTY(QString readinessText READ readinessText NOTIFY stateChanged)
  Q_PROPERTY(bool canStop READ canStop NOTIFY stateChanged)
  Q_PROPERTY(bool canEmergencyStop READ canEmergencyStop NOTIFY stateChanged)
  Q_PROPERTY(QString bannerMessage READ bannerMessage NOTIFY stateChanged)
  Q_PROPERTY(bool bannerVisible READ bannerVisible NOTIFY stateChanged)
  Q_PROPERTY(bool bannerDanger READ bannerDanger NOTIFY stateChanged)
  Q_PROPERTY(bool recoverVisible READ recoverVisible NOTIFY stateChanged)

  // 安全预算条（频段 / 相压 / 纹波）
  Q_PROPERTY(QString bandValue READ bandValue NOTIFY stateChanged)
  Q_PROPERTY(QString bandContext READ bandContext NOTIFY stateChanged)
  Q_PROPERTY(QString bandHint READ bandHint NOTIFY stateChanged)
  Q_PROPERTY(QString voltsValue READ voltsValue NOTIFY stateChanged)
  Q_PROPERTY(QString voltsContext READ voltsContext NOTIFY stateChanged)
  Q_PROPERTY(double voltsRatio READ voltsRatio NOTIFY stateChanged)
  Q_PROPERTY(QString voltsLevel READ voltsLevel NOTIFY stateChanged)
  Q_PROPERTY(QString rippleValue READ rippleValue NOTIFY stateChanged)
  Q_PROPERTY(QString rippleContext READ rippleContext NOTIFY stateChanged)
  Q_PROPERTY(double rippleRatio READ rippleRatio NOTIFY stateChanged)
  Q_PROPERTY(QString rippleLevel READ rippleLevel NOTIFY stateChanged)

  // 单音输入与预检
  Q_PROPERTY(QStringList channelOptions READ channelOptions CONSTANT)
  Q_PROPERTY(int selectedChannelIndex READ selectedChannelIndex WRITE
                 setSelectedChannelIndex NOTIFY stateChanged)
  Q_PROPERTY(QString frequencyText READ frequencyText WRITE setFrequencyText
                 NOTIFY stateChanged)
  Q_PROPERTY(QString amplitudeText READ amplitudeText WRITE setAmplitudeText
                 NOTIFY stateChanged)
  Q_PROPERTY(QString durationText READ durationText WRITE setDurationText NOTIFY
                 stateChanged)
  Q_PROPERTY(bool freqInvalid READ freqInvalid NOTIFY stateChanged)
  Q_PROPERTY(bool ampInvalid READ ampInvalid NOTIFY stateChanged)
  Q_PROPERTY(bool durInvalid READ durInvalid NOTIFY stateChanged)
  Q_PROPERTY(bool canPlayTone READ canPlayTone NOTIFY stateChanged)
  Q_PROPERTY(QString validationText READ validationText NOTIFY stateChanged)
  Q_PROPERTY(bool validationInvalid READ validationInvalid NOTIFY stateChanged)
  Q_PROPERTY(QString commandPreview READ commandPreview NOTIFY stateChanged)

  // 快捷音阶、工程频点、多音和弦与 4 通道结构信息
  Q_PROPERTY(QVariantList scaleKeys READ scaleKeys NOTIFY stateChanged)
  Q_PROPERTY(QVariantList engPresets READ engPresets NOTIFY stateChanged)
  Q_PROPERTY(QVariantList chords READ chords NOTIFY stateChanged)
  Q_PROPERTY(bool presetsEnabled READ presetsEnabled NOTIFY stateChanged)
  Q_PROPERTY(QString channelCountText READ channelCountText NOTIFY stateChanged)
  Q_PROPERTY(QVariantList channels READ channels NOTIFY stateChanged)

  // 实时长音频流配置与验证
  Q_PROPERTY(bool audioLocked READ audioLocked NOTIFY stateChanged)
  Q_PROPERTY(QString audioFilePath READ audioFilePath WRITE setAudioFilePath
                 NOTIFY stateChanged)
  Q_PROPERTY(
      QStringList audioRateOptions READ audioRateOptions NOTIFY stateChanged)
  Q_PROPERTY(int audioRateIndex READ audioRateIndex WRITE setAudioRateIndex
                 NOTIFY stateChanged)
  Q_PROPERTY(bool audioRateInvalid READ audioRateInvalid NOTIFY stateChanged)
  Q_PROPERTY(QStringList audioCodecOptions READ audioCodecOptions CONSTANT)
  Q_PROPERTY(int audioCodecIndex READ audioCodecIndex WRITE setAudioCodecIndex
                 NOTIFY stateChanged)
  Q_PROPERTY(bool audioCodecInvalid READ audioCodecInvalid NOTIFY stateChanged)
  Q_PROPERTY(QStringList audioAxisOptions READ audioAxisOptions CONSTANT)
  Q_PROPERTY(int audioAxisIndex READ audioAxisIndex WRITE setAudioAxisIndex
                 NOTIFY stateChanged)
  Q_PROPERTY(QString audioVoltsText READ audioVoltsText WRITE setAudioVoltsText
                 NOTIFY stateChanged)
  Q_PROPERTY(bool audioVoltsInvalid READ audioVoltsInvalid NOTIFY stateChanged)
  Q_PROPERTY(QString audioMinHzText READ audioMinHzText WRITE setAudioMinHzText
                 NOTIFY stateChanged)
  Q_PROPERTY(bool audioMinHzInvalid READ audioMinHzInvalid NOTIFY stateChanged)
  Q_PROPERTY(QString audioPlayText READ audioPlayText NOTIFY stateChanged)
  Q_PROPERTY(bool canPlayAudio READ canPlayAudio NOTIFY stateChanged)
  Q_PROPERTY(
      QString audioValidationText READ audioValidationText NOTIFY stateChanged)
  Q_PROPERTY(bool audioValidationInvalid READ audioValidationInvalid NOTIFY
                 stateChanged)

  // 提示音旋律与底部链路状态
  Q_PROPERTY(QVariantList melodies READ melodies NOTIFY stateChanged)
  Q_PROPERTY(QString axisStateText READ axisStateText NOTIFY stateChanged)
  Q_PROPERTY(QString lastCommandText READ lastCommandText NOTIFY stateChanged)
  Q_PROPERTY(QString feedbackText READ feedbackText NOTIFY stateChanged)
  Q_PROPERTY(bool feedbackInvalid READ feedbackInvalid NOTIFY stateChanged)

  // 高频轻量进度属性（独立通知，不重建列表委托与表单控件）
  Q_PROPERTY(
      QVariantList channelProgress READ channelProgress NOTIFY progressChanged)
  Q_PROPERTY(
      double audioProgressRatio READ audioProgressRatio NOTIFY progressChanged)
  Q_PROPERTY(QString audioTimeText READ audioTimeText NOTIFY progressChanged)
  Q_PROPERTY(
      double audioBufferRatio READ audioBufferRatio NOTIFY progressChanged)
  Q_PROPERTY(
      QString audioBufferLevel READ audioBufferLevel NOTIFY progressChanged)
  Q_PROPERTY(
      QString audioTelemetryText READ audioTelemetryText NOTIFY progressChanged)

 public:
  /** controller 由工作台持有，生命周期须覆盖本视图模型。 */
  explicit ToneViewModel(ToneController* controller, QObject* parent = nullptr);

  ToneController* controller() const { return controller_; }

  /** 设置页面可见活跃状态；回到活跃状态时立即重算并刷新视图属性。 */
  Q_INVOKABLE void setActive(bool active);
  Q_INVOKABLE void refresh();

  QString capabilityBadge() const { return capability_badge_; }
  QString readinessText() const { return readiness_text_; }
  bool canStop() const { return can_stop_; }
  bool canEmergencyStop() const { return can_emergency_stop_; }
  QString bannerMessage() const { return banner_message_; }
  bool bannerVisible() const { return !banner_message_.isEmpty(); }
  bool bannerDanger() const { return banner_danger_; }
  bool recoverVisible() const { return recover_visible_; }

  QString bandValue() const { return band_value_; }
  QString bandContext() const { return band_context_; }
  QString bandHint() const { return band_hint_; }
  QString voltsValue() const { return volts_value_; }
  QString voltsContext() const { return volts_context_; }
  double voltsRatio() const { return volts_ratio_; }
  QString voltsLevel() const { return volts_level_; }
  QString rippleValue() const { return ripple_value_; }
  QString rippleContext() const { return ripple_context_; }
  double rippleRatio() const { return ripple_ratio_; }
  QString rippleLevel() const { return ripple_level_; }

  QStringList channelOptions() const;
  int selectedChannelIndex() const { return selected_channel_index_; }
  void setSelectedChannelIndex(int index);

  QString frequencyText() const { return frequency_text_; }
  void setFrequencyText(const QString& text);
  QString amplitudeText() const { return amplitude_text_; }
  void setAmplitudeText(const QString& text);
  QString durationText() const { return duration_text_; }
  void setDurationText(const QString& text);

  bool freqInvalid() const { return freq_invalid_; }
  bool ampInvalid() const { return amp_invalid_; }
  bool durInvalid() const { return dur_invalid_; }
  bool canPlayTone() const { return can_play_tone_; }
  QString validationText() const { return validation_text_; }
  bool validationInvalid() const { return validation_invalid_; }
  QString commandPreview() const { return command_preview_; }

  QVariantList scaleKeys() const { return scale_keys_; }
  QVariantList engPresets() const { return eng_presets_; }
  QVariantList chords() const { return chords_; }
  bool presetsEnabled() const { return presets_enabled_; }
  QString channelCountText() const { return channel_count_text_; }
  QVariantList channels() const { return channels_; }

  bool audioLocked() const { return audio_locked_; }
  QString audioFilePath() const { return audio_file_path_; }
  void setAudioFilePath(const QString& path);
  Q_INVOKABLE void setAudioFileUrl(const QUrl& url);

  QStringList audioRateOptions() const { return audio_rate_options_; }
  int audioRateIndex() const { return audio_rate_index_; }
  void setAudioRateIndex(int index);
  /** 注入或清除自定义测试采样率；hz <= 0 时清除覆盖并切回跟随 PWM。 */
  Q_INVOKABLE void setAudioRateOverrideHz(int hz);
  bool audioRateInvalid() const { return audio_rate_invalid_; }

  QStringList audioCodecOptions() const;
  int audioCodecIndex() const { return audio_codec_index_; }
  void setAudioCodecIndex(int index);
  bool audioCodecInvalid() const { return audio_codec_invalid_; }

  QStringList audioAxisOptions() const;
  int audioAxisIndex() const { return audio_axis_index_; }
  void setAudioAxisIndex(int index);

  QString audioVoltsText() const { return audio_volts_text_; }
  void setAudioVoltsText(const QString& text);
  bool audioVoltsInvalid() const { return audio_volts_invalid_; }

  QString audioMinHzText() const { return audio_min_hz_text_; }
  void setAudioMinHzText(const QString& text);
  bool audioMinHzInvalid() const { return audio_min_hz_invalid_; }

  QString audioPlayText() const { return audio_play_text_; }
  bool canPlayAudio() const { return can_play_audio_; }
  QString audioValidationText() const { return audio_validation_text_; }
  bool audioValidationInvalid() const { return audio_validation_invalid_; }

  QVariantList melodies() const { return melodies_; }
  QString axisStateText() const { return axis_state_text_; }
  QString lastCommandText() const { return last_command_text_; }
  QString feedbackText() const { return feedback_text_; }
  bool feedbackInvalid() const { return feedback_invalid_; }

  QVariantList channelProgress() const { return channel_progress_; }
  double audioProgressRatio() const { return audio_progress_ratio_; }
  QString audioTimeText() const { return audio_time_text_; }
  double audioBufferRatio() const { return audio_buffer_ratio_; }
  QString audioBufferLevel() const { return audio_buffer_level_; }
  QString audioTelemetryText() const { return audio_telemetry_text_; }

  Q_INVOKABLE void playCustomTone();
  Q_INVOKABLE void playPresetFrequency(int hz);
  Q_INVOKABLE void playChord(int chord_index);
  Q_INVOKABLE void replayChannel(int channel_index);
  Q_INVOKABLE void playMelody(const QString& id);
  Q_INVOKABLE void toggleAudioStream();
  Q_INVOKABLE void stopTone();
  Q_INVOKABLE void requestEmergencyStop();
  Q_INVOKABLE void requestRecovery();

 signals:
  void stateChanged();
  void progressChanged();
  void emergencyStopRequested();
  void recoveryRequested();

 private:
  int resolvedChannel(const ToneController::Snapshot& state) const;
  int resolvedAudioRateHz(const ToneController::Snapshot& state) const;
  AudioCodec resolvedCodec() const;
  void updateProgressFields(const ToneController::Snapshot& state);
  void refreshProgress();

  ToneController* controller_ = nullptr;
  bool active_ = true;

  int selected_channel_index_ = 0;  // 0=自动(-1), 1..4=CH0..CH3
  QString frequency_text_{QStringLiteral("1000")};
  QString amplitude_text_{QStringLiteral("0.30")};
  QString duration_text_{QStringLiteral("500")};

  QString audio_file_path_;
  QStringList audio_rate_options_;
  int audio_rate_index_ = 0;
  int audio_rate_override_hz_ = 0;
  int audio_codec_index_ = 0;  // 0=ADPCM, 1=PCM8, 2=PCM16
  int audio_axis_index_ = 0;   // 0=q 轴, 1=d 轴
  QString audio_volts_text_{QStringLiteral("0.80")};
  QString audio_min_hz_text_{QStringLiteral("180")};

  QString capability_badge_;
  QString readiness_text_;
  bool can_stop_ = false;
  bool can_emergency_stop_ = false;
  QString banner_message_;
  bool banner_danger_ = false;
  bool recover_visible_ = false;

  QString band_value_;
  QString band_context_;
  QString band_hint_;
  QString volts_value_;
  QString volts_context_;
  double volts_ratio_ = 0.0;
  QString volts_level_{QStringLiteral("ok")};
  QString ripple_value_;
  QString ripple_context_;
  double ripple_ratio_ = 0.0;
  QString ripple_level_{QStringLiteral("ok")};

  bool freq_invalid_ = false;
  bool amp_invalid_ = false;
  bool dur_invalid_ = false;
  bool can_play_tone_ = false;
  QString validation_text_;
  bool validation_invalid_ = false;
  QString command_preview_;

  QVariantList scale_keys_;
  QVariantList eng_presets_;
  QVariantList chords_;
  bool presets_enabled_ = false;
  QString channel_count_text_;
  QVariantList channels_;

  bool audio_locked_ = false;
  bool audio_rate_invalid_ = false;
  bool audio_codec_invalid_ = false;
  bool audio_volts_invalid_ = false;
  bool audio_min_hz_invalid_ = false;
  QString audio_play_text_{QStringLiteral("播放音频")};
  bool can_play_audio_ = false;
  QString audio_validation_text_;
  bool audio_validation_invalid_ = false;

  QVariantList melodies_;
  QString axis_state_text_{QStringLiteral("—")};
  QString last_command_text_{QStringLiteral("—")};
  QString feedback_text_;
  bool feedback_invalid_ = false;

  QVariantList channel_progress_;
  double audio_progress_ratio_ = 0.0;
  QString audio_time_text_{QStringLiteral("0.0 / 0.0 s")};
  double audio_buffer_ratio_ = 0.0;
  QString audio_buffer_level_{QStringLiteral("ok")};
  QString audio_telemetry_text_{
      QStringLiteral("缓冲 0/1024 · 欠载 0 · 丢包 0 · 热限 100%")};
};
