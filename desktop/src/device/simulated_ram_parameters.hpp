/** @file simulated_ram_parameters.hpp
 *  @brief 构造离线仿真与命令行演练共用的初始 RAM 参数快照。
 */

#pragma once

#include <QJsonObject>

namespace device {

/** 从配置 schema 生成本地模拟板的初始 RAM 参数字典。
 *  calibrated 为真时填入已校准电阻、电感与零偏标志；无需连接物理设备。
 */
QJsonObject simulatedRamParameters(bool calibrated);

}  // namespace device
