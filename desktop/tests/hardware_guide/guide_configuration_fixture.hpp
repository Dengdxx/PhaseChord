/** @file guide_configuration_fixture.hpp
 *  @brief 外部 Console 夹具：真实 ConfigTransfer/ConfigSet 处理全量配置与 RAM
 * 写入。
 */
#pragma once

#include "cli/cli.hpp"
#include "config/config_transfer.hpp"

class ConfigurationBoard : public bench::Console {
 public:
  phasechord::AxisConfig config;
  phasechord::ConfigTransfer transfer;
  QString uid = "00112233445566778899aabb";
  QString revision = "fixture-build";
  QString buildType = "Debug";
  QString state = "idle";
  bool corrupt = false;
  bool pwm = false;
  QStringList calls;
  ConfigurationBoard() {
    config.bus_voltage_v = 24;
    config.current_limit_a = 2;
    config.trip_current_a = 4;
    config.pole_pairs = 7;
    config.calibration_voltage_v = 1;
    config.calibration_current_a = 1;
    config.torque_constant_nm_per_a = .1f;
    config.torque_limit_nm = .1f;
    config.velocity_limit_turns_s = .5f;
    config.position_kp = 1;
    config.encoder_correction[255] = -17;
    config.cogging[0] = -27000;
  }
  void open(const QString&) override { calls << "open"; }
  bench::Row exchange(const QString& command, int) override {
    calls << command;
    if (command == "info")
      return {{"ok", true},
              {"board_uid", uid},
              {"build_revision", revision},
              {"build_type", buildType},
              {"tick_hz", 20000}};
    if (command == "status")
      return {{"ok", true},
              {"state", state},
              {"pwm", pwm},
              {"armed", false},
              {"zero_active", false},
              {"fresh", true},
              {"config_error", false},
              {"fault", state == "fault" ? 1 : 0},
              {"board_fault", 0}};
    if (command.startsWith("ready "))
      return {{"ok", true}, {"ready", state == "idle"}, {"reason", "fixture"}};
    if (command.startsWith("get ")) {
      float value = 0;
      const bool ok = phasechord::ConfigGet(
          config, command.mid(4).toLatin1().constData(), value);
      // 串口 get 只有 9 位有效数字，不能让夹具直接暴露二进制浮点精度。
      return {{"ok", ok},
              {"value", QString::number(double(value), 'g', 9).toDouble()}};
    }
    if (command.startsWith("set ")) {
      auto candidate = config;
      const bool ok =
          phasechord::ConfigSet(
              candidate, command.section(' ', 1, 1).toLatin1().constData(),
              command.section(' ', 2).toFloat()) &&
          phasechord::ConfigValid(candidate);
      if (ok) config = candidate;
      return {{"ok", ok}, {"error", ok ? "" : "config_invalid"}};
    }
    if (command == "save") return {{"ok", true}};
    if (command.startsWith("cfg ")) {
      char reply[256];
      if (!transfer.Handle(
              command.toLatin1().constData(), reply, sizeof(reply), config,
              [] { return true; }, [] { return true; }))
        bench::fail("fixture unexpected cfg command");
      auto result = QJsonValue::fromJson(reply).toObject();
      if (corrupt && command == "cfg read 0")
        result["data"] = "00" + result["data"].toString().mid(2);
      return result;
    }
    bench::fail("fixture unexpected output: " + command);
  }
};
