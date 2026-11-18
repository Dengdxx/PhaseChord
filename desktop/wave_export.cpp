#include "wave_export.hpp"
#include "wave_data.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>
#include <limits>

namespace wave {
static bool unsignedInteger(const QJsonValue& value, double maximum)
{
    const double number = value.toDouble(-1);
    return value.isDouble() && std::isfinite(number) && number >= 0 &&
           number <= maximum && std::floor(number) == number;
}

static QByteArray optionalNumber(const QJsonValue& value, bool discrete = false,
                                 bool flag = false)
{
    if (flag && value.isBool()) return value.toBool() ? "1" : "0";
    if (!value.isDouble() || !std::isfinite(value.toDouble())) return {};
    if (discrete && !unsignedInteger(value, flag ? 1 : 255)) return {};
    return QByteArray::number(value.toDouble(), 'g', 17);
}

QString saveBoardTrace(const QString& parentDir, double tickHz, const QJsonArray& rows,
                       QString& error)
{
    error.clear();
    if (!std::isfinite(tickHz) || tickHz <= 0 || rows.isEmpty()) {
        error = QStringLiteral("板内录波需要有效时基和采样记录"); return {};
    }
    QDir parent(parentDir);
    if (!QFileInfo(parent.absolutePath()).isDir()) {
        error = QStringLiteral("请选择已存在的父目录"); return {};
    }
    const QString label = QStringLiteral("board_trace_unknown");
    QByteArray csv("label,sample,tick,cycle");
    for (const auto& signal : signalsInfo()) csv += ',' + signal.name.toUtf8();
    csv += '\n';
    for (qsizetype i = 0; i < rows.size(); ++i) {
        const auto row = rows[i].toObject();
        if (!rows[i].isObject() || row.value("ok") == QJsonValue(false) ||
            !unsignedInteger(row.value("tick"), std::numeric_limits<quint32>::max())) {
            error = QStringLiteral("第 %1 条板内采样缺少有效 tick 或读取失败").arg(i + 1); return {};
        }
        csv += label.toUtf8() + ',' + QByteArray::number(i) + ',' +
               QByteArray::number(row.value("tick").toDouble(), 'f', 0) + ',';
        if (unsignedInteger(row.value("cycle"), std::numeric_limits<quint32>::max()))
            csv += QByteArray::number(row.value("cycle").toDouble(), 'f', 0);
        for (const auto& signal : signalsInfo()) {
            const bool flag = signal.signal == Signal::VoltageLimited || signal.signal == Signal::CurrentLimited;
            csv += ',' + optionalNumber(row.value(signal.name), signal.discrete, flag);
        }
        csv += '\n';
    }
    const QString note = QStringLiteral("板内录波下载；触发命令未知，动作条件未记录，不能作为两轮相同动作的凭证。");
    const QJsonObject metadata{
        {"info", QJsonObject{{"tick_hz", tickHz}}},
        {"source", "board_trace"},
        {"timestamp", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"trigger_command_known", false}, {"note", note},
        {"trace_actions", QJsonObject{{label, QJsonObject{{"command", QJsonValue::Null},
                                                        {"trigger_command_known", false}, {"note", note}}}}}};
    const QByteArray json = QJsonDocument(metadata).toJson(QJsonDocument::Indented);
    const QString stem = QStringLiteral("board-trace-%1").arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz"));
    QString name = stem;
    for (unsigned suffix = 1; !parent.mkdir(name); ++suffix) {
        if (!parent.exists(name)) { error = QStringLiteral("无法在父目录创建录波目录"); return {}; }
        name = stem + '-' + QString::number(suffix);
    }
    const QString directory = parent.absoluteFilePath(name);
    const QString csvPath = QDir(directory).filePath("trace.csv");
    const QString jsonPath = QDir(directory).filePath("result.json");
    auto write = [&](const QString& path, const QByteArray& contents) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
            file.write(contents) != contents.size() || !file.flush()) {
            error = file.errorString(); return false;
        }
        return true;
    };
    if (!write(csvPath, csv) || !write(jsonPath, json)) {
        QFile::remove(csvPath);
        QFile::remove(jsonPath);
        parent.rmdir(name);
        return {};
    }
    return directory;
}
}
