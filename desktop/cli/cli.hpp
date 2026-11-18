#pragma once

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QSerialPort>
#include <QStringList>
#include <functional>
#include <limits>
#include <stdexcept>

namespace bench {
using Row = QJsonObject;
using Rows = QList<Row>;
using Predicate = std::function<bool(const Row&)>;
constexpr double infinity = std::numeric_limits<double>::infinity();

struct UsageError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
[[noreturn]] void fail(const QString& message);
void print(const QString& message);
void printJson(const Row& value);
double number(const QJsonValue& v, const QString& name, double low = -infinity, double high = infinity);
double value(const Row& row, const QString& key);
bool flag(const Row& row, const QString& key);
QString decimal(double n);
Row loadJson(const QString& path);
void writeJson(const QString& path, const Row& object, bool exclusive = false);
Rows loadCsv(const QString& path, const QStringList& requiredColumns = {});
void writeCsv(const QString& path, const Rows& rows);
Row traceMetrics(const Rows& rows, double hz);
Row compareRuns(const QString& base, const QString& candidate, const QString& label);
double meanRaw(const QString& file, int phase);
bool adcValid(const Row& row, int phase, bool current = false);
void checkInterrupted();

class Console {
 public:
  virtual ~Console() = default;
  virtual void open(const QString& name);
  virtual Row exchange(const QString& command, int timeoutMs = 500);
  virtual bool emergencyStop();

 private:
  QSerialPort port_;
};

struct Arguments {
  QString command, action;
  QStringList positional;
  QMap<QString, QString> options;
  bool has(const QString& key) const {
    return options.contains(key);
  }
  QString get(const QString& key, const QString& fallback = {}) const {
    return options.value(key, fallback);
  }
  QString require(const QString& key) const;
  double numeric(const QString& key, double low, double high) const;
};

int runCli(QStringList args);
int runCli(QStringList args, Console& console);
Row exchangeLine(QIODevice& port, const QString& command, int timeoutMs);
Row identifyMechanics(const Arguments& args, QStringList labels);
int runConfig(const Arguments& args, Console& port);
int runExperiment(const Arguments& args, Console& port);
Row ready(Console& console, const QString& action);
const QMap<QString, QStringList>& stageDescriptions();
}  // namespace bench
