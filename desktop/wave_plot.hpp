#pragma once

#include <QPointF>
#include <QString>
#include <QVector>
#include <QWidget>

#include <memory>

struct WavePlotChannel {
  QString name;
  QString unit;
  // Time in seconds, ordered by increasing sample time.
  QVector<QPointF> baseline;
  QVector<QPointF> candidate;
  bool discrete = false;
  int colorIndex = -1;  // Keep a signal's ink when neighboring channels are hidden.
};

class WavePlot : public QWidget {
 public:
  explicit WavePlot(QWidget* parent = nullptr);
  ~WavePlot() override;

  void setChannels(QVector<WavePlotChannel> channels, bool reset_view = true);
  void resetView();

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
