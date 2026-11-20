/** @file mechanics.cpp
 *  @brief 从试验波形拟合转动惯量和正反向摩擦。
 */

#include <array>
#include <cmath>
#include <optional>

#include "cli.hpp"

namespace bench {
namespace {
// 拟合用的采样点：tick 为 32 位板上时间戳，velocity 为机械速度（圈/s），iq 为实测 q 轴电流（A）。
struct Sample {
  qint64 index, state;
  quint32 tick;
  double velocity, iq;
};
// 一个积分窗口的平均角加速度（rad/s²）与平均力矩（N·m）。
struct Window {
  double seconds, acceleration, torque;
};
// 一个转动方向的有效窗口；均值为时长加权。
struct Direction {
  QList<Window> windows;
  double seconds = 0, meanAccel = 0, meanTorque = 0;
};

qint64 integer(const Row& row, QString key, qint64 low, qint64 high) {
  const double n = number(row.value(key), key, double(low), double(high));
  if (std::trunc(n) != n) {
    fail("Expected an integer for " + key);
  }
  return qint64(n);
}
// 限幅标志在 CSV 中可能写成 bool 或 0/1。
bool limited(const Row& row, QString key) {
  return row.value(key).isBool() ? row.value(key).toBool() : integer(row, key, 0, 1) != 0;
}
}  // namespace

// 由电流和速度估计窗口平均力矩与加速度，按时长加权拟合 τ = J·α + b(方向)。
Row identifyMechanics(const Arguments& args, QStringList labels) {
  // 显式设置须为正，以免在近零速下按符号分组，或用零时长窗口估计加速度。
  const auto positive = [&](QString key, double fallback) {
    return args.has(key) ? args.numeric(key, std::numeric_limits<double>::denorm_min(), infinity) : fallback;
  };
  const double kt = args.numeric("kt", std::numeric_limits<double>::denorm_min(), infinity);
  // 默认计时频率对应 G431 的 170 MHz；须与生成记录的 result.json 中 info.tick_hz 一致。
  const double tickHz = positive("tick-hz", 170000000), windowMs = positive("window-ms", 20);
  const double minSpeed = positive("min-speed", .05), minSpread = positive("min-accel-spread", .5);
  if (labels.isEmpty()) {
    labels = {"position_forward", "position_reverse"};
  }
  std::array<Direction, 2> directions;
  // turns/s 到 rad/s 的换算系数，用于由速度差得到角加速度。
  constexpr double tau = 6.2831853071795864769;

  for (const auto& path : args.positional) {
    const auto rows = loadCsv(path, {"label", "sample", "tick", "velocity", "iq", "state", "fault",
                                     "voltage_limited", "current_limited"});
    std::optional<Sample> previous;
    QString previousLabel;
    double startSpeed = 0, seconds = 0, impulse = 0;
    for (const auto& row : rows) {
      const auto label = row.value("label").toString();
      // 标签切换即换一次采集，窗口不得跨抓取拼接。
      if (label != previousLabel) {
        previous.reset();
      }
      previousLabel = label;
      if (!labels.contains(label)) {
        continue;
      }
      const Sample s{row.value("sample").toInteger(-1), integer(row, "state", INT32_MIN, INT32_MAX),
                     quint32(integer(row, "tick", 0, UINT32_MAX)), value(row, "velocity"), value(row, "iq")};
      if (s.index < 0) {
        fail(path + ": expected a nonnegative sample index");
      }
      const auto fault = integer(row, "fault", INT32_MIN, INT32_MAX);
      const bool voltageLimited = limited(row, "voltage_limited"),
                 currentLimited = limited(row, "current_limited");
      // 只取无故障、未限幅的电流环或位置环样点；低于速度门槛的样点切断积分窗口。
      if ((s.state != 2 && s.state != 3) || fault || voltageLimited || currentLimited ||
          std::abs(s.velocity) < minSpeed) {
        previous.reset();
        continue;
      }
      const quint32 ticks = previous ? s.tick - previous->tick : 0;
      const double dt = ticks / tickHz;
      // 用 uint32 差值跨回绕；零间隔、差值达到半个计数范围或间隔超过半个拟合窗口时重新起算。
      if (!previous || s.index - previous->index != 1 || s.state != previous->state || !ticks ||
          ticks >= 0x80000000U || dt > windowMs / 2000 || (s.velocity > 0) != (previous->velocity > 0)) {
        startSpeed = s.velocity;
        seconds = impulse = 0;
      } else {
        seconds += dt;
        impulse += dt * (previous->iq + s.iq) / 2;
        if (seconds >= windowMs / 1000) {
          // 加速度取窗口内实测速度变化，力矩取 Iq 的梯形积分均值，两者按同一时长归一。
          directions[s.velocity > 0 ? 0 : 1].windows.append(
              {seconds, tau * (s.velocity - startSpeed) / seconds, kt * impulse / seconds});
          startSpeed = s.velocity;
          seconds = impulse = 0;
        }
      }
      previous = s;
    }
  }

  // 各方向分别扣除时长加权均值，避免该方向恒定的力矩偏置影响共享的惯量斜率。
  // 恒定外载与摩擦都留在截距中，无法分别辨识。
  double totalSeconds = 0, variance = 0, covariance = 0;
  for (auto& group : directions) {
    if (group.windows.size() < 2) {
      fail("Need at least two usable windows in each direction");
    }
    for (const auto& w : group.windows) {
      group.seconds += w.seconds;
      group.meanAccel += w.seconds * w.acceleration;
      group.meanTorque += w.seconds * w.torque;
    }
    group.meanAccel /= group.seconds;
    group.meanTorque /= group.seconds;
    totalSeconds += group.seconds;
    for (const auto& w : group.windows) {
      const double delta = w.acceleration - group.meanAccel;
      variance += w.seconds * delta * delta;
      covariance += w.seconds * delta * (w.torque - group.meanTorque);
    }
  }
  const double spread = std::sqrt(variance / totalSeconds);
  // 组内加速度变化不足时，估得的 J 容易被测量噪声左右。
  if (spread < minSpread) {
    fail("Inertia is not identifiable: insufficient within-direction acceleration spread");
  }
  const double inertia = covariance / variance;
  double squaredError = 0;
  Row detail;
  std::array<double, 2> friction{};
  for (size_t i = 0; i < directions.size(); ++i) {
    const auto& g = directions[i];
    // 截距含恒定外载；负向取反以匹配固件对摩擦幅值的约定。
    const double intercept = g.meanTorque - inertia * g.meanAccel;
    friction[i] = i == 0 ? intercept : -intercept;
    double error = 0;
    for (const auto& w : g.windows) {
      error += w.seconds * std::pow(w.torque - inertia * w.acceleration - intercept, 2);
    }
    squaredError += error;
    detail[i == 0 ? "positive" : "negative"] = Row{{"windows", g.windows.size()},
                                                   {"seconds", g.seconds},
                                                   {"signed_intercept_nm", intercept},
                                                   {"rms_torque_residual_nm", std::sqrt(error / g.seconds)}};
  }
  if (!std::isfinite(inertia) || !std::isfinite(spread) || !std::isfinite(squaredError)) {
    fail("Nonfinite mechanical fit");
  }
  // compatible_parameter_signs 为假表示结果不能直接填入固件参数，须先检查方向、电流标定和负载偏置。
  return {{"kt_nm_per_a", kt},
          {"tick_hz", tickHz},
          {"labels", QJsonArray::fromStringList(labels)},
          {"window_ms", windowMs},
          {"min_speed_turns_s", minSpeed},
          {"min_accel_spread_rad_s2", minSpread},
          {"inertia_kg_m2", inertia},
          {"friction_positive_nm", friction[0]},
          {"friction_negative_nm", friction[1]},
          {"compatible_parameter_signs", inertia > 0 && friction[0] >= 0 && friction[1] >= 0},
          {"acceleration_spread_rad_s2", spread},
          {"rms_torque_residual_nm", std::sqrt(squaredError / totalSeconds)},
          {"directions", detail}};
}
}  // namespace bench
