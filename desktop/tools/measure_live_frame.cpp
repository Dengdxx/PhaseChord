/** @file measure_live_frame.cpp
 *  @brief 用百万点三通道滚动时窗测量 Release 工作台的收样、刷新与实际画布绘制。
 */
#include <qwt_plot.h>
#include <qwt_plot_curve.h>
#include <qwt_plot_item.h>

#include <QApplication>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QPaintEngine>
#include <QPainter>
#include <QSpinBox>
#include <QTimer>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

#include "wave/wave_page.hpp"
#include "wave/wave_plot.hpp"

using namespace Qt::StringLiterals;

namespace {
constexpr int kSamples = 1'000'000;
constexpr int kFrames = 120;
constexpr int kBatch = 6'666;  // 5 秒时窗内每秒 20 万点，约每 33 ms 到达一批。

class PaintCounter final : public QwtPlotItem {
 public:
  void draw(QPainter* painter, const QwtScaleMap&, const QwtScaleMap&,
            const QRectF&) const override {
    ++draws;
    engine = painter->paintEngine()->type();
  }
  mutable int draws = 0;
  mutable QPaintEngine::Type engine = QPaintEngine::User;
};

double Report(const char* name, std::array<double, kFrames> values) {
  std::sort(values.begin(), values.end());
  std::printf("%s: p50=%.3f p95=%.3f max=%.3f ms\n", name,
              values[kFrames / 2 - 1], values[kFrames * 95 / 100 - 1],
              values.back());
  return values.back();
}
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  const bool switching = app.arguments().contains(u"--switching"_s);
  WavePage page;
  page.setAttribute(Qt::WA_DontShowOnScreen);
  page.resize(switching ? QSize(1920, 1080) : QSize(1100, 720));
  page.show();
  app.processEvents();
  page.findChild<QSpinBox*>(u"waveHistoryLimit"_s)->setValue(kSamples);
  page.beginLive(1'000'000, 1);
  const auto timers = page.findChildren<QTimer*>(Qt::FindDirectChildrenOnly);
  const auto refresh =
      std::find_if(timers.begin(), timers.end(),
                   [](QTimer* t) { return t->interval() == 33; });
  auto* view =
      dynamic_cast<WavePlot*>(page.findChild<QWidget*>(u"wavePlotPanel"_s));
  auto* chart = view ? view->findChild<QwtPlot*>() : nullptr;
  if (refresh == timers.end() || !chart ||
      chart->itemList(QwtPlotItem::Rtti_PlotCurve).size() != 3) {
    std::fprintf(stderr,
                 "Expected the live timer and the three current curves.\n");
    return 1;
  }
  // 手动触发同一个刷新槽，让慢帧也获得独立样本批次，避免计时器合并超期帧。
  (*refresh)->stop();
  PaintCounter paint;
  paint.attach(chart);
  int sample = 0;
  const auto append = [&] {
    const double rail = sample % 2 ? 1.0 : -1.0;
    page.appendLiveSample({{u"tick"_s, sample * 5},
                           {u"cycle"_s, sample},
                           {u"iq"_s, switching ? rail : 0.01 * (sample % 256)},
                           {u"iq_ref"_s, switching ? -0.85 * rail : 1.0},
                           {u"id"_s, switching ? 0.7 * rail : 0.0}});
    ++sample;
  };
  const auto draw = [&] {
    const int previous = paint.draws;
    QMetaObject::invokeMethod(*refresh, "timeout", Qt::DirectConnection);
    app.processEvents();
    const double last_time = (sample - 1) * 5e-6;
    return paint.draws > previous && std::abs(view->visibleTimeRange().second -
                                              std::max(5.0, last_time)) < 1e-8;
  };
  for (int i = 0; i < kSamples; ++i) append();
  QElapsedTimer timer;
  timer.start();
  if (!draw()) {
    std::fprintf(stderr, "The initial live window was not painted.\n");
    return 1;
  }
  const double first_frame_ms = timer.nsecsElapsed() / 1e6;
  for (auto* item : chart->itemList(QwtPlotItem::Rtti_PlotCurve)) {
    if (static_cast<QwtPlotCurve*>(item)->dataSize() != kSamples) {
      std::fprintf(stderr, "The curve does not expose all original samples.\n");
      return 1;
    }
  }
  const char* backend = paint.engine == QPaintEngine::Raster    ? "raster"
                        : paint.engine == QPaintEngine::OpenGL2 ? "OpenGL"
                                                                : "other";
  std::printf(
      "platform=%s paint=%s size=%dx%d switching=%d history=%d batch=%d "
      "frames=%d first-full-frame=%.3f ms\n",
      qPrintable(app.platformName()), backend, page.width(), page.height(),
      switching, kSamples, kBatch, kFrames, first_frame_ms);
  std::array<double, kFrames> frames{}, totals{};
  std::printf("frame,ingest_ms,refresh_and_paint_ms,total_ms\n");
  for (int i = 0; i < kFrames; ++i) {
    timer.start();
    for (int j = 0; j < kBatch; ++j) append();
    const qint64 ingest = timer.nsecsElapsed();
    if (!draw()) {
      std::fprintf(stderr, "Frame %d did not paint the new window.\n", i + 1);
      return 1;
    }
    const qint64 total = timer.nsecsElapsed();
    totals[i] = total / 1e6;
    frames[i] = (total - ingest) / 1e6;
    std::printf("%d,%.3f,%.3f,%.3f\n", i + 1, ingest / 1e6, frames[i],
                totals[i]);
  }
  const double slowest_frame = Report("refresh and paint", frames);
  Report("ingest through paint", totals);
  return std::max(first_frame_ms, slowest_frame) <= 33.0 ? 0 : 2;
}
