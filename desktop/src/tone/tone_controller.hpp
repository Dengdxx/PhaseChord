/** @file tone_controller.hpp
 *  @brief 工作台音频预检、异步指令和停音核对。
 */

#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <array>
#include <atomic>
#include <memory>

#include "audio/audio_processor.hpp"

class QThread;
class SerialSession;

/** 在 SerialSession 所在线程管理音频请求，session 必须在控制器析构前保持有效。
 *  通道及旋律进度按受理回执推算，实板音频活动以状态读回核对。
 */
class ToneController : public QObject {
  Q_OBJECT

 public:
  struct Note {
    int channel = 0;  // -1 自动选择首个空闲通道，全部占用时选择 0。
    double hz = 1000;
    double volts = 0.30;
    int durationMs = 500;
  };

  struct Check {
    bool ok = false;
    QString code;
    QString message;
    double totalVolts = 0;
    double totalRippleA = 0;
    double worstRippleA = 0;
  };

  struct Channel {
    Note note;
    int remainingMs = 0;
    double rippleA = 0;
    double budgetVolts = 0;
    bool active = false;
    bool releasing = false;
    bool hasNote = false;
  };

  struct AudioStreamConfig {
    QString filePath;
    double volts = 0.25;
    int sampleRateHz = 16000;
    bool dAxis = false;
    double minHz = 180.0;
    AudioCodec codec = AUDIO_CODEC_IMA_ADPCM;
    bool rlPreEmphasis = true;
  };

  struct AudioStreamSnapshot {
    bool active = false;
    bool preparing = false;
    bool priming = false;
    bool playing = false;
    bool releasing = false;
    bool draining = false;
    bool dAxis = false;
    bool thermalLimited = false;
    bool voltageLimited = false;
    QString fileName;
    double totalDurationS = 0.0;
    double elapsedS = 0.0;
    int sampleRateHz = 16000;
    AudioCodec codec = AUDIO_CODEC_IMA_ADPCM;
    double streamVolts = 0.0;
    double minHz = 150.0;
    double rippleA = 0.0;
    double thermalScale = 1.0;
    int bufferedSamples = 0;
    int capacitySamples = 1024;
    int rxPackets = 0;
    int underruns = 0;
    int drops = 0;
  };

  struct Snapshot {
    bool connected = false;
    bool supported = false;
    bool audioStreamSupported = false;
    bool ready = false;
    bool busy = false;
    bool unknown = false;
    bool melodySupported = false;
    bool can = false;
    bool simulated = false;
    bool parametersKnown = false;
    bool canStop = false;
    bool reportedActive = false;
    bool outputLocked = false;
    bool localOutputLocked = false;
    QString axisState;
    QString reason;
    QString message;
    QString lastCommand;
    QString melodyId;
    int melodyStep = -1;
    double maxHz = 0;
    double pwmHz = 0;
    double bandwidthHz = 0;
    bool idleBudget = false;
    double maxVolts = 0;
    double rippleLimitA = 0;
    double quantFloorV = 0;
    double electricalHz = 0;
    std::array<Channel, 4> channels;
    double activeVolts = 0;
    double activeRippleA = 0;
    AudioStreamSnapshot stream;
  };

  explicit ToneController(SerialSession* session, QObject* parent = nullptr);
  ~ToneController() override;

  struct Preview {
    Snapshot state;
    Check readiness;
  };

  /** 更新当前设备的读回值，空对象表示该项本次没有读回。 */
  void updateDevice(const QJsonObject& info, const QJsonObject& status,
                    const QJsonObject& ready,
                    const QJsonObject& parameters = {});
  /** 同步连接来源或目标切换，作废旧目标的参数与通道估算。 */
  void deviceChanged();
  /** 同一会话的外部急停/主动停轴发出后标记待核对，取消未提交的和弦音符。 */
  void externalStop();
  /** 写出急停并安排只读核对。仅写出成功时返回 true。 */
  bool emergencyStop();
  /** 独占控制或外部输出未知时阻止新音频请求。 */
  void setExternalBlocked(bool blocked);

  /** 读取本地估算、活动标志和当前连接可用的命令。 */
  Snapshot snapshot() const;
  /** 为一次界面刷新计算快照和公共预检；下次刷新须重新读取以更新倒计时和预算。
   */
  Preview preview() const;
  /** 使用同一设备快照计算请求受理前提，设备会在执行时再次检查。 */
  Check checkTone(Note note) const;
  Check checkChord(const QList<Note>& notes) const;
  Check checkMelody(const QString& id, double volts) const;
  /** 校验长音频流解码与发送的控制器预算和参数边界。 */
  Check checkAudioStream(const AudioStreamConfig& config) const;
  /** 使用本次 preview 复用公共预算；仅供显示，发送命令时仍重新预检。
   * 不满足受理前提时返回带拒绝原因的 Check。
   */
  Check checkTone(Note note, const Preview& preview) const;
  Check checkMelody(const QString& id, double volts,
                    const Preview& preview) const;
  /** 返回内置音符用于显示，未知序列返回空列表。 */
  static QList<Note> melodyNotes(const QString& id);

  /** 通过预检后发送单音，失败或受理后通过 changed 通知界面。 */
  void playTone(Note note);
  /** 整组预检通过后，等待每个音受理才提交下一个。 */
  void playChord(const QList<Note>& notes);
  /** 预检每个音符后请求固件播放内置序列。 */
  void playMelody(const QString& id, double volts);
  /** 预处理音频文件并发送 audio start，受理后按 @ 水位闭环喂帧。 */
  bool startAudioStream(const AudioStreamConfig& config);
  /** 平滑停止当前实时音频流。 */
  void stopAudioStream();
  /** 取消剩余和弦并请求所有通道释放，随后查询状态。 */
  void stop();
  /** 查询音频状态与就绪条件，静音读回可解除当前目标的未知锁。 */
  void reconcile();

 signals:
  void changed();
  /** 仅单音倒计时或流缓冲/进度变化、控制与状态结构未变时发出，避免整页重建。 */
  void progressChanged();

 private:
  enum class Request { None, Note, Melody, Stop, AudioStart, AudioStop };
  struct TrackedChannel {
    Channel channel;
    qint64 endsAt = 0;
    double transitionVolts = 0;
    qint64 transitionUntil = 0;
  };

  Check preflight(const Snapshot& snap) const;
  Check evaluate(const Snapshot& snap, Note note) const;
  static int resolveChannel(const Snapshot& snap, int preferred);
  double estimate(double hz, double volts, double electricalHz) const;
  void sendNext();
  void submit(Request request, const QString& command);
  void finished(bool received, const QJsonObject& result, const QString& error);
  void readReply(const QString& action, const QJsonObject& object);
  void readInfo(const QJsonObject& object);
  void readStatus(const QJsonObject& object);
  QString currentBoardKey() const;
  void markUnknown(const QString& message);
  void clearPlayback();
  void advance();
  void showCheck(const Check& result);
  void onAudioFeedback(const AudioFeedback& feedback);
  void pumpAudioFrames();
  void stopLocalAudioStream();
  void cancelAudioStreamPrep(const QString& message = {});
  void submitPreparedAudioStream(
      const AudioStreamConfig& config,
      std::shared_ptr<const phasechord::audio::AudioStreamPacketizer>
          packetizer);
  void emitFullChanged();
  void emitStateOrProgress(const Snapshot& snap);

  struct ChannelStateKey {
    bool active = false;
    bool releasing = false;
    bool hasNote = false;
    int channel = 0;
    double hz = 0.0;
    double volts = 0.0;
    int durationMs = 0;
    double rippleA = 0.0;
    double budgetVolts = 0.0;

    bool operator==(const ChannelStateKey& other) const {
      return active == other.active && releasing == other.releasing &&
             hasNote == other.hasNote && channel == other.channel &&
             hz == other.hz && volts == other.volts &&
             durationMs == other.durationMs && rippleA == other.rippleA &&
             budgetVolts == other.budgetVolts;
    }
  };

  struct StreamStateKey {
    bool active = false;
    bool preparing = false;
    bool priming = false;
    bool playing = false;
    bool releasing = false;
    bool draining = false;
    bool dAxis = false;
    bool thermalLimited = false;
    bool voltageLimited = false;
    QString fileName;
    double totalDurationS = 0.0;
    int sampleRateHz = 16000;
    AudioCodec codec = AUDIO_CODEC_IMA_ADPCM;
    double streamVolts = 0.0;
    double minHz = 150.0;
    double rippleA = 0.0;
    int underruns = 0;
    int drops = 0;

    bool operator==(const StreamStateKey& other) const {
      return active == other.active && preparing == other.preparing &&
             priming == other.priming && playing == other.playing &&
             releasing == other.releasing && draining == other.draining &&
             dAxis == other.dAxis && thermalLimited == other.thermalLimited &&
             voltageLimited == other.voltageLimited &&
             fileName == other.fileName &&
             totalDurationS == other.totalDurationS &&
             sampleRateHz == other.sampleRateHz && codec == other.codec &&
             streamVolts == other.streamVolts && minHz == other.minHz &&
             rippleA == other.rippleA && underruns == other.underruns &&
             drops == other.drops;
    }
  };

  struct UiStateKey {
    bool connected = false;
    bool supported = false;
    bool audioStreamSupported = false;
    bool ready = false;
    bool busy = false;
    bool unknown = false;
    bool melodySupported = false;
    bool can = false;
    bool simulated = false;
    bool parametersKnown = false;
    bool canStop = false;
    bool reportedActive = false;
    bool outputLocked = false;
    bool localOutputLocked = false;
    QString axisState;
    QString reason;
    QString message;
    QString lastCommand;
    QString melodyId;
    int melodyStep = -1;
    double maxHz = 0.0;
    double pwmHz = 0.0;
    double bandwidthHz = 0.0;
    bool idleBudget = false;
    double maxVolts = 0.0;
    double rippleLimitA = 0.0;
    double quantFloorV = 0.0;
    double electricalHz = 0.0;
    std::array<ChannelStateKey, 4> channels{};
    double activeVolts = 0.0;
    double activeRippleA = 0.0;
    StreamStateKey stream{};

    bool operator==(const UiStateKey& other) const {
      return connected == other.connected && supported == other.supported &&
             audioStreamSupported == other.audioStreamSupported &&
             ready == other.ready && busy == other.busy &&
             unknown == other.unknown &&
             melodySupported == other.melodySupported && can == other.can &&
             simulated == other.simulated &&
             parametersKnown == other.parametersKnown &&
             canStop == other.canStop &&
             reportedActive == other.reportedActive &&
             outputLocked == other.outputLocked &&
             localOutputLocked == other.localOutputLocked &&
             axisState == other.axisState && reason == other.reason &&
             message == other.message && lastCommand == other.lastCommand &&
             melodyId == other.melodyId && melodyStep == other.melodyStep &&
             maxHz == other.maxHz && pwmHz == other.pwmHz &&
             bandwidthHz == other.bandwidthHz &&
             idleBudget == other.idleBudget && maxVolts == other.maxVolts &&
             rippleLimitA == other.rippleLimitA &&
             quantFloorV == other.quantFloorV &&
             electricalHz == other.electricalHz && channels == other.channels &&
             activeVolts == other.activeVolts &&
             activeRippleA == other.activeRippleA && stream == other.stream;
    }
  };

  static UiStateKey makeUiStateKey(const Snapshot& snap);

  struct StreamCacheKey {
    QString filePath;
    qint64 fileSize = -1;
    qint64 lastModifiedMs = -1;
    int sampleRateHz = 0;
    double pwmHz = 0.0;
    double minHz = 0.0;
    bool rlPreEmphasis = true;
    double phaseResistanceOhm = 0.0;
    double phaseInductanceH = 0.0;
    double currentBandwidthHz = 0.0;
    AudioCodec codec = AUDIO_CODEC_IMA_ADPCM;

    bool operator==(const StreamCacheKey& other) const {
      return filePath == other.filePath && fileSize == other.fileSize &&
             lastModifiedMs == other.lastModifiedMs &&
             sampleRateHz == other.sampleRateHz && pwmHz == other.pwmHz &&
             minHz == other.minHz && rlPreEmphasis == other.rlPreEmphasis &&
             phaseResistanceOhm == other.phaseResistanceOhm &&
             phaseInductanceH == other.phaseInductanceH &&
             currentBandwidthHz == other.currentBandwidthHz &&
             codec == other.codec;
    }
  };

  SerialSession* session_;
  QElapsedTimer clock_;
  QTimer timer_;
  QString target_;
  QSet<QString> unknownBoards_;
  bool unidentifiedOutput_ = false;
  bool lostUnidentifiedOutput_ = false;
  bool identityReadForStatus_ = false;
  bool verifiedQuiet_ = false;
  QJsonObject info_;
  QJsonObject status_;
  QJsonObject ready_;
  QJsonObject parameters_;
  std::array<TrackedChannel, 4> tracks_;
  QList<Note> queuedNotes_;
  int groupSize_ = 0;
  int accepted_ = 0;
  Note pendingNote_;
  Request pending_ = Request::None;
  bool stopQueued_ = false;
  bool verifyQueued_ = false;
  bool verifying_ = false;
  bool confirmingStop_ = false;
  bool awaitingPlaybackStatus_ = false;
  qint64 nextPoll_ = 0;
  bool superseded_ = false;
  bool externallyBlocked_ = false;
  bool discardStatusUntilQuery_ = false;
  QString pendingMelody_;
  QString melody_;
  QList<Note> melodyNotes_;
  qint64 melodyStart_ = 0;
  QString message_;
  QString lastCommand_;
  QTimer audioPumpTimer_;
  bool streamActive_ = false;
  bool streamSending_ = false;
  bool streamStopQueued_ = false;
  bool streamPreparing_ = false;
  quint64 streamPrepGeneration_ = 0;
  std::shared_ptr<std::atomic<bool>> streamPrepCancel_;
  QList<QThread*> streamPrepThreads_;
  StreamCacheKey streamCacheKey_{};
  std::shared_ptr<const phasechord::audio::AudioStreamPacketizer>
      streamCachePacketizer_{};
  bool hasStreamCache_ = false;
  AudioStreamConfig streamConfig_{};
  std::shared_ptr<const phasechord::audio::AudioStreamPacketizer>
      streamPacketizer_{};
  bool hasUiStateKey_ = false;
  UiStateKey lastUiStateKey_{};
  std::size_t streamNextFrame_ = 0;
  std::size_t streamAckedFrame_ = 0;
  std::size_t streamAckedSamples_ = 0;
  qint64 streamLastFeedbackMs_ = 0;
  qint64 streamDrainDeadlineMs_ = 0;
  qint64 streamLastUiEmitMs_ = 0;
  int streamCapacitySamples_ = 1024;
  AudioFeedback streamFeedback_{};
  bool streamHasFeedback_ = false;
};
