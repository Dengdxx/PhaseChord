/** @file can_isotp.hpp
 *  @brief 经 CAN FD ISO-TP 管理通道收发命令与发送急停帧的同步接口。
 */

#pragma once

#include <QJsonObject>
#include <QString>
#include <functional>

#include "device/can_transport.hpp"

namespace device {

// 经 CanMux 的管理通道（0x300+node / 0x380+node）发送一条无换行的单行 ASCII
// 命令，并按 ISO 15765-2 接收完整 JSON 应答。
// node 须在 1..127，命令须为 1..127 字节可打印 ASCII，timeoutMs > 0。
// 通信失败、协议错误、超时或返回非 JSON 对象时抛出 std::runtime_error。
QJsonObject exchangeCanIsoTp(CanMux& mux, int node, const QString& command,
                             int timeoutMs,
                             const std::function<void()>& checkInterrupt = {});

// 经实时控制通道（0x200+node）发送 CAN FD 急停帧 [CAN_ESTOP, 0..0]。
// 返回 true 仅表示主机已提交写出，不确认板卡关桥。
bool sendCanEmergencyStop(CanMux& mux, int node);

}  // namespace device
