#include <array>
#include <cmath>
#include <optional>

#include "cli.hpp"

namespace bench {
namespace {
struct Sample {
  qint64 index, state;
  quint32 tick;
  double velocity, iq;
};
struct Window {
  double seconds, acceleration, torque;
};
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
bool limited(const Row& row, QString key) {
  return row.value(key).isBool() ? row.value(key).toBool() : integer(row, key, 0, 1) != 0;
}
}  // namespace

Row identifyMechanics(const Arguments& args, QStringList labels) {
  const auto positive = [&](QString key, double fallback) {
    return args.has(key) ? args.numeric(key, std::numeric_limits<double>::denorm_min(), infinity) : fallback;
  };
  const double kt = args.numeric("kt", std::numeric_limits<double>::denorm_min(), infinity);
  const double tickHz = positive("tick-hz", 170000000), windowMs = positive("window-ms", 20);
  const double minSpeed = positive("min-speed", .05), minSpread = positive("min-accel-spread", .5);
  if (labels.isEmpty()) {
    labels = {"position_forward", "position_reverse"};
  }
  std::array<Direction, 2> directions;
  constexpr double tau = 6.2831853071795864769;

  for (const auto& path : args.positional) {
    const auto rows = loadCsv(path, {"label", "sample", "tick", "velocity", "iq", "state", "fault",
                                     "voltage_limited", "current_limited"});
    std::optional<Sample> previous;
    QString previousLabel;
    double startSpeed = 0, seconds = 0, impulse = 0;
    for (const auto& row : rows) {
      const auto label = row.value("label").toString();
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
      if ((s.state != 2 && s.state != 3) || fault || voltageLimited || currentLimited ||
          std::abs(s.velocity) < minSpeed) {
        previous.reset();
        continue;
      }
      const quint32 ticks = previous ? s.tick - previous->tick : 0;
      const double dt = ticks / tickHz;
      if (!previous || s.index - previous->index != 1 || s.state != previous->state || !ticks ||
          ticks >= 0x80000000U || dt > windowMs / 2000 || (s.velocity > 0) != (previous->velocity > 0)) {
        startSpeed = s.velocity;
        seconds = impulse = 0;
      } else {
        seconds += dt;
        impulse += dt * (previous->iq + s.iq) / 2;
        if (seconds >= windowMs / 1000) {
          directions[s.velocity > 0 ? 0 : 1].windows.append(
              {seconds, tau * (s.velocity - startSpeed) / seconds, kt * impulse / seconds});
          startSpeed = s.velocity;
          seconds = impulse = 0;
        }
      }
      previous = s;
    }
  }

  // Remove each direction's own mean so the two friction offsets do not bias inertia.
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
  if (spread < minSpread) {
    fail("Inertia is not identifiable: insufficient within-direction acceleration spread");
  }
  const double inertia = covariance / variance;
  double squaredError = 0;
  Row detail;
  std::array<double, 2> friction{};
  for (size_t i = 0; i < directions.size(); ++i) {
    const auto& g = directions[i];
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
