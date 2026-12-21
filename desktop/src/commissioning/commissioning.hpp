/** @file commissioning.hpp
 *  @brief 调试向导的单步执行接口。
 */

#pragma once

#include <QJsonObject>
#include <QString>
#include <atomic>
#include <functional>

namespace bench {
class Console;
}

namespace commissioning {

enum class Step { Identify, Backup, Parameters, Zero, Resistance };

struct Request {
  Step step = Step::Identify;
  QString board_uid;
  QString assembly;
  QString directory;
  // 使用参数读回步骤的结果。校零和测阻前须确认这些值仍与板上一致。
  QJsonObject parameters;
  double timeout_s = 20;
  // 由操作员针对这一次校零或测阻确认对应台架条件。
  bool confirmed = false;
};

struct Result {
  bool success = false;
  // 本次操作可能已送达，且通信不足以确认关桥或结束校零。
  bool output_unknown = false;
  QString message;
  QString artifact;
  QString board_uid;
  QJsonObject parameters;
};

struct CalibrationReadback {
  bool success = false;
  bool output_unknown = false;
  bool save_sent = false;
  bool ram_may_have_changed = false;
  QString message;
  QJsonObject ram;
  QJsonObject saved;
  QJsonObject metrics;
};

/** 在已独占的串口或 CAN 上执行一次已由操作者确认的标定、保存或重启读回。
 * expected 为确认时的整份设备配置，verify 时为上次保存的快照。
 * 设备或配置不符时拒绝写入。中断后尽力停机，无法确认关桥时返回 output_unknown。
 */
CalibrationReadback runCalibration(
    const QString& action, const QJsonObject& expected, bench::Console& console,
    const std::atomic_bool& cancel,
    const std::function<void(const QJsonObject&)>& progress = {},
    double target_velocity_bw_hz = 0.0);

/** 执行一个实板任务并返回结构化结果。
 *  调用方须独占已打开的串口，在其所属后台线程执行，并保持 cancel 有效。
 *  progress 在调用线程上报告板卡状态。拒绝、异常和取消通过结果返回。
 */
Result run(const Request& request, bench::Console& console,
           const std::atomic_bool& cancel,
           const std::function<void(const QJsonObject&)>& progress = {});

/** 模拟一项任务。cancel 须覆盖调用过程，progress 在调用线程上报告模拟状态。
 *  模拟产物仅供演练，不包含可应用到实板的配置备份。
 */
Result simulate(const Request& request, const std::atomic_bool& cancel,
                const std::function<void(const QJsonObject&)>& progress = {});

}  // namespace commissioning
