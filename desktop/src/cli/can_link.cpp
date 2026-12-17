/** @file can_link.cpp
 *  @brief 通过统一 CAN 传输层发送轴命令并读取回执和状态。
 */

#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>

#include "communication/can_protocol.h"
#include "experiment.hpp"

namespace bench {
std::unique_ptr<CanLink> CanLink::open(const QString& backend,
                                       const QString& channel, int node,
                                       bool fd) {
  if (node < 1 || node > 127) {
    fail("CAN node ID must be 1..127");
  }
  QString error;
  auto transport =
      device::openCanTransport({backend, channel, node,
                                fd ? device::kDefaultCanArbitrationBitrate
                                   : device::kDefaultCanClassicBitrate,
                                fd ? device::kDefaultCanDataBitrate : 0, fd},
                               &error);
  if (!transport) {
    fail(error);
  }
  return std::make_unique<CanLink>(
      std::make_shared<device::CanMux>(std::move(transport), node, false),
      node);
}

CanLink::CanLink(std::unique_ptr<QCanBusDevice> device, int node) {
  if (node < 1 || node > 127) {
    fail("CAN node ID must be 1..127");
  }
  QString error;
  auto transport = device::wrapCanBusDevice(
      std::move(device), device::kDefaultCanArbitrationBitrate,
      device::kDefaultCanDataBitrate, &error);
  if (!transport) {
    fail(error);
  }
  mux_ = std::make_shared<device::CanMux>(std::move(transport), node, false);
  mux_->retainRealtime();
  node_ = node;
}

CanLink::CanLink(std::shared_ptr<device::CanMux> mux, int node)
    : mux_(std::move(mux)), node_(node) {
  if (node_ < 1 || node_ > 127) {
    fail("CAN node ID must be 1..127");
  }
  if (!mux_ || !mux_->transport().isOpen()) {
    fail("CAN: transport is not open");
  }
  mux_->retainRealtime();
}

CanLink::~CanLink() {
  if (mux_) {
    mux_->releaseRealtime();
  }
}

// 命令为标准 ID 0x200+node，8 字节 [opcode,0,0,0,float32 小端]；板端要求保留字节为零。
void CanLink::send(int opcode, float n) {
  QByteArray data(8, '\0');
  data[0] = char(opcode);
  quint32 bits;
  std::memcpy(&bits, &n, 4);
  qToLittleEndian(bits, data.data() + 4);
  const bool fdMode = mux_->transport().isFd();
  const auto id = static_cast<std::uint32_t>(0x200 + node_);
  const device::CanFrame frame =
      fdMode ? device::CanFrame::makeFd(id, std::move(data))
             : device::CanFrame::makeClassic(id, std::move(data));
  if (!mux_->writeFrame(frame)) {
    fail("CAN write: " + mux_->transport().errorString());
  }
}

// 反馈使用标准 ID 0x280+node，并在偏移 2 回显 opcode。
Row CanLink::exchange(int opcode, float n, double timeout) {
  QElapsedTimer timer;
  timer.start();
  send(opcode, n);
  while (timer.elapsed() < timeout * 1000) {
    checkInterrupted();
    device::CanFrame frame;
    const int remaining = std::max(1, int(timeout * 1000 - timer.elapsed()));
    if (!mux_->readRealtimeFrame(frame, remaining, checkInterrupted)) {
      break;
    }
    if (frame.id != quint32(0x280 + node_) ||
        !frame.isStandardData(mux_->transport().isFd())) {
      continue;
    }
    const auto& data = frame.payload;
    if (data.size() != 8) {
      fail("Expected 8-byte CAN feedback");
    }
    if (quint8(data[2]) != opcode) {
      continue;
    }
    if (data[3] != 1) {
      fail("CAN command rejected");
    }
    // data[4..7] 为固件反馈的 Iq（A），以 float32 小端编码。
    auto bits = qFromLittleEndian<quint32>(data.constData() + 4);
    float iq;
    std::memcpy(&iq, &bits, 4);
    if (!std::isfinite(iq)) {
      fail("Invalid CAN current feedback");
    }
    return {{"state", quint8(data[0])},
            {"fault", quint8(data[1])},
            {"opcode", opcode},
            {"accepted", true},
            {"iq", iq}};
  }
  fail("CAN feedback timed out");
}
}  // namespace bench
