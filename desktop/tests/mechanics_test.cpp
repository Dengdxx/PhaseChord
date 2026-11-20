/** @file mechanics_test.cpp
 *  @brief 以已知惯量和正反方向摩擦合成 P4 记录，验证 identify-mechanics 的不规则采样、分段过滤与可辨识性判定。
 */

#include <QCoreApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <cmath>

#include "cli/cli.hpp"

using namespace bench;
namespace {
void require(bool ok, QString what) {
  if (!ok) {
    fail(what);
  }
}
// 合成轴参数：Kt 0.2 N·m/A、惯量 0.003 kg·m²、76 MHz 时间戳；tau 把 turn/s² 换算为 rad/s²。
constexpr double kt = .2, inertia = .003, tickHz = 76000000, tau = 6.2831853071795864769;
Rows capture(int periodMs, bool steady) {
  Rows rows;
  for (int sign : {1, -1}) {
    const QString label = sign > 0 ? "forward" : "reverse";
    // 在标称周期上按 i%3 叠加 0/20%/40% 的抖动；tick 从接近 uint32 上限处起算并回绕。
    for (int i = 0; i < 64; ++i) {
      double t = (i * periodMs + (i % 3) * periodMs / 5.) / 1000;
      double velocity = sign * (steady ? .7 : .7 + 2 * t + 10 * t * t);
      double accel = sign * (steady ? 0 : tau * (2 + 20 * t));
      double iq = (inertia * accel + (sign > 0 ? .041 : -.067)) / kt;
      // 序号 45 的样点速度降到阈值以下，20/36 点标记限幅，用于验证这些样点被剔除而不污染拟合。
      rows.append({{"label", label},
                   {"sample", i},
                   {"tick", qint64(quint32(0U - quint32(tickHz / 50) + quint32(std::llround(t * tickHz))))},
                   {"velocity", i == 45 ? .001 : velocity},
                   {"iq", i == 20 || i == 36 || i == 45 ? 100 : iq},
                   {"current_limited", i == 20},
                   {"voltage_limited", i == 36},
                   {"state", 3},
                   {"fault", 0},
                   {"iq_ref", -1000},
                   {"acceleration_ref", 1000}});
    }
  }
  return rows;
}
QByteArray invoke(QString exe, QStringList args, bool success) {
  QProcess p;
  p.start(exe, QStringList{"--cli", "identify-mechanics"} + args);
  require(p.waitForFinished(5000) && p.exitStatus() == QProcess::NormalExit, "CLI did not finish");
  auto err = p.readAllStandardError();
  require(p.exitCode() == (success ? 0 : 2), QString::fromUtf8(err));
  return success ? p.readAllStandardOutput() : err;
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    QTemporaryDir temp;
    require(temp.isValid(), "temporary directory");
    const auto exe = app.arguments().at(1), a = temp.filePath("2 ms.csv"), b = temp.filePath("4 ms.csv");
    auto run = [&](bool ok) {
      return invoke(
          exe, {a, b, "--kt", ".2", "--tick-hz", "76000000", "--label", "forward", "--label", "reverse"}, ok);
    };
    writeCsv(a, capture(2, false));
    writeCsv(b, capture(4, false));
    const auto expected = QJsonValue::fromJson(run(true)).toObject();
    // 惯量与摩擦按合成真值给出；两组文件分别为 2 ms 和 4 ms 采样，拟合应与之无关。
    require(std::abs(value(expected, "inertia_kg_m2") - inertia) < 1e-9 &&
                std::abs(value(expected, "friction_positive_nm") - .041) < 1e-9 &&
                std::abs(value(expected, "friction_negative_nm") - .067) < 1e-9 &&
                value(expected, "rms_torque_residual_nm") < 1e-9 &&
                expected["compatible_parameter_signs"].toBool(),
            "known irregular-rate fit");
    // 短片段不能靠跨越不连续点被拼成可用窗口。
    auto augmented = capture(2, false);
    // 依次注入方向翻转、采样序号跳变、时间戳跳变、故障/模式变化和限幅边界，结果必须与干净数据完全一致。
    for (int i = 0; i < 25; ++i) {
      int segment = i / 4, j = i % 4;
      Row r{{"label", "forward"},
            {"sample", i + (segment >= 2 ? 1 : 0)},
            {"tick", int((i * 5 + (segment >= 3 ? 90 : 0)) * tickHz / 1000)},
            {"iq", 999},
            {"velocity", segment == 0 ? -1 : 1},
            {"state", segment == 4 ? 2 : 3},
            {"fault", i == 20 ? 6 : 0},
            {"voltage_limited", false},
            {"current_limited", j == 0 && segment >= 5}};
      augmented << r;
    }
    writeCsv(a, augmented);
    require(QJsonValue::fromJson(run(true)).toObject() == expected,
            "bridged direction, index, timestamp, fault or mode boundary");
    writeCsv(a, capture(2, true));
    writeCsv(b, capture(4, true));
    // 恒定速度没有加速度变化，惯量不可辨识，CLI 必须失败并给出 "not identifiable"。
    require(run(false).contains("not identifiable"), "constant speed accepted");
    // --kt 0 不能作为有效换算系数，按用法错误（退出码 2）拒绝。
    require(!invoke(exe, {a, "--kt", "0"}, false).isEmpty(), "zero Kt accepted");
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
}
