/** @file commissioning.cpp
 *  @brief 执行调试向导的识别、备份、校零和测阻任务。
 */

#include "commissioning.hpp"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QRegularExpression>
#include <QThread>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <exception>

#include "cli/experiment.hpp"
#include "commissioning/parameter_identification.hpp"
#include "hardware_guide/guide_saved_configuration.hpp"

using namespace Qt::StringLiterals;

namespace commissioning {
namespace {
using bench::Console;
using bench::Row;
using Progress = std::function<void(const QJsonObject&)>;

// 写 Flash 要擦页、写入并校验，期间板卡不应答；按普通命令的时限等，会把已经
// 存好的配置报成失败。
constexpr int kSaveTimeoutMs = 5000;

const QString kSimulatedUid = u"002900343147501832373433"_s;
const QStringList kParameterKeys{u"bus_voltage_v"_s,
                                 u"current_limit_a"_s,
                                 u"trip_current_a"_s,
                                 u"pole_pairs"_s,
                                 u"calibration_voltage_v"_s,
                                 u"calibration_current_a"_s,
                                 u"calibration_resistance_target_a"_s,
                                 u"calibration_resistance_max_beta_ratio"_s,
                                 u"calibration_settle_s"_s,
                                 u"calibration_speed_turns_s"_s};

void CheckCanceled(const std::atomic_bool& cancel) {
  if (cancel.load()) {
    bench::fail(u"任务已取消。"_s);
  }
}

bool ValidUid(const QString& uid) {
  static const QRegularExpression format(u"^[0-9a-f]{24}$"_s);
  return format.match(uid).hasMatch();
}

void ValidateRequest(const Request& request) {
  if ((request.step == Step::Zero || request.step == Step::Resistance) &&
      !request.confirmed) {
    bench::fail(u"请确认本次操作的台架条件后再开始。"_s);
  }
  if (request.step == Step::Identify) {
    return;
  }
  if (!ValidUid(request.board_uid)) {
    bench::fail(u"请先识别本次调试的板卡。"_s);
  }
  if (request.directory.isEmpty() || !QDir(request.directory).exists() ||
      request.assembly.trimmed().isEmpty()) {
    bench::fail(u"请填写调试记录名称并选择已有的结果目录。"_s);
  }
  if (request.step == Step::Resistance &&
      (!std::isfinite(request.timeout_s) || request.timeout_s < .5 ||
       request.timeout_s > 1800)) {
    bench::fail(u"测阻等待时间须在 0.5 至 1800 秒之间。"_s);
  }
}

Row Call(Console& port, const QString& command,
         int timeout_ms = 500) {
  auto reply = port.exchange(command, timeout_ms);
  if (!reply.value(u"ok"_s).toBool()) {
    bench::fail(u"命令 %1 被拒绝（%2）。"_s.arg(
        command, reply.value(u"error"_s).toString(u"应答无效"_s)));
  }
  return reply;
}

Row Identify(Console& port, const QString& expected_uid) {
  const auto info = Call(port, u"info"_s);
  const auto uid = info.value(u"board_uid"_s).toString();
  if (!ValidUid(uid) || info.value(u"fw"_s).toInt() < 3) {
    bench::fail(u"调试向导需要支持板卡 UID 和配置读回的固件。"_s);
  }
  if (!expected_uid.isEmpty() && uid != expected_uid) {
    bench::fail(u"板卡 UID 已变化，请重新识别设备。"_s);
  }
  return info;
}

bool ReportsFlag(const QJsonValue& value, bool expected) {
  return value.isBool()
             ? value.toBool() == expected
             : value.isDouble() && value.toDouble() == (expected ? 1 : 0);
}

bool ReportsStopped(const Row& status) {
  const auto state = status.value(u"state"_s).toString();
  return status.value(u"ok"_s).toBool() &&
         (state == u"idle"_s || state == u"fault"_s) &&
         ReportsFlag(status.value(u"pwm"_s), false) &&
         ReportsFlag(status.value(u"armed"_s), false) &&
         ReportsFlag(status.value(u"zero_active"_s), false);
}

void RequireIdle(const Row& status, bool fresh = false) {
  if (status.value(u"state"_s) != u"idle"_s || !ReportsStopped(status)) {
    bench::fail(u"请先确认板卡空闲、关桥，且校零已结束。"_s);
  }
  if (fresh && !ReportsFlag(status.value(u"fresh"_s), true)) {
    bench::fail(u"板卡采样未更新，请检查台架后重试。"_s);
  }
  if (fresh && (!ReportsFlag(status.value(u"config_error"_s), false) ||
                !ReportsFlag(status.value(u"fault"_s), false) ||
                !ReportsFlag(status.value(u"board_fault"_s), false))) {
    bench::fail(u"板卡未确认配置生效且无故障，请检查实时状态。"_s);
  }
}

void RequireZero(const Row& status) {
  const auto phases = status.value(u"zero"_s).toArray();
  if (phases.size() != 3 ||
      !std::all_of(phases.cbegin(), phases.cend(), [](const QJsonValue& value) {
        return ReportsFlag(value, true);
      })) {
    bench::fail(u"三相零偏尚未全部有效，请重新校零。"_s);
  }
}

Row ReadParameters(Console& port) {
  Row parameters;
  for (const auto& key : kParameterKeys) {
    parameters.insert(key,
                      bench::value(Call(port, u"get "_s + key), u"value"_s));
  }
  return parameters;
}

void ValidateParameters(const Row& parameters) {
  auto bounded = [&](const QString& key, double maximum, bool positive) {
    const double value = bench::number(parameters.value(key), key, 0, maximum);
    if (positive && value == 0) {
      bench::fail(u"板上参数 %1 须大于零。请配置后重新读回。"_s.arg(key));
    }
    return value;
  };
  const double bus_voltage = bounded(u"bus_voltage_v"_s, 100, true);
  const double current = bounded(u"current_limit_a"_s, 100, true);
  const double trip = bounded(u"trip_current_a"_s, 100, true);
  const double poles = bounded(u"pole_pairs"_s, 256, true);
  const double voltage = bounded(u"calibration_voltage_v"_s, 100, true);
  const double excitation = bounded(u"calibration_current_a"_s, 100, true);
  const double target =
      bounded(u"calibration_resistance_target_a"_s, 100, false);
  bounded(u"calibration_resistance_max_beta_ratio"_s, 10, false);
  bounded(u"calibration_settle_s"_s, 60, true);
  bounded(u"calibration_speed_turns_s"_s, 100, false);
  if (trip <= current || poles != std::trunc(poles) || voltage > bus_voltage) {
    bench::fail(u"过流阈值、极对数或校准电压与供电不匹配。请核对板上参数。"_s);
  }
  const double limit = std::min(current, excitation);
  if (target != 0 && !(target > 0.2 * limit && target < limit)) {
    bench::fail(u"测阻目标电流须在有效校准电流范围内。请核对板上参数。"_s);
  }
}

Row VerifyParameters(Console& port, const Row& expected) {
  const auto current = ReadParameters(port);
  for (const auto& key : kParameterKeys) {
    if (current.value(key) != expected.value(key)) {
      bench::fail(u"板上参数 %1 已变化或尚未核对，请重新读回。"_s.arg(key));
    }
  }
  ValidateParameters(current);
  return current;
}

// 所有有副作用的命令先标记，再交给串口。未收到应答时该命令仍可能已执行。
class JobConsole final : public Console {
 public:
  JobConsole(Console& port, const std::atomic_bool& cancel,
             const Progress& progress, const Request* request = nullptr)
      : port_(port), request_(request), cancel_(cancel), progress_(progress) {}

  Row exchange(const QString& command, int timeout_ms = 500) override {
    CheckCanceled(cancel_);
    if (request_ && command == u"cal r"_s) {
      Identify(*this, request_->board_uid);
      VerifyParameters(*this, request_->parameters);
      const auto status = Call(*this, u"status"_s);
      RequireIdle(status, true);
      RequireZero(status);
      CheckCanceled(cancel_);
    }
    const bool starts =
        (command.startsWith(u"cal "_s) && command != u"cal status"_s) ||
        command == u"zero"_s || command == u"start current"_s ||
        command == u"start open_loop"_s;
    if (starts) {
      operation_pending_ = true;
    }

    Row reply;
    try {
      reply = port_.exchange(command, timeout_ms);
    } catch (...) {
      transport_lost_ = true;
      throw;
    }
    if (starts && reply.value("ok") == false) operation_pending_ = false;
    if (command == u"status"_s) {
      if (ReportsStopped(reply)) {
        operation_pending_ = false;
      }
      if (progress_) {
        progress_(reply);
      }
    }
    return reply;
  }

  bool emergencyStop() override { return port_.emergencyStop(); }
  void setStreamCallback(bench::StreamCallback callback) override {
    port_.setStreamCallback(std::move(callback));
  }
  void pumpStream(int waitMs) override { port_.pumpStream(waitMs); }
  bool transportLost() const { return transport_lost_; }

  // 通信失步时不能把迟到的应答当成停机证明。急停只负责尽力写出。
  bool stopAndConfirm() {
    if (!operation_pending_) {
      return true;
    }
    if (!transport_lost_) {
      try {
        Call(port_, u"stop"_s);
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 1000) {
          const auto status = Call(port_, u"status"_s);
          if (progress_) {
            progress_(status);
          }
          if (ReportsStopped(status)) {
            operation_pending_ = false;
            return true;
          }
          QThread::msleep(25);
        }
      } catch (const std::exception&) {
        // 受控停机无确认时仍尝试急停，由上层报告未确认关桥。
      }
    }
    emergencyStop();
    return false;
  }

 private:
  Console& port_;
  const Request* request_;
  const std::atomic_bool& cancel_;
  const Progress& progress_;
  bool operation_pending_ = false;
  bool transport_lost_ = false;
};

Row ZeroCurrent(JobConsole& port) {
  Call(port, u"zero"_s);
  QElapsedTimer clock;
  clock.start();
  while (true) {
    const auto status = Call(port, u"status"_s);
    if (ReportsFlag(status.value(u"zero_active"_s), false)) {
      RequireIdle(status, true);
      RequireZero(status);
      return status;
    }
    if (status["state"] == "fault" || clock.elapsed() >= 5000)
      bench::fail(u"校零期间发生轴故障或等待超时。"_s);
    QThread::msleep(25);
  }
}

QString EvidencePath(const Request& request, const QString& prefix) {
  return QDir(request.directory)
      .absoluteFilePath(prefix + u"-"_s +
                        QUuid::createUuid().toString(QUuid::WithoutBraces));
}

Row EvidenceHeader(const Request& request, const Result& result,
                   bool simulated = false) {
  return {{u"source"_s, simulated ? u"simulation"_s : u"uart"_s},
          {u"timestamp"_s,
           QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
          {u"board_uid"_s, result.board_uid},
          {u"assembly"_s, request.assembly}};
}

QString SaveEvidence(const Request& request, const QString& prefix,
                     const Row& evidence) {
  const auto path = EvidencePath(request, prefix) + u".json"_s;
  bench::writeJson(path, evidence, true);
  return path;
}

void RequireStopResult(JobConsole& port, Result& result) {
  if (!result.output_unknown && !port.stopAndConfirm()) {
    result.output_unknown = true;
    result.message += u" 输出状态未确认。请使用台架独立断电手段。"_s;
  }
}

void MeasureResistance(const Request& request, JobConsole& port,
                       const Row& info, Result& result) {
  const auto dir = EvidencePath(request, u"resistance"_s);
  if (!QDir().mkdir(dir)) {
    bench::fail(u"无法新建测阻结果目录。"_s);
  }
  const auto profile = EvidenceHeader(request, result);
  Row plan = profile;
  plan.insert(u"trial"_s, Row{{u"action"_s, u"cal"_s},
                              {u"kind"_s, u"r"_s},
                              {u"timeout_s"_s, request.timeout_s}});
  bench::Experiment trial(u"trial"_s, plan, port);
  trial.info = info;
  QString error;
  try {
    bench::runTrial(trial);
    // 校准结束后固件还会应用结果并重配板层，须最后复核配置和关桥状态。
    const auto final_state = trial.status(u"cal_r_verified"_s);
    RequireIdle(final_state, true);
    RequireZero(final_state);
    if (trial.checks.isEmpty() ||
        !std::all_of(trial.checks.cbegin(), trial.checks.cend(),
                     [](const Row& check) {
                       return check.value(u"status"_s) == u"pass"_s;
                     })) {
      bench::fail(u"测阻未通过完成状态或结果读回检查。"_s);
    }
    const auto resistance = trial.metrics.value(u"cal_r"_s).toObject();
    result.parameters.insert(
        u"phase_resistance_ohm"_s,
        bench::value(resistance, u"phase_resistance_ohm"_s));
  } catch (const std::exception& failure) {
    result.message = QString::fromUtf8(failure.what());
    RequireStopResult(port, result);
    error = result.message;
  }
  if (trial.save(dir, error) == 0 && error.isEmpty()) {
    result.success = true;
    result.message = u"测阻通过，已读回实际生效的相电阻并确认关桥。"_s;
  }
  result.artifact = QDir(dir).filePath(u"result.json"_s);
}

}  // namespace

CalibrationReadback runCalibration(const QString& action, const Row& expected,
                                   Console& console,
                                   const std::atomic_bool& cancel,
                                   const Progress& progress,
                                   double target_velocity_bw_hz) {
  CalibrationReadback result;
  Row faultStatus;
  const Progress observe = [&](const Row& status) {
    if (faultStatus.isEmpty() &&
        (status["state"] == "fault" || status["fault"].toInt() ||
         status["board_fault"].toInt()))
      faultStatus = status;
    if (progress) progress(status);
  };
  JobConsole port(console, cancel, observe);
  try {
    const QStringList powered{"r",        "l",
                              "rl",       "commutation",
                              "encoder",  "encoder_refine",
                              "cogging",  "deadtime",
                              "identify", "identify_no_loop"};
    if (!powered.contains(action) && action != "zero" && action != "save" &&
        action != "verify")
      bench::fail(u"未知标定动作。"_s);
    if (!guide::completeConfigurationSnapshot(expected))
      bench::fail(u"请先读取设备 RAM。"_s);
    const auto uid = expected["board_uid"].toString();
    Identify(port, uid);
    RequireIdle(Call(port, "status"), true);
    const auto before = bench::readConfigurationSnapshot(port, uid, {});
    const auto differences = guide::configurationDifferences(expected, before);
    if (action == "verify") {
      result.ram = before;
      result.success = differences.isEmpty();
      result.message =
          result.success
              ? u"重启读回的参数和两张补偿表一致。"_s
              : u"重启读回有差异：%1"_s.arg(differences.join(u"、"_s));
      return result;
    }
    if (!differences.isEmpty()) {
      result.ram = before;
      bench::fail(u"设备参数已有变化，请核对最新读回后再操作。"_s);
    }
    RequireIdle(Call(port, "status"), true);
    if (action == "save") {
      CheckCanceled(cancel);
      result.save_sent = true;
      Call(port, "save", kSaveTimeoutMs);
      result.saved = before;
    } else if (action == "zero") {
      result.ram_may_have_changed = true;
      ZeroCurrent(port);
    } else if (action == "deadtime") {
      CheckCanceled(cancel);
      result.ram_may_have_changed = true;
      const auto params = guide::configurationParameters(before);
      const auto fit =
          runDeadtimeIdentification(port, params, cancel, true, progress);
      result.metrics = fit.toJson();
      if (!fit.ok) bench::fail(fit.error);
    } else if (action == "identify" || action == "identify_no_loop") {
      CheckCanceled(cancel);
      result.ram_may_have_changed = true;
      const auto info = Identify(port, uid);
      const double tick_hz = info.value(u"tick_hz"_s).toDouble(170000000.0);
      const auto params = guide::configurationParameters(before);
      const auto fit = runElectromechanicalIdentification(
          port, params, tick_hz, action == "identify", cancel, true, progress,
          target_velocity_bw_hz);
      result.metrics = fit.toJson();
      if (!fit.ok) bench::fail(fit.error);
    } else {
      const auto runSingleCal = [&](const QString& stepAction) {
        CheckCanceled(cancel);
        const auto ready = bench::ready(port, stepAction);
        if (ready["ready"] != true)
          bench::fail(u"设备未就绪：%1"_s.arg(ready["reason"].toString()));
        result.ram_may_have_changed = true;
        Call(port, "cal " + stepAction);
        bench::Experiment trial("trial", {}, port);
        const auto state = trial.idle("cal_" + stepAction, 1800);
        RequireIdle(state, true);
        if (bench::value(state, "cal_progress") < .999 ||
            bench::value(state, "cal_failure") != 0)
          bench::fail(
              u"标定未完成，失败码 %1。"_s.arg(state["cal_failure"].toInt()));
      };
      if (action == "rl") {
        runSingleCal(u"r"_s);
        RequireIdle(Call(port, "status"), true);
        runSingleCal(u"l"_s);
      } else {
        runSingleCal(action);
      }
    }
    RequireIdle(Call(port, "status"), true);
    result.ram = bench::readConfigurationSnapshot(port, uid, {});
    const auto values = guide::configurationParameters(result.ram);
    if ((action == "zero" && values["current_zero_valid_mask"] != 7) ||
        ((action == "r" || action == "rl") &&
         !(values["phase_resistance_ohm"].toDouble() > 0)) ||
        ((action == "l" || action == "rl") &&
         !(values["phase_inductance_h"].toDouble() > 0)) ||
        ((action == "commutation" || action == "encoder") &&
         values["commutation_calibrated"] != 1) ||
        (action == "encoder" && values["encoder_correction_enabled"] != 1) ||
        (action == "encoder_refine" &&
         (values["encoder_correction_enabled"] != 1 ||
          !(values["encoder_correction_scale_turns"].toDouble() > 0))) ||
        (action == "deadtime" &&
         !(values["deadtime_comp_v"].toDouble() >= 0)) ||
        ((action == "identify" || action == "identify_no_loop") &&
         (!(values["torque_constant_nm_per_a"].toDouble() > 0) ||
          !(values["inertia_kg_m2"].toDouble() > 0))) ||
        (action == "cogging" && values["cogging_enabled"] != 1))
      bench::fail(u"设备已停机，但标定结果未在 RAM 中生效。"_s);
    result.success = true;
    result.message = action == "save"
                         ? u"已保存到 Flash，可在人工重启后核对。"_s
                         : u"标定完成，已读回 RAM。"_s;
  } catch (const std::exception& error) {
    result.message = QString::fromUtf8(error.what());
    result.output_unknown = !port.stopAndConfirm();
    const auto reasons = bench::faultDescriptions(faultStatus);
    if (!reasons.isEmpty())
      result.message = u"设备故障：%1"_s.arg(reasons.join(u" · "_s));
    if (!result.output_unknown &&
        (action == "r" || action == "l" || action == "rl") &&
        ReportsStopped(faultStatus) && faultStatus["cal_failure"] == 6 &&
        faultStatus["fault"] == 8) {
      try {
        const auto motion = Call(port, "cal status")["motion"].toObject();
        if (motion["samples"].toInt() > 0) {
          const int span = motion["position_span_counts"].toInt(-1);
          const int limit = motion["position_limit_counts"].toInt();
          if (span >= 0 && limit > 0) {
            result.message +=
                u"。标定期间轴位置变化 %1 码，门限 %2 码。"_s.arg(span).arg(
                    limit);
          } else if (motion["peak_abs_velocity_turns_s"].isDouble()) {
            result.message +=
                u"。测量窗口峰值估算速度 %1 rev/s。检查转轴固定和编码器静止读数。"_s
                    .arg(motion["peak_abs_velocity_turns_s"].toDouble(), 0, 'g',
                         4);
          }
        }
      } catch (const std::exception&) {
        // 部分旧固件缺少运动诊断；保留首次故障读回。
      }
    }
    // 已确认安全停机且通信未中断时，顺手重读
    // RAM，避免取消或失败后清空标定页已有读回状态。
    if (!result.output_unknown && result.ram_may_have_changed &&
        result.ram.isEmpty() && !port.transportLost()) {
      const auto uid = expected["board_uid"].toString();
      if (!uid.isEmpty()) {
        try {
          result.ram = bench::readConfigurationSnapshot(console, uid, {});
        } catch (const std::exception&) {
          // 重读失败时保留空快照，由界面清空旧读回并提示重新读取。
        }
      }
    }
    if (result.output_unknown) result.message += u" 没有确认关桥。"_s;
  }
  return result;
}

Result run(const Request& request, Console& console,
           const std::atomic_bool& cancel, const Progress& progress) {
  Result result;
  JobConsole port(console, cancel, progress, &request);
  try {
    ValidateRequest(request);
    const auto info = Identify(port, request.board_uid);
    result.board_uid = info.value(u"board_uid"_s).toString();
    RequireIdle(Call(port, u"status"_s));
    switch (request.step) {
      case Step::Identify:
        result.message = u"已识别板卡，固件报告空闲且关桥。"_s;
        break;
      case Step::Backup: {
        auto snapshot = bench::readConfigurationSnapshot(port, result.board_uid,
                                                         request.assembly);
        const auto metadata = EvidenceHeader(request, result);
        for (auto it = metadata.constBegin(); it != metadata.constEnd(); ++it) {
          snapshot.insert(it.key(), it.value());
        }
        CheckCanceled(cancel);
        result.artifact = SaveEvidence(request, u"board-backup"_s, snapshot);
        result.message = u"已校验并备份板上 RAM 配置。"_s;
        break;
      }
      case Step::Parameters: {
        result.parameters = ReadParameters(port);
        ValidateParameters(result.parameters);
        auto evidence = EvidenceHeader(request, result);
        evidence.insert(u"parameters"_s, result.parameters);
        CheckCanceled(cancel);
        result.artifact =
            SaveEvidence(request, u"parameter-readback"_s, evidence);
        result.message =
            u"已读回供电、限流和测阻参数。请核对它们与实际台架一致。"_s;
        break;
      }
      case Step::Zero: {
        result.parameters = VerifyParameters(port, request.parameters);
        RequireIdle(Call(port, u"status"_s), true);
        const auto status = ZeroCurrent(port);
        auto evidence = EvidenceHeader(request, result);
        evidence.insert(u"status"_s, status);
        result.artifact = SaveEvidence(request, u"current-zero"_s, evidence);
        result.message = u"三相零偏已生效，采样有效。"_s;
        break;
      }
      case Step::Resistance:
        result.parameters = VerifyParameters(port, request.parameters);
        MeasureResistance(request, port, info, result);
        return result;
    }
    result.success = true;
  } catch (const std::exception& failure) {
    if (!result.message.isEmpty()) {
      result.message += u" "_s;
    }
    result.message += QString::fromUtf8(failure.what());
    RequireStopResult(port, result);
  }
  return result;
}

Result simulate(const Request& request, const std::atomic_bool& cancel,
                const Progress& progress) {
  Result result;
  try {
    ValidateRequest(request);
    if (!request.board_uid.isEmpty() && request.board_uid != kSimulatedUid) {
      bench::fail(u"请选择本轮演练的模拟板卡。"_s);
    }
    CheckCanceled(cancel);
    result.board_uid = kSimulatedUid;
    if (request.step == Step::Parameters) {
      result.parameters = {{u"bus_voltage_v"_s, 12.0},
                           {u"current_limit_a"_s, 1.0},
                           {u"trip_current_a"_s, 2.0},
                           {u"pole_pairs"_s, 7},
                           {u"calibration_voltage_v"_s, 0.6},
                           {u"calibration_current_a"_s, 0.5},
                           {u"calibration_resistance_target_a"_s, 0.0},
                           {u"calibration_resistance_max_beta_ratio"_s, 0.0},
                           {u"calibration_settle_s"_s, 0.1},
                           {u"calibration_speed_turns_s"_s, 0.2}};
    } else if (request.step == Step::Zero || request.step == Step::Resistance) {
      ValidateParameters(request.parameters);
      result.parameters = request.parameters;
      const bool powered = request.step == Step::Resistance;
      for (int i = 1; i <= 4; ++i) {
        CheckCanceled(cancel);
        if (progress) {
          progress({{u"state"_s, powered ? u"calibration"_s : u"idle"_s},
                    {u"pwm"_s, powered},
                    {u"armed"_s, powered},
                    {u"zero_active"_s, !powered},
                    {u"cal_progress"_s, i / 4.0}});
        }
        QThread::msleep(75);
      }
      if (powered) {
        result.parameters.insert(u"phase_resistance_ohm"_s, 0.64);
      }
      CheckCanceled(cancel);
      if (progress) {
        progress({{u"state"_s, u"idle"_s},
                  {u"pwm"_s, false},
                  {u"armed"_s, false},
                  {u"zero_active"_s, false},
                  {u"cal_progress"_s, 1.0}});
      }
    }
    if (request.step != Step::Identify) {
      auto evidence = EvidenceHeader(request, result, true);
      evidence.insert(u"step"_s, static_cast<int>(request.step));
      evidence.insert(u"parameters"_s, result.parameters);
      result.artifact = SaveEvidence(request, u"simulation"_s, evidence);
    }
    result.success = true;
    result.message = u"模拟任务通过。此结果仅供演练。"_s;
  } catch (const std::exception& failure) {
    result.message = QString::fromUtf8(failure.what());
  }
  return result;
}

}  // namespace commissioning
