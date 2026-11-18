#include "wave_data.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>
#include <limits>

namespace wave {
const QVector<SignalInfo>& signalsInfo()
{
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
        {Signal::CurrentLimited, "current_limited", "", true}};
    return list;
}

double Capture::duration() const
{
    return times.isEmpty() ? 0 : times.last();
}

// Quoted fields, including action labels, may contain commas, quotes and newlines.
bool csvRecords(QString text, QVector<QStringList>& records)
{
    if (text.startsWith(QChar(0xfeff))) text.remove(0, 1);
    QStringList row;
    QString cell;
    bool quoted = false;
    bool closed = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (quoted) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') { cell += '"'; ++i; }
                else { quoted = false; closed = true; }
            } else cell += c;
        } else if (c == ',') {
            row.append(cell); cell.clear(); closed = false;
        } else if (c == '\r' || c == '\n') {
            row.append(cell);
            if (row.size() != 1 || !cell.isEmpty()) records.append(row);
            row.clear(); cell.clear(); closed = false;
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
        } else if (c == '"' && cell.isEmpty() && !closed) quoted = true;
        else {
            if (closed || c == '"') return false;
            cell += c;
        }
    }
    if (quoted) return false;
    if (!row.isEmpty() || !cell.isEmpty() || closed) { row.append(cell); records.append(row); }
    return true;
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
    // result.json describes its sibling trace.csv, not arbitrary CSVs copied alongside it.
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
            run.tickHz = tick.toDouble(0);
            if (!std::isfinite(run.tickHz) || run.tickHz <= 0) {
                error = QStringLiteral("result.json info.tick_hz 必须是正数"); return {};
            }
            run.defaultTickHz = false;
        }
    }
    QVector<QStringList> records;
    if (!csvRecords(QString::fromUtf8(file.readAll()), records) || records.isEmpty()) {
        error = QStringLiteral("CSV 格式无效或文件为空"); return {};
    }
    const auto header = records.takeFirst();
    for (const auto& required : {"label", "sample", "tick"}) {
        if (header.count(required) != 1) {
            error = QStringLiteral("trace.csv 缺少或重复列 %1").arg(required); return {};
        }
    }
    QMap<Signal, int> columns;
    for (const auto& signal : signalsInfo()) {
        if (header.count(signal.name) > 1) { error = QStringLiteral("CSV 包含重复信号列"); return {}; }
        const int index = header.indexOf(signal.name);
        if (index >= 0) columns.insert(signal.signal, index);
    }
    if (columns.isEmpty()) { error = QStringLiteral("CSV 没有波形信号列"); return {}; }
    QMap<QString, int> occurrences;
    quint64 lastSample = 0, elapsed = 0;
    quint32 lastTick = 0;
    std::optional<quint32> lastCycle;
    const int labelColumn = header.indexOf("label"), sampleColumn = header.indexOf("sample"), tickColumn = header.indexOf("tick");
    const int cycleColumn = header.indexOf("cycle");
    for (qsizetype rowNumber = 0; rowNumber < records.size(); ++rowNumber) {
        const auto& row = records[rowNumber];
        auto invalid = [&]() -> std::optional<Run> {
            error = QStringLiteral("CSV 第 %1 条记录数据无效").arg(rowNumber + 2); return {};
        };
        if (row.size() != header.size()) return invalid();
        bool sampleOk = false, tickOk = false;
        const quint64 sample = row[sampleColumn].toULongLong(&sampleOk);
        const quint64 tick = row[tickColumn].toULongLong(&tickOk);
        const QString label = row[labelColumn];
        if (!sampleOk || !tickOk || tick > std::numeric_limits<quint32>::max() || label.isEmpty()) return invalid();
        const bool newCapture = run.captures.isEmpty() || run.captures.last().label != label || sample == 0;
        if (!newCapture && sample <= lastSample) return invalid();
        std::optional<quint32> cycle;
        if (cycleColumn >= 0) {
            bool cycleOk = false;
            const auto parsed = row[cycleColumn].toULongLong(&cycleOk);
            if (cycleOk && parsed <= std::numeric_limits<quint32>::max()) cycle = static_cast<quint32>(parsed);
        }
        const double decimation = metadata.value("trace_actions").toObject().value(label).toObject().value("decimation").toDouble();
        const bool knownDecimation = decimation > 0 && decimation <= std::numeric_limits<quint32>::max() &&
                                     std::floor(decimation) == decimation;
        const bool missingCycles = knownDecimation && cycleColumn >= 0 &&
            (!cycle || !lastCycle || static_cast<quint32>(*cycle - *lastCycle) != decimation);
        const bool gap = !newCapture && (sample - lastSample > 1 || missingCycles);
        if (newCapture) {
            Capture capture;
            capture.label = label;
            capture.occurrence = ++occurrences[label];
            capture.command = metadata.value("trace_actions").toObject().value(label).toObject().value("command").toString();
            run.captures.append(capture);
            elapsed = 0;
        } else elapsed += static_cast<quint32>(static_cast<quint32>(tick) - lastTick);
        auto& capture = run.captures.last();
        const double time = static_cast<double>(elapsed) / run.tickHz;
        capture.times.append(time);
        for (auto it = columns.cbegin(); it != columns.cend(); ++it) {
            const QString value = row[it.value()].trimmed();
            double number = std::numeric_limits<double>::quiet_NaN();
            bool ok = value.isEmpty();
            if (value.compare("true", Qt::CaseInsensitive) == 0) { number = 1; ok = true; }
            else if (value.compare("false", Qt::CaseInsensitive) == 0) { number = 0; ok = true; }
            else if (!value.isEmpty()) { number = value.toDouble(&ok); }
            if (!ok || std::isinf(number)) return invalid();
            auto& points = capture.values[it.key()];
            // Keep both real boundary samples while breaking unknown intervals and single-turn wraps.
            const bool positionWrap = it.key() == Signal::Position && !points.isEmpty() &&
                                      std::abs(points.last().y() - number) > 0.5;
            if (gap || positionWrap)
                points.append(QPointF(time, std::numeric_limits<double>::quiet_NaN()));
            points.append(QPointF(time, number));
        }
        lastSample = sample;
        lastTick = static_cast<quint32>(tick);
        lastCycle = cycle;
    }
    if (run.captures.isEmpty()) { error = QStringLiteral("CSV 没有采样记录"); return {}; }
    for (auto& capture : run.captures) {
        for (auto it = capture.values.begin(); it != capture.values.end();) {
            bool present = false;
            for (const auto& point : it.value()) present |= std::isfinite(point.y());
            if (!present) it = capture.values.erase(it); else ++it;
        }
    }
    return run;
}
}
