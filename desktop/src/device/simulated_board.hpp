/** @file simulated_board.hpp
 *  @brief 工作台离线演练模拟板卡，封装参数、标定表、音频流与固件应答仿真。
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <array>
#include <cstdint>

#include "communication/audio_stream_wire.h"

namespace device {

/** 模拟已标定板卡的 RAM/Flash、急停锁存、单音与实时音频流缓冲状态。
 *  仅由工作台所属线程调用；时间戳 nowMs 须来自同一单调时钟。
 */
class SimulatedBoard final {
 public:
  /** 初始化默认已校准参数与两张零值补偿表（若尚未初始化）。 */
  void ensureInitialized();
  /** 重置运行时发声与音频流缓冲状态，保留 RAM/Flash 参数与急停锁存。 */
  void resetRuntime();

  bool audioActive() const { return audio_.active; }
  bool toneActive(qint64 nowMs) const;

  QJsonObject snapshot() const;
  QJsonObject savedSnapshot() const { return flash_; }
  bool rebootFromFlash();
  QJsonObject reply(const QString& action, qint64 nowMs) const;

  void setEmergencyStop(bool latched);
  void setPositionReferenceValid(bool valid) { reference_valid_ = valid; }
  void applyParameters(const QJsonObject& values);
  void applyAction(const QString& task, const QJsonObject& options);

  /** 处理模拟板卡单音或音频流控制命令，返回固件风格 JSON 应答。 */
  QJsonObject handleToneCommand(const QString& command, qint64 nowMs);
  /** 解码并写入一帧 ! 音频流数据帧；未处于模拟流态或解码失败返回 false。
   *  shouldStartTimer 为真时调用方应确保周期推进定时器处于运行态。
   */
  bool ingestAudioFrame(const QByteArray& frame, qint64 nowMs,
                        bool& shouldStartTimer);
  /** 推进模拟音频消费；返回 true 表示已生成反馈帧 out，stopped
   * 为真表示应停止定时器。 */
  bool stepAudio(qint64 nowMs, AudioFeedback& out, bool& stopped);

 private:
  struct ToneSlot {
    double hz = 0.0;
    double volts = 0.0;
    qint64 ends_at = 0;
  };
  struct AudioState {
    bool active = false;
    bool d_axis = false;
    double sample_hz = 16000.0;
    double volts = 0.0;
    double min_hz = 150.0;
    double buffered = 0.0;
    qint64 last_tick_ms = 0;
    std::uint16_t last_seq = 0;
    std::uint16_t rx_packets = 0;
    std::uint16_t underruns = 0;
    std::uint16_t drops = 0;
    bool started_playing = false;
    bool in_underrun = false;
    bool eof_received = false;
  };

  /** 把已播样本结算到 nowMs；播完末帧并停播时返回 true。 */
  bool consumeAudio(qint64 nowMs);

  bool initialized_ = false;
  QJsonObject parameters_;
  QJsonObject tables_;
  QJsonObject flash_;
  bool estop_ = false;
  bool reference_valid_ = true;
  std::array<ToneSlot, 4> tones_{};
  AudioState audio_{};
};

}  // namespace device
