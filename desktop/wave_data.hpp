#pragma once

#include <QMap>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace wave {
bool csvRecords(QString text, QVector<QStringList>& records);
enum class Signal { Ia, Ib, Id, Iq, IqRef, DutyA, DutyB, DutyC, Position, Velocity,
                    VelocityRef, AccelerationRef, PositionError, State, Fault,
                    VoltageLimited, CurrentLimited };
struct SignalInfo {
    Signal signal;
    QString name;
    QString unit;
    bool discrete;
};
const QVector<SignalInfo>& signalsInfo();
struct Capture {
    QString label;
    int occurrence = 1;
    QString command;
    QVector<double> times;
    QMap<Signal, QVector<QPointF>> values;
    QVector<QPointF> series(Signal signal) const { return values.value(signal); }
    double duration() const;
};
struct Run {
    QString csvPath;
    double tickHz = 170000000;
    bool defaultTickHz = true;
    QVector<Capture> captures;
};
// Accept a trace CSV or an experiment directory. Missing values are NaN gaps.
std::optional<Run> load(const QString& path, QString& error);
}
