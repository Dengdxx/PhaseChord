/** @file wave_data.cpp
 *  @brief 解析录波 CSV 和试验元数据，按板上时基恢复波形。
 */

#include "wave_data.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringView>
#include <cmath>
#include <limits>
#include <utility>

namespace wave {
const QVector<SignalInfo>& signalsInfo()
{
    // 实机 trace get 和模型录波使用相同的信号列名，便于用同一流程导入。
    static const QVector<SignalInfo> list{
        {Signal::Ia, "ia", "A", false}, {Signal::Ib, "ib", "A", false},
        {Signal::Id, "id", "A", false}, {Signal::Iq, "iq", "A", false},
        {Signal::IqRef, "iq_ref", "A", false},
        {Signal::DutyA, "da", "", false}, {Signal::DutyB, "db", "", false},
        {Signal::DutyC, "dc", "", false}, {Signal::Position, "position", "turn", false},
        {Signal::Velocity, "velocity", "turn/s", false},
        {Signal::VelocityRef, "velocity_ref", "turn/s", false},
        {Signal::AccelerationRef, "acceleration_ref", "turn/s²", false},
        {Signal::PositionError, "position_error", "turn", false},
        {Signal::State, "state", "", true}, {Signal::Fault, "fault", "", true},
        {Signal::VoltageLimited, "voltage_limited", "", true},
        {Signal::CurrentLimited, "current_limited", "", true},
        {Signal::AdcA, "adc_a", "码", false}, {Signal::AdcB, "adc_b", "码", false},
        {Signal::AdcC, "adc_c", "码", false}};
    return list;
}

double Capture::duration() const
{
    return times.isEmpty() ? 0 : times.last();
}

namespace {
// 同一条记录的普通字段借用原文，带转义的字段借用本行解码缓冲。下次读取前须用完这些视图。
class CsvReader {
 public:
  explicit CsvReader(QStringView text) : text_(text) {
    if (text_.startsWith(QChar(0xfeff))) text_.slice(1);
  }

  bool next(QVector<QStringView>& row) {
    while (offset_ < text_.size()) {
      row.clear();
      decoded_.clear();
      QChar separator;
      do {
        QStringView value;
        if (!field(value)) {
          valid_ = false;
          return false;
        }
        row.append(value);
        if (offset_ == text_.size()) return true;
        separator = text_[offset_++];
      } while (separator == ',');

      if (separator == '\r' && offset_ < text_.size() && text_[offset_] == '\n')
        ++offset_;
      // 只有单个空单元格且以换行结束的记录按空行丢弃。
      if (row.size() != 1 || !row.first().isEmpty()) return true;
    }
    return false;
  }

  bool valid() const { return valid_; }

 private:
  static bool delimiter(QChar c) { return c == ',' || c == '\r' || c == '\n'; }

  bool field(QStringView& value) {
    if (offset_ == text_.size() || text_[offset_] != '"') {
      const auto start = offset_;
      while (offset_ < text_.size() && !delimiter(text_[offset_])) {
        if (text_[offset_] == '"') return false;
        ++offset_;
      }
      value = text_.sliced(start, offset_ - start);
      return true;
    }

    auto start = ++offset_;
    QString decoded;
    while ((offset_ = text_.indexOf('"', start)) >= 0) {
      const auto part = text_.sliced(start, offset_ - start);
      ++offset_;
      if (offset_ < text_.size() && text_[offset_] == '"') {
        decoded += part;
        decoded += '"';
        start = ++offset_;
        continue;
      }
      if (offset_ < text_.size() && !delimiter(text_[offset_])) return false;
      if (decoded.isEmpty()) {
        value = part;
      } else {
        decoded += part;
        decoded_.append(std::move(decoded));
        value = decoded_.last();
      }
      return true;
    }
    return false;
  }

  QStringView text_;
  qsizetype offset_ = 0;
  bool valid_ = true;
  QVector<QString> decoded_;
};

QStringList ownRow(const QVector<QStringView>& row) {
  QStringList result;
  result.reserve(row.size());
  for (auto cell : row) result.append(cell.toString());
  return result;
}
}  // namespace

bool csvRecords(QString text, QVector<QStringList>& records) {
  CsvReader reader(text);
  QVector<QStringView> row;
  while (reader.next(row)) records.append(ownRow(row));
  return reader.valid();
}

std::optional<Run> load(const QString& path, QString& error)
{
    error.clear();
    Run run;
    run.csvPath = QFileInfo(path).isDir() ? QDir(path).filePath("trace.csv") : path;
    QFile file(run.csvPath);
    if (!file.open(QIODevice::ReadOnly)) { error = file.errorString(); return {}; }
    QJsonObject metadata;
    QFile result(QFileInfo(run.csvPath).dir().filePath("result.json"));
    // 按约定文件名关联元数据，避免独立 CSV 误用旁边另一份记录的时基。
    if (QFileInfo(run.csvPath).fileName() == QStringLiteral("trace.csv") && result.exists()) {
        if (!result.open(QIODevice::ReadOnly)) { error = result.errorString(); return {}; }
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(result.readAll(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            error = QStringLiteral("result.json 格式无效"); return {};
        }
        metadata = document.object();
        const auto tick = metadata.value("info").toObject().value("tick_hz");
        if (!tick.isUndefined()) {
            // 显式时基必须是正有限数；缺失时保留板卡缺省的 170 MHz。
            run.tickHz = tick.toDouble(0);
            if (!std::isfinite(run.tickHz) || run.tickHz <= 0) {
                error = QStringLiteral("result.json info.tick_hz 必须是正数"); return {};
            }
            run.defaultTickHz = false;
        }
    }
    const QString text = QString::fromUtf8(file.readAll());
    CsvReader reader(text);
    QVector<QStringView> row;
    // 先报告 CSV 语法错误，再报告字段错误，与整份解析时的诊断顺序一致。
    const auto invalidFormat = QStringLiteral("CSV 格式无效或文件为空");
    const auto reject = [&](const QString& detail) -> std::optional<Run> {
      while (reader.next(row)) {
      }
      error = reader.valid() ? detail : invalidFormat;
      return {};
    };
    if (!reader.next(row)) {
      error = invalidFormat;
      return {};
    }
    const auto header = ownRow(row);
    // 采集分组与时间轴依赖这三列；其余列按名称识别，未知列忽略，以兼容不同固件版本。
    for (const auto& required : {"label", "sample", "tick"}) {
        if (header.count(required) != 1) {
          return reject(
              QStringLiteral("trace.csv 缺少或重复列 %1").arg(required));
        }
    }
    QMap<Signal, int> columns;
    for (const auto& signal : signalsInfo()) {
      if (header.count(signal.name) > 1)
        return reject(QStringLiteral("CSV 包含重复信号列"));
      const int index = header.indexOf(signal.name);
      if (index >= 0) columns.insert(signal.signal, index);
    }
    if (columns.isEmpty()) return reject(QStringLiteral("CSV 没有波形信号列"));
    QMap<QString, int> occurrences;
    quint64 lastSample = 0, elapsed = 0;
    quint32 lastTick = 0;
    std::optional<quint32> lastCycle;
    const int labelColumn = header.indexOf("label"), sampleColumn = header.indexOf("sample"), tickColumn = header.indexOf("tick");
    const int cycleColumn = header.indexOf("cycle");
    const auto actions = metadata.value("trace_actions").toObject();
    quint32 decimation = 0;
    qsizetype rowNumber = 1;
    while (reader.next(row)) {
      ++rowNumber;
      auto invalid = [&]() -> std::optional<Run> {
        return reject(
            QStringLiteral("CSV 第 %1 条记录数据无效").arg(rowNumber));
      };
      if (row.size() != header.size()) return invalid();
      bool sampleOk = false, tickOk = false;
      const quint64 sample = row[sampleColumn].toULongLong(&sampleOk);
      const quint64 tick = row[tickColumn].toULongLong(&tickOk);
      const QStringView label = row[labelColumn];
      if (!sampleOk || !tickOk || tick > std::numeric_limits<quint32>::max() ||
          label.isEmpty())
        return invalid();
      // label 改变或 sample 回到 0 都表示新一轮采集：多次 trace 会拼进同一份
      // CSV。
      const bool newCapture = run.captures.isEmpty() ||
                              run.captures.last().label != label || sample == 0;
      if (!newCapture && sample <= lastSample) return invalid();
      std::optional<quint32> cycle;
      if (cycleColumn >= 0) {
        // cycle 是固件按 PWM 周期递增的计数；缺少该列或值非法时按缺失处理。
        bool cycleOk = false;
        const auto parsed = row[cycleColumn].toULongLong(&cycleOk);
        if (cycleOk && parsed <= std::numeric_limits<quint32>::max())
          cycle = static_cast<quint32>(parsed);
      }
      if (newCapture) {
        Capture capture;
        capture.label = label.toString();
        capture.occurrence = ++occurrences[capture.label];
        const auto action = actions.value(label).toObject();
        capture.command = action.value("command").toString();
        // 只有 result.json 明确记录了有效分频才根据 cycle 间隔推断丢样。
        const double parsed = action.value("decimation").toDouble();
        decimation = parsed > 0 &&
                             parsed <= std::numeric_limits<quint32>::max() &&
                             std::floor(parsed) == parsed
                         ? static_cast<quint32>(parsed)
                         : 0;
        run.captures.append(std::move(capture));
        elapsed = 0;
      } else
        elapsed += static_cast<quint32>(static_cast<quint32>(tick) - lastTick);
      // sample 跳号或 cycle 间隔异常都插入断点，不补造样点。无符号差值支持
      // cycle 回绕。
      const bool missingCycles =
          decimation != 0 && cycleColumn >= 0 &&
          (!cycle || !lastCycle ||
           static_cast<quint32>(*cycle - *lastCycle) != decimation);
      const bool gap =
          !newCapture && (sample - lastSample > 1 || missingCycles);
      auto& capture = run.captures.last();
      // elapsed 累加按 32 位回绕求得的 tick 差值，再用该轮记录的时基换算成秒。
      const double time = static_cast<double>(elapsed) / run.tickHz;
      capture.times.append(time);
      for (auto it = columns.cbegin(); it != columns.cend(); ++it) {
        const auto value = row[it.value()].trimmed();
        double number = std::numeric_limits<double>::quiet_NaN();
        bool ok = value.isEmpty();
        if (value.compare(u"true", Qt::CaseInsensitive) == 0) {
          number = 1;
          ok = true;
        } else if (value.compare(u"false", Qt::CaseInsensitive) == 0) {
          number = 0;
          ok = true;
        } else if (!value.isEmpty()) {
          number = value.toDouble(&ok);
        }
        if (!ok || std::isinf(number)) return invalid();
        auto& points = capture.values[it.key()];
        // 保留两侧真实边界样点，只断线：未知区间插入 NaN，单圈位置翻转同理。
        const bool positionWrap = it.key() == Signal::Position &&
                                  !points.isEmpty() &&
                                  std::abs(points.last().y() - number) > 0.5;
        if (gap || positionWrap)
          points.append(
              QPointF(time, std::numeric_limits<double>::quiet_NaN()));
        points.append(QPointF(time, number));
      }
      lastSample = sample;
      lastTick = static_cast<quint32>(tick);
      lastCycle = cycle;
    }
    if (!reader.valid()) {
      error = invalidFormat;
      return {};
    }
    if (run.captures.isEmpty()) { error = QStringLiteral("CSV 没有采样记录"); return {}; }
    for (auto& capture : run.captures) {
        for (auto it = capture.values.begin(); it != capture.values.end();) {
            // 整列都是 NaN 说明该通道本次没有采到，删除后界面将该通道标记为不可用；
            // 中间的间隙断点不受影响。
            bool present = false;
            for (const auto& point : std::as_const(it.value())) {
              if (std::isfinite(point.y())) {
                present = true;
                break;
              }
            }
            if (!present) it = capture.values.erase(it); else ++it;
        }
    }
    return run;
}
}
