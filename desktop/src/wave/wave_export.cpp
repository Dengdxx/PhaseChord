/** @file wave_export.cpp
 *  @brief 将板上录波及其时基写入工作台可回读的试验目录。
 */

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
// JSON 数值没有整型类型：要求是有限、非负且不大于 maximum 的数学整数。
static bool unsignedInteger(const QJsonValue& value, double maximum)
{
    const double number = value.toDouble(-1);
    return value.isDouble() && std::isfinite(number) && number >= 0 &&
           number <= maximum && std::floor(number) == number;
}

// flag 额外接受 JSON 布尔并写成 0/1；discrete 只接受 0..255 的整数码值
// （flag 限 0/1），其余值导出为空单元格。普通数值用 17 位有效数字保证 double 往返。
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
    // 时基和采样记录是整份文件的前提，任一无效就不创建目录。
    if (!std::isfinite(tickHz) || tickHz <= 0 || rows.isEmpty()) {
        error = QStringLiteral("板内录波需要有效时基和采样记录"); return {};
    }
    QDir parent(parentDir);
    if (!QFileInfo(parent.absolutePath()).isDir()) {
        error = QStringLiteral("请选择已存在的父目录"); return {};
    }
    // 板内回包不带动作标签；固定标签配合 result.json 中的 trigger_command_known=false，
    // 表明这轮录波不能当作两轮相同动作的对比凭证。
    const QString label = QStringLiteral("board_trace_unknown");
    // 旧版板内录波没有 ADC 扩展字段，导出沿用原有列。
    const auto legacy_signals = signalsInfo().first(static_cast<qsizetype>(Signal::AdcA));
    QByteArray csv("label,sample,tick,cycle");
    for (const auto& signal : legacy_signals) csv += ',' + signal.name.toUtf8();
    csv += '\n';
    for (qsizetype i = 0; i < rows.size(); ++i) {
        const auto row = rows[i].toObject();
        // 非对象、ok=false 或 tick 非法时整轮导出失败，不能把未知时间轴静默写成 0。
        if (!rows[i].isObject() || row.value("ok") == QJsonValue(false) ||
            !unsignedInteger(row.value("tick"), std::numeric_limits<quint32>::max())) {
            error = QStringLiteral("第 %1 条板内采样缺少有效 tick 或读取失败").arg(i + 1); return {};
        }
        // tick 是板上 32 位计时器；sample 用行号还原 0..n-1 的采集顺序。
        csv += label.toUtf8() + ',' + QByteArray::number(i) + ',' +
               QByteArray::number(row.value("tick").toDouble(), 'f', 0) + ',';
        // cycle 缺失或非法时留空。
        if (unsignedInteger(row.value("cycle"), std::numeric_limits<quint32>::max()))
            csv += QByteArray::number(row.value("cycle").toDouble(), 'f', 0);
        for (const auto& signal : legacy_signals) {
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
    // mkdir 原子占用目录名；名字已存在时加序号重试，失败且目标不存在时直接报错。
    for (unsigned suffix = 1; !parent.mkdir(name); ++suffix) {
        if (!parent.exists(name)) { error = QStringLiteral("无法在父目录创建录波目录"); return {}; }
        name = stem + '-' + QString::number(suffix);
    }
    const QString directory = parent.absoluteFilePath(name);
    const QString csvPath = QDir(directory).filePath("trace.csv");
    const QString jsonPath = QDir(directory).filePath("result.json");
    // NewOnly 保证每个输出文件都是新建的。任一写入失败便尝试清理本次输出。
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
