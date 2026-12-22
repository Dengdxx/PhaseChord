/** @file calibration_quality.cpp
 *  @brief 从已保存的标定结果汇总质量指标、失败原因和多轮重复性。
 */

#include <QDir>
#include <QFileInfo>
#include <algorithm>
#include <cmath>
#include <vector>

#include "cli.hpp"

namespace bench {
namespace {
constexpr int kTableNodes = 256;
constexpr double kTwoPi = 6.2831853071795864769;
const QStringList kKinds{
    "r", "l", "commutation", "encoder", "encoder_refine", "cogging"};

// 固件的 kMotion 和 kInsufficientResponse 各覆盖多种原因，
// 按标定类型、进度和测阻窗口细分。
QString failureCause(const QString& kind, const Row& status,
                     const Row& result) {
  const int failure = status["cal_failure"].toInt();
  if (failure == 6) {
    if (kind == "r" || kind == "l") {
      return "锁轴期间转子移动：加固锁轴后重试。";
    }
    if (kind == "cogging") {
      return "转动行程不足：转子堵转或速度环跟不上。";
    }
    // 采集阶段的进度不超过 0.90；量化阶段从 0.96 起，
    // 其中只有单调性检查会报此码。
    if (status["cal_progress"].toDouble() > .95) {
      return "校正表不单调：测角残差过大，检查磁铁偏心和气隙。";
    }
    return kind == "encoder_refine" ? "滑行前未达到目标转速：检查速度环和负载。"
                                    : "扫转失步：检查负载、极对数和标定电压。";
  }
  const auto parameters = result["runtime_parameters"].toObject();
  const auto betaLimit = parameters["calibration_resistance_max_beta_ratio"];
  // 旧记录未保存测阻参数时无法细分，落到失败码说明。
  if (failure == 7 && kind == "r" && betaLimit.isDouble()) {
    const auto windows = result["metrics"]["r_windows"].toObject();
    const double limit = betaLimit.toDouble();
    for (const auto* level : {"low", "high"}) {
      const auto window = windows[QLatin1String(level)].toObject();
      if (limit > 0 && std::abs(window["beta_a"].toDouble()) >
                           limit * std::abs(window["alpha_a"].toDouble())) {
        return "正交电流超过上限：检查相序、接线和相电流增益。";
      }
    }
    return parameters["calibration_resistance_target_a"].toDouble() > 0
               ? "达不到目标电流：检查接线，或提高 calibration_voltage_v。"
               : "两档电流差过小：检查接线，或提高 calibration_voltage_v。";
  }
  if (failure == 7 && kind == "l") {
    return "电流摆幅过小或拟合电感非正：检查相电阻和标定电压。";
  }
  if (failure == 7 && kind == "encoder_refine") {
    return "有效滑行次数不足：减小摩擦或卸除负载。";
  }
  const auto faults = faultDescriptions(status);
  // 没有故障码时，标定可能仍在进行，由主机侧错误说明原因。
  return faults.isEmpty() ? result["error"].toString() : faults.join("；");
}

Row resistanceQuality(const Row& windows) {
  const auto low = windows["low"].toObject(), high = windows["high"].toObject();
  if (!low["valid"].toInt() || !high["valid"].toInt()) {
    return {};
  }
  const double lowA = value(low, "alpha_a"), highA = value(high, "alpha_a");
  const double lowV = value(low, "alpha_v"), highV = value(high, "alpha_v");
  const double resistance = (highV - lowV) / (highA - lowA);
  Row quality{
      {"delta_current_a", highA - lowA},
      // 两档直线在零电流处的电压，主要来自死区与驱动压降。
      {"offset_v", lowV - resistance * lowA},
      {"plateau_ohm", QJsonArray{lowV / lowA, highV / highA}},
      {"beta_ratio", QJsonArray{std::abs(value(low, "beta_a") / lowA),
                                std::abs(value(high, "beta_a") / highA)}}};
  const auto motion = windows["motion"].toObject();
  for (const auto* key : {"position_span_counts", "position_limit_counts"}) {
    quality[QLatin1String(key)] = motion[QLatin1String(key)];
  }
  return quality;
}

// 按节点序号取解码后的表值；节点缺失或重复时视为归档损坏。
std::vector<double> tableNodes(const Rows& rows, const QString& label) {
  std::vector<double> nodes;
  for (const auto& row : rows) {
    if (row["label"].toString() == label) {
      if (value(row, "index") != double(nodes.size())) {
        fail("Unexpected table index in " + label);
      }
      nodes.push_back(value(row, "decoded"));
    }
  }
  if (nodes.size() != kTableNodes) {
    fail(QString("Expected 256 table nodes in %1, got %2")
             .arg(label)
             .arg(nodes.size()));
  }
  return nodes;
}

double rms(const std::vector<double>& values) {
  double sum = 0;
  for (double v : values) {
    sum += v * v;
  }
  return std::sqrt(sum / double(values.size()));
}

Row tableQuality(const std::vector<double>& nodes, bool encoder) {
  const auto [low, high] = std::minmax_element(nodes.begin(), nodes.end());
  Row quality{{"rms", rms(nodes)}, {"peak_to_peak", *high - *low}};
  if (encoder) {
    double minStep = nodes.front() - nodes.back();
    for (int i = 1; i < kTableNodes; ++i) {
      minStep = std::min(minStep, nodes[i] - nodes[i - 1]);
    }
    // 校正后相邻节点（含跨零）的最小间距与理想间距之比，不大于零即不单调。
    quality["min_spacing_ratio"] = 1 + kTableNodes * minStep;
  }
  return quality;
}

// P5 的开关对照：各方向开启补偿后的速度误差和电流有效值与关闭时之比。
Row comparisonQuality(const Row& comparison, const QString& key) {
  Row quality;
  for (const auto* direction : {"forward", "reverse"}) {
    const auto off = comparison[key + "_off_" + direction].toObject();
    const auto on = comparison[key + "_on_" + direction].toObject();
    Row ratios;
    for (const auto* metric : {"velocity_error_rms_turns_s", "iq_rms_a"}) {
      const double base = value(off, metric);
      ratios[QLatin1String(metric)] =
          base > 0 ? QJsonValue(value(on, metric) / base) : QJsonValue::Null;
    }
    quality[QLatin1String(direction)] = ratios;
  }
  return quality;
}

Row spread(std::vector<double> values, bool angle) {
  if (angle) {
    // 角度以首轮为基准取最短差，避免跨 ±π 时算出整圈的离散。
    for (double& v : values) {
      v = values[0] + std::remainder(v - values[0], kTwoPi);
    }
  }
  const auto [low, high] = std::minmax_element(values.begin(), values.end());
  double mean = 0;
  for (double v : values) {
    mean += v / double(values.size());
  }
  Row row{{"mean", mean}, {"spread", *high - *low}};
  if (!angle && mean != 0) {
    row["relative_spread"] = (*high - *low) / std::abs(mean);
  }
  return row;
}

Row tableSpread(const std::vector<std::vector<double>>& tables) {
  std::vector<double> deviations;
  double widest = 0, amplitude = 0;
  for (int i = 0; i < kTableNodes; ++i) {
    double low = infinity, high = -infinity, mean = 0;
    for (const auto& table : tables) {
      low = std::min(low, table[i]);
      high = std::max(high, table[i]);
      mean += table[i] / double(tables.size());
    }
    widest = std::max(widest, high - low);
    for (const auto& table : tables) {
      deviations.push_back(table[i] - mean);
    }
  }
  for (const auto& table : tables) {
    amplitude += rms(table) / double(tables.size());
  }
  Row row{{"rms_deviation", rms(deviations)}, {"max_node_spread", widest}};
  if (amplitude > 0) {
    row["relative_rms_deviation"] = rms(deviations) / amplitude;
  }
  return row;
}
}  // namespace

Row calibrationQuality(const QStringList& results) {
  QJsonArray runs;
  QMap<QString, QMap<QString, std::vector<double>>> scalars;
  QMap<QString, std::vector<std::vector<double>>> tables;
  QMap<QString, int> completed;
  for (const auto& path : results) {
    const QDir dir(QFileInfo(path).isFile() ? QFileInfo(path).path() : path);
    const auto result = loadJson(dir.filePath("result.json"));
    QMap<QString, Row> last;
    for (const auto& row : loadCsv(dir.filePath("status.csv"), {"label"})) {
      const auto label = row["label"].toString();
      if (label.startsWith("cal_") && kKinds.contains(label.mid(4))) {
        last[label.mid(4)] = row;
      }
    }
    if (last.isEmpty()) {
      fail("No calibration recorded in " + path);
    }
    const auto metrics = result["metrics"].toObject();
    const bool hasTables = QFileInfo::exists(dir.filePath("tables.csv"));
    const auto tableRows = hasTables ? loadCsv(dir.filePath("tables.csv"),
                                               {"label", "index", "decoded"})
                                     : Rows{};
    Row calibrations;
    for (const auto& kind : kKinds) {
      if (!last.contains(kind)) {
        continue;
      }
      const auto label = "cal_" + kind;
      const auto status = last[kind];
      const bool complete = status["state"] == "idle" &&
                            status["cal_failure"].toInt() == 0 &&
                            status["cal_progress"].toDouble() >= .999;
      Row entry{{"complete", complete}};
      if (kind == "r") {
        const auto quality = resistanceQuality(metrics["r_windows"].toObject());
        if (!quality.isEmpty()) {
          entry["quality"] = quality;
        }
      }
      if (!complete) {
        entry["cause"] = failureCause(kind, status, result);
        entry["cal_progress"] = status["cal_progress"];
        calibrations[kind] = entry;
        continue;
      }
      const auto parameters = metrics[label].toObject();
      entry["parameters"] = parameters;
      ++completed[kind];
      for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        if (!it.key().endsWith("_enabled") &&
            !it.key().endsWith("_calibrated")) {
          scalars[kind][it.key()].push_back(value(parameters, it.key()));
        }
      }
      if (kind.startsWith("encoder") || kind == "cogging") {
        const auto nodes = tableNodes(tableRows, label);
        entry["quality"] = tableQuality(nodes, kind != "cogging");
        tables[kind].push_back(nodes);
      }
      calibrations[kind] = entry;
    }
    Row run{{"path", path},
            {"timestamp", result["timestamp"]},
            {"board_uid", result["info"]["board_uid"]},
            {"calibrations", calibrations}};
    Row comparisons;
    const QMap<QString, QString> keys{
        {"encoder_comparison", "encoder_correction_enabled"},
        {"cogging_comparison", "cogging_enabled"},
        {"deadtime_comparison", "deadtime_comp_v"}};
    for (auto it = keys.begin(); it != keys.end(); ++it) {
      if (metrics.contains(it.key())) {
        comparisons[it.key()] =
            comparisonQuality(metrics[it.key()].toObject(), it.value());
      }
    }
    if (!comparisons.isEmpty()) {
      run["compensation_ratio"] = comparisons;
    }
    runs.append(run);
  }
  Row repeatability;
  for (auto it = completed.begin(); it != completed.end(); ++it) {
    if (it.value() < 2) {
      continue;
    }
    Row row{{"runs", it.value()}};
    const auto& values = scalars[it.key()];
    for (auto key = values.begin(); key != values.end(); ++key) {
      row[key.key()] =
          spread(key.value(), key.key() == "electrical_offset_rad");
    }
    if (tables.contains(it.key())) {
      row["table"] = tableSpread(tables[it.key()]);
    }
    repeatability[it.key()] = row;
  }
  return {{"runs", runs}, {"repeatability", repeatability}};
}
}  // namespace bench
