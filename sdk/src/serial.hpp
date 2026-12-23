/** @file serial.hpp
 *  @brief 经串口控制一根轴：端口收发、回执与命令的对应和失步后的对齐。
 */
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

#include "axis.hpp"
#include "bus.hpp"
#include "communication/serial_line.hpp"

namespace phasechord::sdk_core {

class SerialAxis;

/** 一个串口接一块板，因此总线上只有一根轴。 */
class SerialBus final : public Bus {
 public:
  /** 打开端口并设为 921600 8N1 原始模式，返回可交给构造函数的非阻塞描述符，
   *  失败时为 errno。 */
  static std::expected<int, int> open(const char* path) noexcept;

  explicit SerialBus(int fd) noexcept : Bus(fd) {}

  phasechord_status poll(std::chrono::nanoseconds timeout) noexcept override;
  int createAxis(std::uint8_t node, Axis*& out) noexcept override;
  void detach(const SerialAxis& axis) noexcept;
  bool linkDown() const noexcept { return link_down_; }

  /** 写出一整行，含换行，不阻塞。发送缓冲放不下时返回 BUSY；已写出的半行会与
   *  下一行连在一起，由固件拒绝。 */
  phasechord_status send(std::string_view line) noexcept;
  /** 同 send()，但会写完整行，发送缓冲持续占满约 100 ms 才放弃。异步信号安全，
   *  可与 send() 并发。 */
  phasechord_status sendUrgent(std::string_view line) const noexcept;

 private:
  SerialAxis* axis_ = nullptr;
  bool link_down_ = false;
  SerialLineParser lines_;
};

/** 固件按接收顺序逐条回复，回执不带序号，因此按发送顺序认领。
 *
 *  回执丢失后用“标记”对齐：发一条 get，它的回执带着键名，可以从回执流里认出，
 *  排在它之前仍未认领的命令即视为丢失。
 */
class SerialAxis final : public Axis {
 public:
  explicit SerialAxis(SerialBus& bus) noexcept;
  ~SerialAxis() override;

  phasechord_status setImpedance(
      const phasechord_impedance_target& target) noexcept override;
  phasechord_status sendOpcode(std::uint8_t opcode,
                               float value) noexcept override;
  phasechord_status emergencyStop() const noexcept override;

  void onLine(const SerialLine& line, Clock::time_point now) noexcept;
  /** 收完已到达的数据后调用：处理急停、回执超时和定期对齐。 */
  void onIdle(Clock::time_point now) noexcept;

 private:
  enum class Kind : std::uint8_t {
    kImpedance,  // 阻抗设定，回执带测量值
    kProbe,      // 读取测量值，回执形式同上
    kSetpoint,   // 其他设定值，回执只有成败
    kPlain,      // 心跳和停机
    kCommand,    // 管理命令
    kCheck,      // 持续发送时定期插入的标记
    kResync      // 失步后的标记，认到它之前丢弃回执、不再发送
  };
  struct Pending {
    Kind kind;
    std::uint8_t key;  // 标记所用的键
    Clock::time_point sent_at;
  };

  // 固件的接收缓冲只有 512 字节，4 条最长的实时命令加标记和急停仍放得下。
  static constexpr std::size_t kPendingLimit = 4;

  phasechord_status poll(std::chrono::nanoseconds timeout) noexcept override;
  void refresh() noexcept override;
  phasechord_status synchronize() noexcept override;
  phasechord_status sendProbe() noexcept override;
  phasechord_status sendStop() noexcept override;
  phasechord_status transact(std::string_view text) noexcept override;
  const char* linkDownText() const noexcept override {
    return "serial port is disconnected";
  }

  /** 发送一条实时命令。未回执的命令达到上限时返回 BUSY，对齐中除心跳和停机外
   *  也返回 BUSY。 */
  phasechord_status post(Kind kind, std::string_view line) noexcept;
  void push(Kind kind, std::uint8_t key) noexcept;
  void pop(std::size_t count) noexcept;
  bool has(Kind kind) const noexcept;
  void sendMarker(Kind kind) noexcept;
  void realign() noexcept;
  void noticeEmergencyStop() noexcept;
  /** 收帧直到所有命令都有着落，超过 deadline 返回 TIMEOUT。 */
  phasechord_status drain(Clock::time_point deadline) noexcept;

  SerialBus& bus_;
  // 急停可能来自其他线程或信号处理函数，只记次数，由 poll() 的线程处理。
  mutable std::atomic<unsigned> emergency_stops_{0};
  static_assert(std::atomic<unsigned>::is_always_lock_free);
  unsigned seen_emergency_stops_ = 0;
  std::array<Pending, 8> pending_{};
  std::size_t count_ = 0;
  std::uint8_t next_key_ = 0;
  // 上次没有在途命令，或上次对齐的时刻。
  Clock::time_point aligned_at_{};
  Clock::duration resync_timeout_;
  bool answered_ = false;
};

}  // namespace phasechord::sdk_core
