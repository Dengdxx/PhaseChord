#pragma once

#include <QJsonArray>
#include <QString>

namespace wave {
QString saveBoardTrace(const QString& parentDir, double tickHz, const QJsonArray& rows,
                       QString& error);
}
