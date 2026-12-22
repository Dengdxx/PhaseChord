/** @file can_isotp.cpp
 *  @brief 基于固件共有 ISO-TP 状态机的上位机同步命令收发实现。
 */

#include "device/can_isotp.hpp"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <algorithm>
#include <array>
#include <stdexcept>

#include "communication/can_protocol.h"
#include "communication/isotp.h"

namespace device {
namespace {

QJsonObject parseReply(const QString& command, IsoTp& tp) {
  size_t len = 0;
  const std::uint8_t* data = IsoTp_RxData(&tp, &len);
  const QByteArray raw(reinterpret_cast<const char*>(data),
                       static_cast<qsizetype>(len));
  IsoTp_ConsumeRx(&tp);
  const QJsonDocument parsed = QJsonDocument::fromJson(raw.trimmed());
  if (!parsed.isObject()) {
    throw std::runtime_error(
        (command + QStringLiteral(": invalid JSON reply over CAN"))
            .toStdString());
  }
  return parsed.object();
}

}  // namespace

QJsonObject exchangeCanIsoTp(CanMux& mux, int node, const QString& command,
                             int timeoutMs,
                             const std::function<void()>& checkInterrupt) {
  if (node < 1 || node > 127) {
    throw std::runtime_error("CAN node ID must be 1..127");
  }
  if (!mux.transport().isOpen()) {
    throw std::runtime_error(
        (command + QStringLiteral(": CAN transport is not open"))
            .toStdString());
  }
  const QByteArray packet = command.toLatin1();
  if (command.isEmpty() || packet.size() > 127) {
    throw std::runtime_error(
        (command + QStringLiteral(": invalid CAN ISO-TP command length"))
            .toStdString());
  }

  std::array<std::uint8_t, ISOTP_MAX_LENGTH + 1> rxBuffer{};
  IsoTp tp{};
  const bool fdMode = mux.transport().isFd();
  const std::uint8_t frameMax =
      fdMode ? ISOTP_MAX_FRAME_SIZE : ISOTP_CLASSIC_FRAME_SIZE;
  const std::uint32_t timeout =
      static_cast<std::uint32_t>(std::max(1, timeoutMs));
  const IsoTpConfig cfg{
      rxBuffer.data(),
      rxBuffer.size(),
      0u,  // 主机接收连续帧不限块大小以减小长 JSON 往返停顿。
      0u,
      timeout,
      timeout,
      frameMax,
  };
  IsoTp_Init(&tp, &cfg);
  if (!IsoTp_Send(&tp,
                  reinterpret_cast<const std::uint8_t*>(packet.constData()),
                  static_cast<size_t>(packet.size()))) {
    throw std::runtime_error(
        (command + QStringLiteral(": failed to queue CAN ISO-TP send"))
            .toStdString());
  }

  QElapsedTimer clock;
  clock.start();
  const std::uint32_t cmdId =
      static_cast<std::uint32_t>(CAN_MGMT_COMMAND_ID_BASE + node);
  const std::uint32_t replyId =
      static_cast<std::uint32_t>(CAN_MGMT_REPLY_ID_BASE + node);

  while (clock.elapsed() < timeout) {
    if (checkInterrupt) {
      checkInterrupt();
    }
    const std::uint32_t now = static_cast<std::uint32_t>(clock.elapsed());
    std::uint8_t txFrame[ISOTP_MAX_FRAME_SIZE];
    std::uint8_t txLen = 0;
    while (IsoTp_NextTxFrame(&tp, now, txFrame, &txLen)) {
      const QByteArray body(reinterpret_cast<const char*>(txFrame), txLen);
      const CanFrame out = fdMode ? CanFrame::makeFd(cmdId, body)
                                  : CanFrame::makeClassic(cmdId, body);
      if (!mux.writeFrame(out)) {
        throw std::runtime_error((command +
                                  QStringLiteral(": CAN write failed: ") +
                                  mux.transport().errorString())
                                     .toStdString());
      }
    }

    const std::uint32_t timeoutEvents = IsoTp_PollTimeouts(&tp, now);
    if (timeoutEvents & (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_TX_ERROR)) {
      throw std::runtime_error(
          (command + QStringLiteral(": CAN ISO-TP timed out")).toStdString());
    }
    if (IsoTp_RxReady(&tp)) {
      return parseReply(command, tp);
    }

    int waitMs =
        std::min(50, std::max(1, static_cast<int>(timeout) -
                                     static_cast<int>(clock.elapsed())));
    if (IsoTp_HasPendingTx(&tp)) {
      waitMs = std::min(waitMs, 1);
    }
    CanFrame in;
    if (!mux.readMgmtFrame(in, waitMs, checkInterrupt)) {
      continue;
    }
    const std::uint32_t rxNow = static_cast<std::uint32_t>(clock.elapsed());
    do {
      if (in.id == replyId) {
        if (!in.isStandardData(fdMode) || in.payload.isEmpty() ||
            in.payload.size() > frameMax) {
          throw std::runtime_error(
              (command + QStringLiteral(": invalid CAN management frame"))
                  .toStdString());
        }
        const std::uint32_t ev = IsoTp_OnFrame(
            &tp, reinterpret_cast<const std::uint8_t*>(in.payload.constData()),
            static_cast<std::uint8_t>(in.payload.size()), rxNow);
        if (ev & (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_TX_ERROR)) {
          throw std::runtime_error(
              (command + QStringLiteral(": CAN ISO-TP protocol error"))
                  .toStdString());
        }
        if (IsoTp_RxReady(&tp)) {
          return parseReply(command, tp);
        }
      }
    } while (mux.readMgmtFrame(in, 0));
  }

  throw std::runtime_error(
      (command + QStringLiteral(": timed out waiting for CAN response"))
          .toStdString());
}

bool sendCanEmergencyStop(CanMux& mux, int node) {
  if (!mux.transport().isOpen() || node < 1 || node > 127) {
    return false;
  }
  QByteArray payload(CAN_COMMAND_SIZE, '\0');
  Can_Encode(CAN_ESTOP, 0.0f, reinterpret_cast<std::uint8_t*>(payload.data()));
  const auto id = static_cast<std::uint32_t>(CAN_COMMAND_ID_BASE + node);
  return mux.writeFrame(mux.transport().isFd()
                            ? CanFrame::makeFd(id, std::move(payload))
                            : CanFrame::makeClassic(id, std::move(payload)));
}

}  // namespace device
