/** @file wave_page_test.cpp
 *  @brief 波形页（WaveViewModel + WavePage QML）的录波回放与实时示波测试。
 */

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QJsonObject>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QWheelEvent>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "appearance/appearance_model.hpp"
#include "wave/wave_view_model.hpp"

using namespace Qt::StringLiterals;

namespace {

void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

void Write(const QString& path, const QByteArray& data) {
  QFile file(path);
  Require(file.open(QIODevice::WriteOnly) && file.write(data) == data.size(),
          "write fixture");
}

int CandidateCount(WaveViewModel& vm) {
  int count = 0;
  for (const auto& ch : vm.timePlot()->channels()) {
    if (!ch.candidate.isEmpty()) {
      ++count;
    }
  }
  return count;
}

struct CurveSnapshot {
  QString name;
  QVector<QPointF> baseline;
  QVector<QPointF> candidate;
  bool operator==(const CurveSnapshot& o) const {
    return name == o.name && baseline == o.baseline && candidate == o.candidate;
  }
};

QVector<QPointF> PlottedBaseline(const WavePlotChannel& ch) {
  if (!ch.liveSeries) {
    return ch.baseline;
  }
  QVector<QPointF> out;
  const int n = ch.liveSeries->size();
  out.reserve(n);
  for (int i = 0; i < n; ++i) {
    out.append(ch.liveSeries->sample(i));
  }
  return out;
}

QList<CurveSnapshot> Snapshot(WaveViewModel& vm) {
  QList<CurveSnapshot> result;
  for (const auto& ch : vm.plotChannels()) {
    result.append({ch.name, PlottedBaseline(ch), ch.candidate});
  }
  return result;
}

int FindChannelSignalIndex(const WaveViewModel& vm, const QString& raw_name) {
  for (const auto& item : vm.channelItems()) {
    const auto m = item.toMap();
    if (m.value(u"rawName"_s).toString() == raw_name) {
      return m.value(u"index"_s).toInt();
    }
  }
  return -1;
}

const WavePlotChannel* FindPlottedChannel(WaveViewModel& vm,
                                          const QString& name) {
  for (const auto& ch : vm.timePlot()->channels()) {
    if (ch.name == name) {
      return &ch;
    }
  }
  return nullptr;
}

template <typename Ready>
void WaitForLivePaint(WaveViewModel& vm, Ready ready) {
  if (ready()) {
    return;
  }
  vm.flushLiveRefresh();
  if (ready()) {
    return;
  }
  QEventLoop loop;
  QTimer poll;
  QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
    vm.flushLiveRefresh();
    if (ready()) {
      loop.quit();
    }
  });
  poll.start(10);
  QTimer::singleShot(2000, &loop, &QEventLoop::quit);
  loop.exec();
}

void ApplyManualRange(WaveViewModel& vm, const QString& axis_substr,
                      bool time_available, const QString& lower,
                      const QString& upper) {
  Require(vm.rangeAvailable(), "manual range unavailable");
  const auto axes = vm.collectRangeAxes();
  bool has_time = false;
  int target_idx = -1;
  for (int i = 0; i < axes.size(); ++i) {
    const QString lbl = axes[i].toMap().value(u"label"_s).toString();
    if (lbl.contains(u"时间轴"_s)) {
      has_time = true;
    }
    if (lbl.contains(axis_substr)) {
      target_idx = i;
    }
  }
  Require(has_time == time_available,
          "time range availability did not follow live mode");
  Require(target_idx >= 0, "requested axis missing from manual range options");
  QVariantList edited;
  for (int i = 0; i < axes.size(); ++i) {
    auto m = axes[i].toMap();
    if (i == target_idx) {
      m[u"minimum"_s] = upper.toDouble();
      m[u"maximum"_s] = upper.toDouble();
    }
    edited.append(m);
  }
  vm.applyManualRanges(edited);
  // 相等上下限不得被接受
  Require(vm.timePlot()->visibleTimeRange().first <
              vm.timePlot()->visibleTimeRange().second,
          "manual range accepted equal limits");
  auto m = edited[target_idx].toMap();
  m[u"minimum"_s] = lower.toDouble();
  m[u"maximum"_s] = upper.toDouble();
  edited[target_idx] = m;
  vm.applyManualRanges(edited);
}

QJsonObject LiveRow(quint32 tick, quint32 cycle, double iq) {
  return {{u"tick"_s, static_cast<qint64>(tick)},
          {u"cycle"_s, static_cast<qint64>(cycle)},
          {u"iq"_s, iq},
          {u"iq_ref"_s, 1.0},
          {u"id"_s, 0.0}};
}

}  // namespace

int main(int argc, char** argv) {
  if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
  }
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }

  QTemporaryDir directory;
  Require(directory.isValid(), "temporary directory");
  const auto base_dir = directory.filePath(u"baseline"_s);
  const auto candidate_dir = directory.filePath(u"candidate"_s);
  Require(QDir().mkpath(base_dir) && QDir().mkpath(candidate_dir),
          "fixture directories");
  Write(base_dir + u"/trace.csv"_s,
        "label,sample,tick,iq,iq_ref\n"
        "iq_positive,0,100,0,1\niq_positive,1,200,0.5,1\n"
        "iq_negative,0,300,0,-1\niq_negative,1,400,-0.5,-1\n"
        "iq_positive,0,500,0,1\niq_positive,1,600,0.6,1\n");
  Write(candidate_dir + u"/trace.csv"_s,
        "label,sample,tick,iq,iq_ref\n"
        "iq_positive,0,600,0,2\niq_positive,1,700,1.8,2\n"
        "iq_negative,0,800,0,-2\niq_negative,1,900,-1.8,-2\n");
  Write(
      base_dir + u"/result.json"_s,
      R"({"info":{"tick_hz":1000},"trace_actions":{"iq_positive":{"command":"iq 1"}}})");
  Write(
      candidate_dir + u"/result.json"_s,
      R"({"info":{"tick_hz":1000},"trace_actions":{"iq_positive":{"command":"iq 2"}}})");
  const auto other = directory.filePath(u"other.csv"_s);
  Write(other, "label,sample,tick,iq,iq_ref\nother,0,0,0,2\nother,1,100,1,2\n");
  const auto unknown = directory.filePath(u"board.csv"_s);
  Write(unknown,
        "label,sample,tick,iq,iq_ref\nboard_trace_unknown,0,0,0,2\n"
        "board_trace_unknown,1,100,1,2\n");

  QSettings settings(directory.filePath(u"wave.ini"_s), QSettings::IniFormat);
  WaveViewModel vm(&settings);

  Require(!vm.hasBaseline() && !vm.openCandidate(candidate_dir),
          "candidate accepted without baseline");
  Require(vm.plotChannels().isEmpty(), "initial candidate changed empty view");
  Require(vm.openBaseline(base_dir), "baseline directory load");
  Require(vm.actionKeyAt(vm.actionIndex()) == u"iq_positive/1"_s,
          "default positive step");
  Require(
      vm.actionOptions().value(vm.actionIndex()).contains(u"正向 Iq 阶跃"_s),
      "localized action");
  Require(vm.actionTooltip().contains(u"iq_positive"_s), "raw action tooltip");
  Require(vm.hasBaseline() && vm.plotChannels().size() == 2, "baseline plot");
  Require(vm.openCandidate(candidate_dir), "candidate directory load");
  Require(CandidateCount(vm) == 2, "matching candidate absent");
  Require(vm.statusText().contains(u"iq 1"_s) &&
              vm.statusText().contains(u"iq 2"_s),
          "comparison commands hidden");

  const auto before_toggle = Snapshot(vm);
  const int ref_sig = FindChannelSignalIndex(vm, u"iq_ref"_s);
  Require(ref_sig >= 0, "missing iq_ref signal");
  vm.toggleChannel(ref_sig);
  Require(vm.plotChannels().size() == 1, "channel visibility did not update");
  vm.toggleChannel(ref_sig);
  Require(Snapshot(vm) == before_toggle,
          "channel visibility discarded loaded samples");

  const auto source = vm.baselineSource();
  Require(!vm.openBaseline(directory.filePath(u"missing.csv"_s)),
          "missing file accepted");
  Require(!vm.openCandidate(directory.path()), "invalid experiment accepted");
  Require(vm.statusError() && vm.statusText().startsWith(u"打开失败"_s),
          "failed import must report full error");
  Require(Snapshot(vm) == before_toggle && vm.baselineSource() == source,
          "failed import changed existing plot");

  vm.setActionIndex(vm.findActionIndexByKey(u"iq_negative/1"_s));
  Require(CandidateCount(vm) == 2, "matching negative action absent");
  for (const auto& ch : vm.plotChannels()) {
    Require(ch.baseline[1].y() < 0,
            "positive samples leaked into negative action");
  }
  vm.setActionIndex(vm.findActionIndexByKey(u"iq_positive/2"_s));
  Require(CandidateCount(vm) == 0, "candidate reused wrong capture occurrence");
  vm.setActionIndex(vm.findActionIndexByKey(u"iq_positive/1"_s));
  Require(vm.openCandidate(other) && CandidateCount(vm) == 0,
          "unmatched action overlaid");
  Require(vm.statusText().contains(u"候选缺少匹配动作"_s),
          "successful import must restore alignment feedback");
  Require(vm.openCandidate(candidate_dir), "restore matching candidate");
  vm.clearCandidate();
  Require(CandidateCount(vm) == 0 && !vm.hasCandidate(),
          "clear candidate retained samples");

  Require(vm.openDemo(), "paired model resources missing");
  Require(vm.actionKeyAt(vm.actionIndex()) == u"iq_positive/1"_s &&
              CandidateCount(vm) > 0,
          "demo selection");
  Require(vm.channelsCountText().startsWith(u"3 / "_s),
          "demo current loop action should default to 3 checked channels");
  vm.applyChannelPreset(1);  // Motion
  QStringList motion_checked;
  for (const auto& item : vm.channelItems()) {
    const auto m = item.toMap();
    if (m.value(u"checked"_s).toBool()) {
      motion_checked.append(m.value(u"rawName"_s).toString());
    }
  }
  Require(motion_checked.contains(u"position"_s) &&
              motion_checked.contains(u"velocity"_s) &&
              !motion_checked.contains(u"iq"_s),
          "motion preset did not select motion channels");
  vm.applyChannelPreset(2);  // All
  Require(vm.channelsCountText().section(u" / "_s, 0, 0) ==
              vm.channelsCountText().section(u" / "_s, 1, 1),
          "all-channels preset did not check every enabled channel");
  vm.applyChannelPreset(0);  // Current
  Require(vm.channelsCountText().startsWith(u"3 / "_s),
          "current-loop preset did not restore current channels");
  Require(vm.baselineSource().contains(u"电机模型"_s) &&
              vm.candidateSource().contains(u"同一电机模型"_s),
          "model provenance");
  Require(!vm.statusText().contains(u"缺省"_s),
          "model clock mislabeled as missing");

  Require(vm.openBaseline(base_dir), "replace model baseline");
  Require(CandidateCount(vm) == 0 && !vm.hasCandidate() &&
              !vm.baselineSource().contains(u"电机模型"_s) &&
              !vm.candidateSource().contains(u"电机模型"_s),
          "model candidate/provenance leaked into external baseline");

  Require(vm.openBaseline(unknown) && vm.openCandidate(unknown),
          "unknown board fixture");
  Require(
      vm.actionOptions().value(vm.actionIndex()).contains(u"触发源未知"_s) &&
          CandidateCount(vm) == 0 && vm.statusText().contains(u"触发源未知"_s),
      "unknown board triggers not explained or treated as identical");

  Require(vm.openBaseline(base_dir) && vm.openCandidate(candidate_dir),
          "restore playback before live view");
  vm.setActionIndex(vm.findActionIndexByKey(u"iq_negative/1"_s));
  vm.setSampleIntervalMs(250);
  Require(vm.plotChannels().front().baseline[1].x() == 0.25,
          "manual playback interval did not change the time base");
  vm.setSampleIntervalMs(0);

  const int ref_x_idx = vm.findXAxisIndexBySignal(ref_sig);
  Require(ref_x_idx > 0, "missing iq_ref X axis option");
  vm.setXAxisIndex(ref_x_idx);
  Require(vm.showXyPlot() && !vm.showTimePlot(),
          "X-Y selection did not replace time view");
  vm.setXAxisIndex(0);
  vm.setAnalysisModeIndex(2);
  Require(vm.showTimePlot() && vm.showAnalysisPlot(),
          "analysis did not show with time view");
  vm.setShowPrimary(false);
  Require(!vm.showTimePlot(), "analysis could not display on its own");
  vm.setAnalysisModeIndex(0);
  Require(vm.showTimePlot() && !vm.showAnalysisPlot(),
          "closing analysis did not restore time view");

  vm.toggleChannel(ref_sig);
  const auto saved_playback = Snapshot(vm);
  vm.timePlot()->restoreCursors({0, 0.1, 0.05});
  Require(!vm.liveAvailable() && vm.isPlayback(),
          "live controls before connection");
  int starts = 0;
  int stops = 0;
  vm.setLiveControls([&starts] { ++starts; }, [&stops] { ++stops; });
  vm.setLiveAvailable(true);
  vm.toggleLive();
  Require(starts == 1 && Snapshot(vm) == saved_playback,
          "live request changed playback before acknowledgement");
  const auto live_error = u"板卡拒绝示波请求\n"_s + QString(160, u'错');
  vm.endLive(live_error);
  Require(vm.statusError() && vm.statusText() == live_error &&
              Snapshot(vm) == saved_playback,
          "live start failure was swallowed");

  vm.beginLive(1000, 10);
  for (const auto& item : vm.channelItems()) {
    const auto m = item.toMap();
    if (m.value(u"rawName"_s).toString().startsWith(u"adc_"_s)) {
      Require(!m.value(u"enabled"_s).toBool(),
              "legacy stream enabled ADC channels");
    }
  }
  Require(vm.isLive() && FindPlottedChannel(vm, u"Iq 电流"_s) != nullptr &&
              PlottedBaseline(*FindPlottedChannel(vm, u"Iq 电流"_s)).isEmpty(),
          "live waiting view");

  vm.appendLiveSample(LiveRow(0xfffffffaU, 0xfffffffaU, 0.25));
  vm.appendLiveSample(LiveRow(4, 4, 0.5));
  vm.appendLiveSample(LiveRow(24, 24, 0.75));
  WaitForLivePaint(vm, [&] {
    const auto* ch = FindPlottedChannel(vm, u"Iq 电流"_s);
    return ch && PlottedBaseline(*ch).size() == 3;
  });
  const auto* iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  auto iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts.size() == 3 && iq_pts[0] == QPointF(0, 0.25) &&
              iq_pts[1] == QPointF(0.01, 0.5) &&
              iq_pts[2] == QPointF(0.03, 0.75),
          "live wraps or missing samples changed the time axis");
  Require(vm.statusText().contains(u"缺失 1"_s),
          "missing live sample not reported");

  vm.setShowPrimary(true);
  vm.setAnalysisModeIndex(1);
  Require(vm.timePlot()->compact(), "analysis did not compact primary chart");
  vm.setAnalysisModeIndex(0);
  Require(!vm.timePlot()->compact(),
          "closing analysis did not restore primary chart");

  ApplyManualRange(vm, u"时域纵轴"_s, false, u"-2"_s, u"2"_s);
  vm.appendLiveSample(LiveRow(34, 34, 4.0));
  WaitForLivePaint(vm, [&] {
    const auto* ch = FindPlottedChannel(vm, u"Iq 电流"_s);
    return ch && PlottedBaseline(*ch).size() == 4;
  });
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(vm.timePlot()->trackYRange(0) == std::make_pair(-2.0, 2.0) && iq &&
              iq_pts.back().y() == 4.0,
          "live samples replaced manual vertical range or clipped data");

  for (quint32 tick = 44; tick <= 6024; tick += 10) {
    vm.appendLiveSample(LiveRow(tick, tick, 1.0));
  }
  WaitForLivePaint(vm, [&] { return vm.historyValue() > 0; });
  Require(vm.historyMax() > 0 && vm.historyValue() > 0,
          "live history is not at the latest window");
  vm.scrubHistory(0);
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts.front() == QPointF(0, 0.25) &&
              iq_pts.back().x() <= 5.0 && !vm.followLive(),
          "history scrub did not recover older samples or pause followLive");
  ApplyManualRange(vm, u"时间轴"_s, true, u"0.10"_s, u"0.40"_s);
  Require(vm.timePlot()->visibleTimeRange() == std::make_pair(0.1, 0.4),
          "paused live view did not accept a manual time range");

  const auto rev_paused = vm.timePlot()->dataRevision();
  const auto prior_status = vm.statusText();
  vm.appendLiveSample(LiveRow(6034, 6034, 1.25));
  WaitForLivePaint(vm, [&] { return vm.statusText() != prior_status; });
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(
      vm.timePlot()->dataRevision() == rev_paused &&
          iq_pts.front() == QPointF(0, 0.25) && vm.statusText() != prior_status,
      "sample outside paused window rebuilt plot or failed to update count");

  vm.toggleFollowLive();
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts.back() == QPointF(6.04, 1.25),
          "resuming did not show the sample from the paused interval");

  vm.setHistorySpanS(1.0);
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts.front().x() >= 5.04 &&
              vm.timePlot()->visibleTimeRange().second == 6.04 &&
              vm.timePlot()->trackYRange(0) == std::make_pair(-2.0, 2.0),
          "changing window width did not preserve right edge and vertical "
          "range");

  vm.setSampleIntervalMs(20);
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts.back() == QPointF(12.08, 1.25),
          "manual live interval was not applied");
  vm.setSampleIntervalMs(0);
  vm.setHistorySpanS(5.0);

  vm.toggleLive();
  Require(stops == 1, "live stop command not requested");
  vm.endLive({});
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts.size() <= 501 && iq_pts.front().x() >= 1.0 &&
              iq_pts.back().x() == 6.04,
          "live stop did not retain only the rolling host window");
  const auto frozen = Snapshot(vm);
  vm.appendLiveSample(LiveRow(6044, 6044, 2.0));
  Require(Snapshot(vm) == frozen, "sample after stopping modified frozen view");

  vm.returnToPlayback();
  Require(stops == 1 && vm.isPlayback() &&
              vm.actionKeyAt(vm.actionIndex()) == u"iq_negative/1"_s &&
              Snapshot(vm) == saved_playback &&
              vm.timePlot()->cursorPositions() == QVector<double>{0, 0.1, 0.05},
          "return from live lost playback state or cursors");

  const auto playback_range = vm.timePlot()->visibleTimeRange();
  ApplyManualRange(vm, u"时间轴"_s, true, u"0.01"_s, u"0.08"_s);
  Require(vm.timePlot()->visibleTimeRange() == std::make_pair(0.01, 0.08),
          "manual time entry did not set requested bounds");
  vm.resetAllViews();
  Require(vm.timePlot()->visibleTimeRange() == playback_range,
          "auto range did not restore playback window");

  vm.setChartFullScreen(true);
  Require(vm.chartFullScreen(), "full screen did not engage");
  vm.setChartFullScreen(false);
  Require(!vm.chartFullScreen(), "exiting full screen did not restore");

  // 重复 tick 下淘汰环形缓存块并保持刷新前快照不可变
  vm.setHistoryLimit(100);
  vm.beginLive(1000, 10);
  for (quint32 i = 0; i < 100; ++i) {
    vm.appendLiveSample(LiveRow(100, i * 10, i));
  }
  WaitForLivePaint(vm, [&] {
    const auto* ch = FindPlottedChannel(vm, u"Iq 电流"_s);
    return ch && PlottedBaseline(*ch).size() == 100;
  });
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  vm.toggleFollowLive();
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts.size() == 100 && iq_pts[0] == QPointF(0, 0),
          "repeated tick setup");
  vm.appendLiveSample(LiveRow(100, 1000, 100));
  WaitForLivePaint(vm, [&] {
    const auto* ch = FindPlottedChannel(vm, u"Iq 电流"_s);
    const auto pts = ch ? PlottedBaseline(*ch) : QVector<QPointF>{};
    return pts.size() == 100 && pts[99].y() == 100;
  });
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts.size() == 100 && iq_pts[0] == QPointF(0, 1) &&
              iq_pts[99] == QPointF(0, 100),
          "evicting a sample with the same tick did not update paused window");
  for (quint32 i = 101; i <= 300; ++i) {
    vm.appendLiveSample(LiveRow(100, i * 10, i));
  }
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts[0] == QPointF(0, 1) && iq_pts[99] == QPointF(0, 100),
          "trimming history modified displayed snapshot before refresh");
  WaitForLivePaint(vm, [&] {
    const auto* ch = FindPlottedChannel(vm, u"Iq 电流"_s);
    const auto pts = ch ? PlottedBaseline(*ch) : QVector<QPointF>{};
    return pts.size() == 100 && pts[99] == QPointF(0, 300);
  });
  iq = FindPlottedChannel(vm, u"Iq 电流"_s);
  iq_pts = iq ? PlottedBaseline(*iq) : QVector<QPointF>{};
  Require(iq && iq_pts.size() == 100 && iq_pts[0] == QPointF(0, 201) &&
              iq_pts[99] == QPointF(0, 300),
          "trimming across cache blocks changed live sample window");
  vm.endLive({});

  // 扩展 ADC 推流与未勾选 Position 作 X 轴的跨圈断线 XY
  vm.beginLive(1000, 10, true);
  int adc_channels = 0;
  for (const auto& item : vm.channelItems()) {
    const auto m = item.toMap();
    if (m.value(u"rawName"_s).toString().startsWith(u"adc_"_s)) {
      Require(m.value(u"enabled"_s).toBool(),
              "ADC channel unavailable on extended stream");
      vm.toggleChannel(m.value(u"index"_s).toInt());
      ++adc_channels;
    }
  }
  Require(adc_channels == 3, "expected three ADC channels");
  auto raw_first = LiveRow(0, 0, 0.25);
  raw_first.insert(u"adc_a"_s, 0);
  raw_first.insert(u"adc_b"_s, 4095);
  raw_first.insert(u"adc_c"_s, 2048);
  raw_first.insert(u"position"_s, 0.98);
  auto raw_second = LiveRow(10, 10, 0.25);
  raw_second.insert(u"position"_s, 0.02);
  vm.appendLiveSample(raw_first);
  vm.appendLiveSample(raw_second);
  WaitForLivePaint(vm, [&] {
    const auto* ch = FindPlottedChannel(vm, u"Iq 电流"_s);
    return ch && PlottedBaseline(*ch).size() == 2;
  });
  int adc_curves = 0;
  for (const auto& ch : vm.timePlot()->channels()) {
    if (ch.name.contains(u"ADC 原始码"_s)) {
      const double expected[] = {0, 4095, 2048};
      const int phase = ch.name.at(0).unicode() - u'A';
      const auto pts = PlottedBaseline(ch);
      Require(phase >= 0 && phase < 3 && pts.size() == 2 &&
                  pts[0].y() == expected[phase] && std::isnan(pts[1].y()),
              "ADC curve lost a sample or joined missing data");
      ++adc_curves;
    }
  }
  Require(adc_curves == 3, "expected three plotted ADC curves");

  const int pos_sig = FindChannelSignalIndex(vm, u"position"_s);
  const int pos_x_idx = vm.findXAxisIndexBySignal(pos_sig);
  Require(pos_x_idx > 0, "missing position channel for XY");
  vm.setXAxisIndex(pos_x_idx);
  bool found_live_xy = false;
  for (int sp = 0; sp < vm.xyPlot()->subplotCount(); ++sp) {
    for (int ci = 0; ci < vm.xyPlot()->subplotCurveCount(sp); ++ci) {
      if (vm.xyPlot()->subplotCurveLegend(sp, ci).contains(u"Iq 电流"_s) &&
          !vm.xyPlot()->subplotCurveCandidate(sp, ci)) {
        const auto pts = vm.xyPlot()->subplotCurveSamples(sp, ci).points;
        found_live_xy = pts.size() == 3 && pts[0] == QPointF(0.98, 0.25) &&
                        std::isnan(pts[1].y()) && pts[2] == QPointF(0.02, 0.25);
      }
    }
  }
  Require(found_live_xy,
          "live XY lost an unchecked X channel or the position wrap");

  // 验证不手工调用 flushLiveRefresh() 时，真实内部刷新定时器仍可自动更新曲线。
  auto raw_third = LiveRow(20, 20, 0.5);
  raw_third.insert(u"position"_s, 0.25);
  vm.appendLiveSample(raw_third);
  {
    QEventLoop loop;
    QTimer poll;
    QElapsedTimer clock;
    clock.start();
    bool timer_updated = false;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
      const auto* ch = FindPlottedChannel(vm, u"Iq 电流"_s);
      if (ch && PlottedBaseline(*ch).size() == 3) {
        timer_updated = true;
        loop.quit();
        return;
      }
      if (clock.elapsed() >= 500) {
        loop.quit();
      }
    });
    poll.start(10);
    loop.exec();
    Require(timer_updated,
            "live refresh timer did not automatically plot appended sample");
  }
  vm.endLive({});

  // 验证 WavePage QML 在全屏切换时隐藏侧栏
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  QQuickView view;
  view.setResizeMode(QQuickView::SizeRootObjectToView);
  view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
  view.loadFromModule(u"PhaseChord"_s, u"WavePage"_s);
  Require(view.status() == QQuickView::Ready, "WavePage QML failed to load");
  view.resize(1100, 720);
  view.show();
  QCoreApplication::processEvents();
  auto* ch_panel = view.rootObject()->findChild<QQuickItem*>(u"channelPanel"_s);
  Require(ch_panel && ch_panel->isVisible(), "channelPanel missing or hidden");
  vm.setChartFullScreen(true);
  QCoreApplication::processEvents();
  Require(!ch_panel->isVisible(),
          "chartFullScreen did not hide channel panel in WavePage QML");
  vm.setChartFullScreen(false);
  QCoreApplication::processEvents();
  Require(ch_panel->isVisible(),
          "exiting chartFullScreen did not restore channel panel");

  // 已有候选时能直接换一份；全屏时读数和“清除游标”跟着图走。
  vm.openDemo();
  QCoreApplication::processEvents();
  const auto item = [&](const QString& name) {
    auto* found = view.rootObject()->findChild<QQuickItem*>(name);
    Require(found != nullptr, qPrintable(u"missing "_s + name));
    return found;
  };
  Require(vm.hasCandidate() && item(u"waveOpenCandidate"_s)->isVisible() &&
              item(u"waveClearCandidate"_s)->isVisible(),
          "a loaded candidate must be replaceable as well as removable");
  auto* readouts = item(u"waveReadouts"_s);
  vm.timePlot()->addCursorAt(0.001);
  QCoreApplication::processEvents();
  Require(vm.timePlot()->hasCursors() && !readouts->isVisible(),
          "the channel panel already shows readouts beside the plot");
  vm.setChartFullScreen(true);
  QCoreApplication::processEvents();
  Require(readouts->isVisible(), "full screen must keep cursor readouts");
  QMetaObject::invokeMethod(item(u"waveReadoutsClear"_s), "clicked");
  QCoreApplication::processEvents();
  Require(!vm.timePlot()->hasCursors() && !readouts->isVisible(),
          "full screen must be able to clear cursors");
  vm.setChartFullScreen(false);

  // 双击图的边缘和按 F11 一样，切换全屏。
  auto* plot_panel = item(u"wavePlotPanel"_s);
  for (const bool expanded : {true, false}) {
    QCoreApplication::processEvents();
    Q_UNUSED(view.grabWindow());
    const QPointF edge = plot_panel->mapToScene(QPointF(4, 40));
    // 顺序和系统送来的一致：第二次按下之后才补一个双击事件。
    for (const auto type :
         {QEvent::MouseButtonPress, QEvent::MouseButtonRelease,
          QEvent::MouseButtonPress, QEvent::MouseButtonDblClick,
          QEvent::MouseButtonRelease}) {
      QMouseEvent mouse(
          type, edge, view.mapToGlobal(edge), Qt::LeftButton,
          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
          Qt::NoModifier);
      QCoreApplication::sendEvent(&view, &mouse);
    }
    Require(vm.chartFullScreen() == expanded,
            "double-clicking the plot edge must toggle full screen");
  }

  // 窄窗口里图和通道表上下排，滚轮要能滚到通道表。
  view.resize(700, 560);
  QCoreApplication::processEvents();
  Q_UNUSED(view.grabWindow());
  const QPointF over_tools(200, 30);
  QWheelEvent wheel(over_tools, view.mapToGlobal(over_tools), {}, {0, -480},
                    Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
  const qreal before = ch_panel->mapToScene(QPointF{}).y();
  QCoreApplication::sendEvent(&view, &wheel);
  QElapsedTimer scrolling;
  scrolling.start();
  while (ch_panel->mapToScene(QPointF{}).y() >= before &&
         scrolling.elapsed() < 2000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  Require(ch_panel->mapToScene(QPointF{}).y() < before,
          "the narrow page must scroll with the wheel");
  ThemeManager::setGlobalInstance(nullptr);

  std::puts("wave page checks passed");
  return 0;
}
