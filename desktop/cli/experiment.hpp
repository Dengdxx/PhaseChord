#pragma once
#include <QCanBusDevice>
#include <memory>

#include "cli.hpp"

namespace bench {
class CanLink {
 public:
  static std::unique_ptr<CanLink> open(const QString& backend, const QString& channel, int node);
  CanLink(std::unique_ptr<QCanBusDevice> device, int node);
  void send(int opcode, float n = 0);
  Row exchange(int opcode, float n = 0, double timeout = .2);

 private:
  std::unique_ptr<QCanBusDevice> device_;
  int node_ = 0;
};

struct Experiment {
  QString stage;
  Row profile, settings, info, metrics, parameters, actions;
  Rows checks, events, statusRows, traceRows, tableRows, canRows;
  Console& port;
  std::unique_ptr<CanLink> can;
  QElapsedTimer clock;
  bool powered = false;
  double nextPing = -1, watchdog = .5, canTimeout = 0;

  Experiment(QString stage, Row profile, Console& port);
  double seconds() const {
    return clock.nsecsElapsed() / 1e9;
  }
  double setting(QString key, double fallback = std::numeric_limits<double>::quiet_NaN(), double min = 0,
                 double max = infinity) const;
  Row call(QString command, bool allowRejected = false);
  Row status(QString label);
  double config(QString key);
  void set(QString key, double n);
  void recordParameters(const QStringList& keys);
  void ping();
  void note(QString message);
  void check(QString name, bool passed, QJsonValue detail = {});
  void pending(QString name, QString why);
  void power(QString command);
  void abort();
  Row wait(QString label, Predicate done, double timeout, bool allowFault = false);
  Rows capture(QString label, double duration, double gap = .1, bool healthy = true, Predicate bounds = {});
  Row idle(QString label, double timeout = 1);
  void stop(double timeout);
  void start(QString mode);
  Rows trace(QString label, Row action = {});
  int save(QString path, QString error);
};
bool isIdle(const Row& r);
void runStage(Experiment& b);
void runTrial(Experiment& b);
Row stepResponse(const Rows& rows, double target, double tolerance, double hz);
}  // namespace bench
