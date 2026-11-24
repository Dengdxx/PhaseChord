/** @file wave_data.hpp
 *  @brief 定义录波通道、采集记录和文件读取接口。
 */

#pragma once

#include <QMap>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace wave {
// 按 CSV 规则拆分文本，结果只追加到 records，不清空调用方已有内容。
// 支持开头的 BOM 字符、CRLF/CR/LF、引号内的逗号与换行以及 "" 转义。
// 引号未闭合、引号不在单元格开头或闭合引号后仍有字符时返回 false；此时 records 中可能已有前面解析成功的行。
bool csvRecords(QString text, QVector<QStringList>& records);
// 波形通道。枚举值兼作曲线配色索引，新增通道应追加在末尾，避免既有曲线换色。
enum class Signal { Ia, Ib, Id, Iq, IqRef, DutyA, DutyB, DutyC, Position, Velocity,
                    VelocityRef, AccelerationRef, PositionError, State, Fault,
                    VoltageLimited, CurrentLimited, AdcA, AdcB, AdcC, Count };
struct SignalInfo {
    Signal signal;
    QString name;
    QString unit;
    bool discrete;
};
// 通道元数据：name 是 trace.csv 的列名；unit 为空表示无量纲；
// discrete 通道取整数码值，曲线按阶梯绘制。
// 返回静态表，顺序同时决定 CSV 导出的列顺序和界面通道顺序。
const QVector<SignalInfo>& signalsInfo();
struct Capture {
    // 试验动作标签；板内录波固定为 board_trace_unknown。
    QString label;
    // 同一 label 在本份记录中的第几次采集，从 1 开始；基线/候选据此配对。
    int occurrence = 1;
    // result.json 中记录的原始触发命令；元数据缺失时为空。
    QString command;
    // 采样时刻（秒）。每次采集的首个样点为 0，便于两轮按首个样点对齐。
    QVector<double> times;
    // 各通道的点列 (time, value)；y 为 NaN 表示断线（缺测或单圈位置翻转）。
    QMap<Signal, QVector<QPointF>> values;
    // 该通道本次没有采到数据时返回空表。
    QVector<QPointF> series(Signal signal) const { return values.value(signal); }
    // 最后一个样点的时刻（秒）；空采集为 0。
    double duration() const;
};
struct Run {
    // 实际读取的 CSV 路径；传入目录时为其下的 trace.csv。
    QString csvPath;
    // tick 计数频率（Hz）。缺省为 G431 板上 170 MHz 定时器时钟。
    double tickHz = 170000000;
    // true 表示使用默认时基；裸 CSV 缺少时基元数据时仍可查看波形。
    bool defaultTickHz = true;
    QVector<Capture> captures;
};
// 从 CSV 文件或含 trace.csv 的试验目录读取波形记录。
// 文件须有 label、sample、tick 和至少一个已知信号列。同次采集中的 sample 递增，tick 为 32 位无符号计数。
// 相邻样点的实际间隔须小于 32 位计数器的回绕周期，超出时只能恢复间隔对该周期的余数。
// 仅当 CSV 名为 trace.csv 时读取同目录的 result.json。info.tick_hz 缺失时使用默认时基。
// 有效通道中的空单元格产生 NaN 断点。读取或校验失败时返回空并写入 error，成功则清空 error。
std::optional<Run> load(const QString& path, QString& error);
}
