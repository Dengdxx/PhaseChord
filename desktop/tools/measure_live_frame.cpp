/** @file measure_live_frame.cpp
 *  @brief 用百万点三通道滚动时窗测量 Qt Quick
 * 工作台的收样、刷新与场景图渲染耗时。
 */

#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QJsonObject>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTimer>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string_view>

#include "appearance/appearance_model.hpp"
#include "wave/wave_view_model.hpp"

using namespace Qt::StringLiterals;

namespace {

constexpr int kSamples = 1'000'000;
constexpr int kFrames = 120;
constexpr int kBatch = 6'666;  // 5 秒时窗内每秒 20 万点，约每 33 ms 到达一批。

const char* ApiName(QSGRendererInterface::GraphicsApi api) {
  switch (api) {
    case QSGRendererInterface::Software:
      return "Software";
    case QSGRendererInterface::OpenGL:
      return "OpenGL";
    case QSGRendererInterface::Direct3D11:
      return "D3D11";
    case QSGRendererInterface::Direct3D12:
      return "D3D12";
    case QSGRendererInterface::Vulkan:
      return "Vulkan";
    case QSGRendererInterface::Metal:
      return "Metal";
    default:
      return "Other";
  }
}

double Report(const char* name, std::array<double, kFrames> values) {
  std::sort(values.begin(), values.end());
  std::printf("%s: p50=%.3f p95=%.3f max=%.3f ms\n", name,
              values[kFrames / 2 - 1], values[kFrames * 95 / 100 - 1],
              values.back());
  return values.back();
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  bool offscreen = qEnvironmentVariable("QT_QPA_PLATFORM") == u"offscreen"_s;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::string_view(argv[i]) == "-platform" &&
        std::string_view(argv[i + 1]) == "offscreen") {
      offscreen = true;
    }
  }
  if (offscreen) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }
  const bool switching = app.arguments().contains(u"--switching"_s);

  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  WaveViewModel vm;

  QQuickView view;
  view.setResizeMode(QQuickView::SizeRootObjectToView);
  view.setInitialProperties(
      {{u"controller"_s, QVariant::fromValue(vm.timePlot())}});
  view.loadFromModule(u"PhaseChord"_s, u"PcWavePlot"_s);
  if (view.status() != QQuickView::Ready) {
    std::fprintf(stderr, "Failed to load PcWavePlot QML.\n");
    return 1;
  }
  view.resize(switching ? QSize(1920, 1080) : QSize(1100, 720));
  view.show();
  QCoreApplication::processEvents();

  vm.setHistoryLimit(kSamples);
  vm.beginLive(1'000'000, 1);

  // 停止内部 33 ms
  // 自动定时刷新，确保每个批次都在同步调用下被单独测量、不合并超期帧。
  for (auto* timer : vm.findChildren<QTimer*>(Qt::FindDirectChildrenOnly)) {
    timer->stop();
  }
  auto* plot = vm.timePlot();
  if (plot->channels().size() != 3) {
    std::fprintf(stderr, "Expected the three current curves.\n");
    return 1;
  }

  std::atomic<bool> awaiting_sync{false};
  std::atomic<bool> synced_for_frame{false};
  std::atomic<int> synced_renders{0};
  QObject::connect(
      &view, &QQuickWindow::beforeSynchronizing, &view,
      [&] {
        if (awaiting_sync.exchange(false, std::memory_order_acq_rel)) {
          synced_for_frame.store(true, std::memory_order_release);
        }
      },
      Qt::DirectConnection);
  QObject::connect(
      &view, &QQuickWindow::afterRendering, &view,
      [&] {
        if (synced_for_frame.exchange(false, std::memory_order_acq_rel)) {
          synced_renders.fetch_add(1, std::memory_order_release);
        }
      },
      Qt::DirectConnection);

  int sample = 0;
  const auto append = [&] {
    const double rail = sample % 2 ? 1.0 : -1.0;
    vm.appendLiveSample({{u"tick"_s, sample * 5},
                         {u"cycle"_s, sample},
                         {u"iq"_s, switching ? rail : 0.01 * (sample % 256)},
                         {u"iq_ref"_s, switching ? -0.85 * rail : 1.0},
                         {u"id"_s, switching ? 0.7 * rail : 0.0}});
    ++sample;
  };

  const auto draw = [&] {
    const int previous = synced_renders.load(std::memory_order_acquire);
    vm.flushLiveRefresh();
    awaiting_sync.store(true, std::memory_order_release);
    QEventLoop loop;
    const auto check_done = [&] {
      if (synced_renders.load(std::memory_order_acquire) > previous) {
        loop.quit();
      }
    };
    QObject::connect(&view, &QQuickWindow::frameSwapped, &loop, check_done);
    QObject::connect(&view, &QQuickWindow::afterRendering, &loop, check_done,
                     Qt::QueuedConnection);
    QTimer::singleShot(1000, &loop, &QEventLoop::quit);
    QCoreApplication::processEvents();
    if (synced_renders.load(std::memory_order_acquire) == previous) {
      loop.exec();
    }
    const double last_time = (sample - 1) * 5e-6;
    return synced_renders.load(std::memory_order_acquire) > previous &&
           std::abs(plot->visibleTimeRange().second -
                    std::max(5.0, last_time)) < 1e-8;
  };

  for (int i = 0; i < kSamples; ++i) {
    append();
  }
  QElapsedTimer timer;
  timer.start();
  if (!draw()) {
    std::fprintf(stderr, "The initial live window was not painted.\n");
    return 1;
  }
  const double first_frame_ms = timer.nsecsElapsed() / 1e6;
  for (const auto& ch : plot->channels()) {
    if (!ch.liveSeries || ch.liveSeries->size() != kSamples) {
      std::fprintf(stderr,
                   "The channel does not expose all original samples.\n");
      return 1;
    }
  }

  const auto* ri = view.rendererInterface();
  std::printf(
      "platform=%s api=%s size=%dx%d switching=%d history=%d batch=%d "
      "frames=%d first-full-frame=%.3f ms\n",
      qPrintable(app.platformName()),
      ApiName(ri ? ri->graphicsApi() : QQuickWindow::graphicsApi()),
      view.width(), view.height(), switching, kSamples, kBatch, kFrames,
      first_frame_ms);

  std::array<double, kFrames> frames{};
  std::array<double, kFrames> totals{};
  std::printf("frame,ingest_ms,refresh_and_paint_ms,total_ms\n");
  for (int i = 0; i < kFrames; ++i) {
    timer.start();
    for (int j = 0; j < kBatch; ++j) {
      append();
    }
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
  ThemeManager::setGlobalInstance(nullptr);
  return std::max(first_frame_ms, slowest_frame) <= 33.0 ? 0 : 2;
}
