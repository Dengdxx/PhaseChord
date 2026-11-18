#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSerialPort>
#include <QStringList>
#include <QTimer>

class SerialSession : public QObject {
  Q_OBJECT

 public:
  enum class Source { Serial, Calibrated, Replacement };

  explicit SerialSession(QObject* parent = nullptr);
  void select(Source source);
  bool open(const QString& port);
  void close();
  void refresh();
  void downloadTrace();
  bool connected() const;
  bool busy() const { return busy_; }

 signals:
  void reply(const QString& action, const QJsonObject& object);
  void busyChanged(bool busy);
  void disconnected(const QString& message);
  void traceDownloaded(double tick_hz, const QJsonArray& rows);
  void traceDownloadFailed(const QString& message);

 private:
  void sendNext();
  void receive(const QByteArray& bytes);
  void fail(const QString& message);
  void traceReply(const QString& action, const QJsonObject& object);
  void abortTrace(const QString& message);
  QJsonObject fixture(const QString& action) const;

  Source source_ = Source::Serial;
  QSerialPort port_;
  QTimer timeout_;
  QStringList pending_;
  QString awaiting_;
  QByteArray buffer_;
  quint64 generation_ = 0;
  bool busy_ = false;
  bool downloading_trace_ = false;
  double trace_tick_hz_ = 0;
  QJsonArray trace_rows_;
};
