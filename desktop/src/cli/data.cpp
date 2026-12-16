/** @file data.cpp
 *  @brief 为台架命令提供参数校验、控制台输出和试验文件读写。
 */

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <type_traits>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include "cli.hpp"
#include "wave/csv_reader.hpp"

namespace bench {
void fail(const QString& message) {
  throw std::runtime_error(message.toStdString());
}
// 9 位有效数字足以让已是 float32 的值经十进制文本转回原值。
QString decimal(double n) {
  return QString::number(n, 'g', 9);
}
// Windows 控制台改用 WriteConsoleW 输出，避免中文按本地代码页被错误解码；
// 重定向到文件或管道时退回 UTF-8 字节流。
void print(const QString& message) {
#ifdef Q_OS_WIN
  const HANDLE handle = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD mode;
  if (GetConsoleMode(handle, &mode)) {
    const auto line = message + "\r\n";
    DWORD written;
    if (WriteConsoleW(handle, line.utf16(), DWORD(line.size()), &written, nullptr)) {
      return;
    }
  }
#endif
  const auto bytes = message.toUtf8();
  std::fwrite(bytes.constData(), 1, bytes.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}
void printJson(const Row& value) {
  print(QString::fromUtf8(QJsonDocument(value).toJson()).trimmed());
}

double number(const QJsonValue& v, const QString& name, double low, double high) {
  if (!v.isDouble() || !std::isfinite(v.toDouble()) || v.toDouble() < low || v.toDouble() > high) {
    fail("Invalid or missing numeric value: " + name);
  }
  return v.toDouble();
}
double value(const Row& row, const QString& key) {
  return number(row.value(key), key);
}
// 固件状态与旧版记录可能分别使用数值和布尔值表达同一标志。
bool flag(const Row& row, const QString& key) {
  const auto v = row.value(key);
  return v.isBool() ? v.toBool() : number(v, key) != 0;
}
static QByteArray readFile(const QString& path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    fail(path + ": " + file.errorString());
  }
  return file.readAll();
}
Row loadJson(const QString& path) {
  QJsonParseError error;
  auto doc = QJsonDocument::fromJson(readFile(path), &error);
  if (!doc.isObject()) {
    fail(path + ": expected JSON object: " + error.errorString());
  }
  return doc.object();
}
// 独占备份用 NewOnly 防止并发覆盖；允许覆盖的产物才走 QSaveFile 原子替换。
void writeJson(const QString& path, const Row& object, bool exclusive) {
  const auto bytes = QJsonDocument(object).toJson();
  if (exclusive) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
      fail(path + ": " + file.errorString());
    }
    if (file.write(bytes) != bytes.size() || !file.flush()) {
      file.remove();
      fail("Failed to write " + path);
    }
  } else {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
      fail(path + ": " + file.errorString());
    }
  }
}
Rows loadCsv(const QString& path, const QStringList& requiredColumns) {
  const QString text = QString::fromUtf8(readFile(path));
  wave::CsvReader reader(text);
  QVector<QStringView> record;
  const auto invalid = "Invalid CSV: " + path;
  // 旧版先解析整份 CSV；行处理失败时仍扫描剩余语法，保留原错误优先级。
  const auto reject = [&](const QString& detail) {
    while (reader.next(record)) {
    }
    fail(reader.valid() ? detail : invalid);
  };
  if (!reader.next(record)) fail(invalid);
  QStringList header;
  header.reserve(record.size());
  for (auto cell : record) header.append(cell.toString());
  for (const auto& column : requiredColumns)
    if (header.count(column) != 1)
      reject(path + ": expected one column named " + column);
  Rows rows;
  while (reader.next(record)) {
    if (record.size() != header.size())
      reject("Wrong CSV column count: " + path);
    Row row;
    for (int i = 0; i < header.size(); ++i) {
      const auto cell = record[i];
      if (header[i] == "label") {
        row.insert(header[i], cell.toString());
        continue;
      }
      bool numeric = false;
      const double n = cell.toDouble(&numeric);
      QJsonValue parsed;
      // JSON 能无损保存 int64；超出 double 精确整数范围时仍由 JSON
      // 解析决定数值表示。
      if (numeric && std::isfinite(n) && std::abs(n) <= 9007199254740991.) {
        parsed = n;
      } else if (cell.compare(u"true", Qt::CaseInsensitive) == 0) {
        parsed = true;
      } else if (cell.compare(u"false", Qt::CaseInsensitive) == 0) {
        parsed = false;
      } else if (cell == u"null") {
        parsed = QJsonValue(QJsonValue::Null);
      } else {
        parsed = QJsonValue::fromJson(cell.toUtf8());
        if (parsed.isUndefined()) {
          parsed = numeric && std::isfinite(n) ? QJsonValue(n)
                                               : QJsonValue(cell.toString());
        }
      }
      row.insert(header[i], parsed);
    }
    rows.append(row);
  }
  if (!reader.valid()) fail(invalid);
  return rows;
}
// 含逗号、引号或换行的单元格整体加引号，内部引号翻倍；空值输出空单元格。
static QByteArray csvCell(const QJsonValue& v) {
  if (v.isUndefined() || v.isNull()) {
    return {};
  }
  auto bytes = v.isString() ? v.toString().toUtf8() : v.toJson(QJsonValue::JsonFormat::Compact);
  if (bytes.contains(',') || bytes.contains('"') || bytes.contains('\n') || bytes.contains('\r')) {
    bytes.replace("\"", "\"\"");
    return '"' + bytes + '"';
  }
  return bytes;
}
// 列顺序取各行键首次出现的顺序，缺失键输出空单元格。
// 空表不创建文件，避免留下只有表头的无意义记录。
void writeCsv(const QString& path, const Rows& rows) {
  if (rows.isEmpty()) {
    return;
  }
  QStringList keys, sortedKeys;
  for (const auto& row : rows) {
    for (auto it = row.constBegin(), end = row.constEnd(); it != end; ++it) {
      const auto key = it.keyView();
      const auto where = key.visit([&](auto view) {
        // UTF-8 视图的排序与 QString 不同，须统一为 UTF-16 才能二分查找。
        if constexpr (std::is_same_v<decltype(view), QUtf8StringView>) {
          return std::lower_bound(sortedKeys.cbegin(), sortedKeys.cend(),
                                  view.toString());
        } else {
          return std::lower_bound(sortedKeys.cbegin(), sortedKeys.cend(), view);
        }
      });
      if (where == sortedKeys.cend() || *where != key) {
        const auto name = key.toString();
        sortedKeys.insert(where, name);
        keys << name;
      }
    }
  }
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    fail(path + ": " + file.errorString());
  }
  file.write(keys.join(',').toUtf8() + '\n');
  for (const auto& row : rows) {
    QList<QByteArray> line;
    for (const auto& key : keys) {
      line << csvCell(row.value(key));
    }
    file.write(line.join(',') + '\n');
  }
  if (!file.commit()) {
    fail(path + ": " + file.errorString());
  }
}
// 采样周期取相邻间隔的中位数；尾段 Iq 误差先取有符号均值再取绝对值，窗口为末 1/4 样点（至少 1 点）。
Row traceMetrics(const Rows& rows, double hz) {
  if (rows.isEmpty() || !(hz > 0)) {
    fail("Analysis requires samples and a positive clock");
  }
  QList<double> periods;
  double duration = 0, iqPeak = 0, idPeak = 0, err2 = 0, tailErr = 0, low = infinity, high = -infinity;
  const auto tailCount = std::max<qsizetype>(1, rows.size() / 4);
  for (int i = 0; i < rows.size(); ++i) {
    const auto& r = rows[i];
    const auto tick = [](const Row& row) {
      return static_cast<quint32>(number(row.value("tick"), "tick", 0, UINT32_MAX));
    };
    if (i) {
      const double dt = quint32(tick(r) - tick(rows[i - 1])) / hz;
      periods << dt;
      duration += dt;
    } else {
      (void)tick(r);
    }
    double iq = value(r, "iq"), error = iq - value(r, "iq_ref");
    iqPeak = std::max(iqPeak, std::abs(iq));
    idPeak = std::max(idPeak, std::abs(value(r, "id")));
    err2 += error * error;
    if (i >= rows.size() - tailCount) {
      tailErr += error;
    }
    for (const auto* key : {"da", "db", "dc"}) {
      double n = value(r, key);
      low = std::min(low, n);
      high = std::max(high, n);
    }
  }
  Row result{{"duration_s", duration},
             {"samples", rows.size()},
             {"iq_peak_a", iqPeak},
             {"id_peak_a", idPeak},
             {"iq_error_rms_a", std::sqrt(err2 / rows.size())},
             {"iq_tail_error_a", std::abs(tailErr / tailCount)},
             {"duty_min", low},
             {"duty_max", high}};
  if (!periods.isEmpty()) {
    // 只需中位数：偶数个取中间两值的平均，奇数个取正中值。
    const auto mid = periods.size() / 2;
    std::nth_element(periods.begin(), periods.begin() + mid, periods.end());
    double middle = periods[mid];
    if (periods.size() % 2 == 0) {
      middle =
          (*std::max_element(periods.begin(), periods.begin() + mid) + middle) /
          2;
    }
    result["sample_period_s"] = middle;
  }
  // 五个可选指标共用一趟行扫描；类型无效时整项跳过，非有限值延后按指标顺序报错。
  struct OptionalMetric {
    QString key;
    double min = infinity, max = -infinity, squares = 0;
    int count = 0;
    bool valid = true;
    bool finite = true;
  };
  OptionalMetric optional[] = {{"position_error"},
                               {"velocity_ref"},
                               {"acceleration_ref"},
                               {"voltage_limited"},
                               {"current_limited"}};
  for (const auto& row : rows) {
    for (auto& metric : optional) {
      const auto v = row[metric.key];
      if (!v.isDouble() && !v.isBool()) {
        metric.valid = false;
        continue;
      }
      const double n = v.isBool() ? double(v.toBool()) : v.toDouble();
      if (!std::isfinite(n)) {
        metric.finite = false;
        continue;
      }
      metric.min = std::min(metric.min, n);
      metric.max = std::max(metric.max, n);
      metric.squares += n * n;
      metric.count += n != 0;
    }
  }
  for (const auto& metric : optional) {
    if (!metric.valid) {
      continue;
    }
    const QString& key = metric.key;
    if (!metric.finite) {
      fail("Invalid or missing numeric value: " + key);
    }
    if (key == "position_error") {
      result["position_error_rms_turns"] =
          std::sqrt(metric.squares / rows.size());
      result["position_error_peak_turns"] =
          std::max(std::abs(metric.min), std::abs(metric.max));
    } else if (key.endsWith("_limited")) {
      result[key + "_samples"] = metric.count;
    } else {
      QString unit = key == "velocity_ref" ? "turns_s" : "turns_s2";
      result[key + "_min_" + unit] = metric.min;
      result[key + "_max_" + unit] = metric.max;
    }
  }
  return result;
}
// 归档的旧 CSV 可能没有逐相有效标志和 ADC 窗口；仍检查 fresh 与 12 位 ADC 的非饱和区间。
bool adcValid(const Row& r, int phase, bool current) {
  const auto raw = r["raw"].toArray(), range = r["adc_range"].toArray();
  if (phase >= raw.size() || (r.contains("adc_range") && range.size() != 2)) {
    return false;
  }
  double n = number(raw[phase], "raw");
  const auto valid = [&](const QString& key) {
    if (!r.contains(key)) {
      return true;
    }
    const auto a = r[key].toArray();
    return phase < a.size() && (a[phase].toBool() || a[phase].toInt() != 0);
  };
  return flag(r, "fresh") && n >= 1 && n <= 4094 &&
         (range.isEmpty() || (n >= number(range[0], "adc_min") && n <= number(range[1], "adc_max"))) &&
         valid("raw_valid") && (!current || valid("current_valid"));
}
// 用于 gain 子命令。整段校验可避免把饱和或失步数据混入增益估算。
double meanRaw(const QString& file, int phase) {
  double sum = 0;
  int count = 0;
  for (const auto& row : loadCsv(file)) {
    if (!adcValid(row, phase)) {
      fail(file + ": invalid phase sample");
    }
    sum += row["raw"].toArray()[phase].toDouble();
    ++count;
  }
  if (!count) {
    fail(file + ": no samples");
  }
  return sum / count;
}
// 对照只整理证据；条件不同或未记录时，不能直接把差异归因于调参。
Row compareRuns(const QString& base, const QString& candidate, const QString& label) {
  const auto load = [](const QString& p) {
    return loadJson(QFileInfo(p).isDir() ? QDir(p).filePath("result.json") : p);
  };
  const Row a = load(base), b = load(candidate);
  const QString stage = a["stage"].toString();
  if (!QStringList{"P3", "P4", "trial"}.contains(stage) || b["stage"] != stage) {
    fail("Expected matching P3, P4 or trial records");
  }
  auto metrics = [&](const Row& r) { return r["metrics"].toObject()[label].toObject(); };
  const Row x = metrics(a), y = metrics(b);
  Row common, conditions, differences, parameters, changed;
  QStringList missing, unpaired;
  auto pair = [](const QJsonValue& l, const QJsonValue& r) { return QJsonArray{l, r}; };
  for (const auto& key : x.keys() + y.keys()) {
    if (x[key].isDouble() && y[key].isDouble()) {
      common[key] =
          Row{{"baseline", x[key]}, {"candidate", y[key]}, {"delta", y[key].toDouble() - x[key].toDouble()}};
    } else if (!unpaired.contains(key)) {
      unpaired << key;
    }
  }
  if (common.isEmpty()) {
    fail("No common numeric metrics for " + label);
  }
  auto condition = [&](QString key, QJsonValue l, QJsonValue r) {
    conditions[key] = pair(l, r);
    if (l != r) {
      differences[key] = pair(l, r);
    }
    const auto absent = [](QJsonValue v) {
      return v.isNull() || v.isUndefined() || (v.isString() && v.toString().isEmpty());
    };
    if (absent(l) || absent(r)) {
      missing << key;
    }
  };
  for (QString key : {"board_revision", "firmware_revision", "motor_model", "supply_voltage_v",
                      "supply_limit_a", "fixture_and_temperature"}) {
    condition("bench." + key, a["profile"]["bench"][key], b["profile"]["bench"][key]);
  }
  for (QString key : {"fw", "device_id", "board_uid", "tick_hz"}) {
    condition("info." + key, a["info"][key], b["info"][key]);
  }
  for (QString key : {"samples", "sample_period_s", "duration_s"}) {
    condition("trace." + key, x[key], y[key]);
  }
  condition("action_settings", a["trace_actions"][label], b["trace_actions"][label]);
  auto left = a["runtime_parameters"].toObject(), right = b["runtime_parameters"].toObject();
  if (left.isEmpty() || right.isEmpty()) {
    missing << "runtime_parameters";
  }
  for (const auto& key : left.keys() + right.keys()) {
    if (parameters.contains(key)) {
      continue;
    }
    parameters[key] = pair(left.value(key), right.value(key));
    if (left.value(key) != right.value(key)) {
      changed[key] = parameters[key];
    }
    if (left.value(key).isNull() || right.value(key).isNull() || !left.contains(key) ||
        !right.contains(key)) {
      missing << "runtime_parameters." + key;
    }
  }
  unpaired.sort();
  return {{"stage", stage},
          {"action", label},
          {"results", pair(a["result"], b["result"])},
          {"conditions", conditions},
          {"condition_differences", differences},
          {"unrecorded", QJsonArray::fromStringList(missing)},
          {"runtime_parameters",
           Row{{"baseline", a["runtime_parameters"]}, {"candidate", b["runtime_parameters"]}}},
          {"changed_parameters", changed},
          {"metrics", common},
          {"unpaired_metrics", QJsonArray::fromStringList(unpaired)},
          {"note", "Check supply, fixture and calibration before attributing differences to tuning."}};
}
}  // namespace bench
