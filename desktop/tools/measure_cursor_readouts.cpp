/** @file measure_cursor_readouts.cpp
 *  @brief 测量八通道双轮录波的有效游标更新及读数表行重建次数。
 */
#include <QApplication>
#include <QElapsedTimer>
#include <QTableWidget>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "wave/wave_plot.hpp"
#include "wave/wave_render.hpp"

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  setWaveCanvasHardwareEnabled(false);
  QVector<WavePlotChannel> channels;
  for (int channel = 0; channel < 8; ++channel) {
    WavePlotChannel signal;
    signal.name = QString::number(channel);
    signal.unit = QStringLiteral("A");
    for (int sample = 0; sample < 10000; ++sample) {
      signal.baseline.append(
          {sample * 0.0001, std::sin(sample * 0.01 + channel)});
    }
    signal.candidate = signal.baseline;
    channels.append(signal);
  }
  WavePlot plot;
  plot.resize(1000, 720);
  plot.setChannels(channels);
  plot.show();
  app.processEvents();
  auto* table = plot.findChild<QTableWidget*>();
  int inserted_rows = 0;
  QObject::connect(table->model(), &QAbstractItemModel::rowsInserted,
                   [&](const QModelIndex&, int first, int last) {
                     inserted_rows += last - first + 1;
                   });
  for (bool paint : {false, true}) {
    plot.setUpdatesEnabled(paint);
    plot.restoreCursors({0.1, 0.2});
    app.processEvents();
    inserted_rows = 0;
    std::vector<double> times;
    for (int repeat = 0; repeat < 60; ++repeat) {
      QElapsedTimer timer;
      timer.start();
      plot.restoreCursors({0.101 + repeat * 0.002, 0.201 + repeat * 0.002});
      if (paint) {
        app.processEvents();
      }
      times.push_back(timer.nsecsElapsed() / 1e6);
    }
    std::sort(times.begin(), times.end());
    std::printf(
        "Qt=%s paint=%s channels=8 runs=2 samples=10000 size=1000x720 "
        "DPR=%.1f repeats=60 p50=%.3f p95=%.3f max=%.3f ms inserted_rows=%d\n",
        qVersion(), paint ? "offscreen-raster" : "disabled",
        plot.devicePixelRatioF(), times[30], times[57], times.back(),
        inserted_rows);
  }
}
