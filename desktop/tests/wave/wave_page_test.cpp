/** @file wave_page_test.cpp
 *  @brief 波形页的录波回放与实时示波测试。
 */

// 覆盖波形页：基线与候选的打开/匹配、动作与通道选择、模型演示来源标识及失败时保持现状。
#include "wave/wave_page.hpp"
#include "wave/wave_plot.hpp"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPen>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>

#include <qwt_plot.h>
#include <qwt_plot_curve.h>
#include <qwt_scale_div.h>
#include <qwt_text.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace Qt::StringLiterals;

namespace {
void Require(bool condition, const char* message) {
  if (!condition) { std::fprintf(stderr, "%s\n", message); std::exit(1); }
}

void Write(const QString& path, const QByteArray& data) {
  QFile file(path);
  Require(file.open(QIODevice::WriteOnly) && file.write(data) == data.size(), "write fixture");
}

QList<QwtPlotCurve*> Curves(const WavePage& page) {
  QList<QwtPlotCurve*> result;
  const auto* time_view = page.findChild<QWidget*>(u"wavePlotPanel"_s);
  for (auto* plot : time_view->findChildren<QwtPlot*>()) {
    for (auto* item : plot->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      result.append(static_cast<QwtPlotCurve*>(item));
    }
  }
  return result;
}

int CandidateCount(const WavePage& page) {
  int count = 0;
  for (auto* curve : Curves(page)) { count += curve->pen().style() == Qt::DashLine; }
  return count;
}

QList<QPair<QString, QVector<QPointF>>> Snapshot(const WavePage& page) {
  QList<QPair<QString, QVector<QPointF>>> result;
  for (auto* curve : Curves(page)) {
    QVector<QPointF> points;
    for (size_t i = 0; i < curve->dataSize(); ++i) { points.append(curve->sample(i)); }
    result.append({curve->title().text(), points});
  }
  return result;
}

QString Detail(const WavePage& page, const QString& name) {
  auto* label = page.findChild<QLabel*>(name);
  Require(label != nullptr, "missing page label");
  return label->toolTip();
}

template <typename Ready>
void WaitForLivePaint(Ready ready) {
  if (ready()) { return; }
  // 慢速 runner 上首轮绘制可能超过一个刷新周期；等待可观察状态，再由调用方断言结果。
  QEventLoop loop;
  QTimer poll;
  QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
    if (ready()) { loop.quit(); }
  });
  poll.start(10);
  QTimer::singleShot(2000, &loop, &QEventLoop::quit);
  loop.exec();
}

void EnterManualRange(WavePage& page, const QString& axis, bool time_available,
                      const QString& lower, const QString& upper) {
  auto* button = page.findChild<QPushButton*>(u"waveManualRange"_s);
  Require(button && button->isVisible() && button->isEnabled(), "manual range action unavailable");
  button->click();
  const QPointer<QDialog> dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
  Require(dialog && dialog->objectName() == u"waveRangeDialog"_s, "manual range dialog did not open");
  auto* axes = dialog->findChild<QComboBox*>(u"waveRangeAxis"_s);
  auto* minimum = dialog->findChild<QLineEdit*>(u"waveRangeMinimum"_s);
  auto* maximum = dialog->findChild<QLineEdit*>(u"waveRangeMaximum"_s);
  auto* apply = dialog->findChild<QPushButton*>(u"waveRangeApply"_s);
  Require(axes && minimum && maximum && apply, "manual range controls missing");
  Require((axes->findText(u"时间轴"_s, Qt::MatchContains) >= 0) == time_available,
          "time range availability did not follow live mode");
  const int index = axes->findText(axis, Qt::MatchContains);
  Require(index >= 0, "requested axis missing from manual range options");
  axes->setCurrentIndex(index);
  minimum->setText(upper);
  maximum->setText(upper);
  apply->click();
  Require(dialog && dialog->isVisible(), "manual range accepted equal limits");
  minimum->setText(lower);
  apply->click();
  Require(!dialog || !dialog->isVisible(), "manual range did not apply valid limits");
}

QwtPlotCurve* IqCurve(const WavePage& page) {
  for (auto* curve : Curves(page)) {
    if (curve->title().text() == u"Iq 电流"_s) { return curve; }
  }
  return nullptr;
}

QJsonObject LiveRow(quint32 tick, quint32 cycle, double iq) {
  return {{u"tick"_s, static_cast<qint64>(tick)}, {u"cycle"_s, static_cast<qint64>(cycle)},
          {u"iq"_s, iq}, {u"iq_ref"_s, 1.0}, {u"id"_s, 0.0}};
}
}

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  QTemporaryDir directory;
  Require(directory.isValid(), "temporary directory");
  const auto base_dir = directory.filePath(u"baseline"_s);
  const auto candidate_dir = directory.filePath(u"candidate"_s);
  Require(QDir().mkpath(base_dir) && QDir().mkpath(candidate_dir), "fixture directories");
  // 基线有两次 iq_positive 采集，候选只有一次；用于检查按采集序号配对。
  Write(base_dir + u"/trace.csv"_s,
        "label,sample,tick,iq,iq_ref\n"
        "iq_positive,0,100,0,1\niq_positive,1,200,0.5,1\n"
        "iq_negative,0,300,0,-1\niq_negative,1,400,-0.5,-1\n"
        "iq_positive,0,500,0,1\niq_positive,1,600,0.6,1\n");
  Write(candidate_dir + u"/trace.csv"_s,
        "label,sample,tick,iq,iq_ref\n"
        "iq_positive,0,600,0,2\niq_positive,1,700,1.8,2\n"
        "iq_negative,0,800,0,-2\niq_negative,1,900,-1.8,-2\n");
  Write(base_dir + u"/result.json"_s,
        R"({"info":{"tick_hz":1000},"trace_actions":{"iq_positive":{"command":"iq 1"}}})");
  // 两轮命令不同，对齐说明必须同时显示，避免把不同幅值当成同一条件。
  Write(candidate_dir + u"/result.json"_s,
        R"({"info":{"tick_hz":1000},"trace_actions":{"iq_positive":{"command":"iq 2"}}})");
  const auto other = directory.filePath(u"other.csv"_s);
  // other 的动作与基线不匹配；board_trace_unknown 表示板上录波触发源未知。
  Write(other, "label,sample,tick,iq,iq_ref\nother,0,0,0,2\nother,1,100,1,2\n");
  const auto unknown = directory.filePath(u"board.csv"_s);
  Write(unknown, "label,sample,tick,iq,iq_ref\nboard_trace_unknown,0,0,0,2\n"
                 "board_trace_unknown,1,100,1,2\n");

  QSettings settings(directory.filePath(u"wave.ini"_s), QSettings::IniFormat);
  WavePage page(nullptr, &settings);
  auto* actions = page.findChild<QComboBox*>(u"waveAction"_s);
  auto* channels = page.findChild<QListWidget*>(u"waveChannels"_s);
  auto* candidate_button = page.findChild<QToolButton*>(u"waveOpenCandidate"_s);
  auto* clear = page.findChild<QAction*>(u"waveClearCandidate"_s);
  Require(actions && channels && candidate_button && clear, "page controls");
  // 未打开基线时候选按钮禁用，直接调用也被拒绝。
  Require(!candidate_button->isEnabled(), "candidate enabled without baseline");
  Require(!page.openCandidate(candidate_dir), "candidate accepted without baseline");
  Require(Curves(page).isEmpty(), "initial candidate changed empty view");
  Require(page.openBaseline(base_dir), "baseline directory load");
  // 默认选中第一个正向 Iq 阶跃；下拉框显示中文名，tooltip 保留原始标签。
  Require(actions->currentData() == u"iq_positive/1"_s, "default positive step");
  Require(actions->currentText().contains(u"正向 Iq 阶跃"_s), "localized action");
  Require(actions->toolTip().contains(u"iq_positive"_s), "raw action tooltip");
  Require(candidate_button->isEnabled() && Curves(page).size() == 2, "baseline plot");
  Require(page.openCandidate(candidate_dir), "candidate directory load");
  // 候选按 label/occurrence 匹配后以虚线叠加，对齐说明同时列出两轮命令。
  Require(CandidateCount(page) == 2, "matching candidate absent");
  Require(Detail(page, u"waveAlignment"_s).contains(u"iq 1"_s)
          && Detail(page, u"waveAlignment"_s).contains(u"iq 2"_s), "comparison commands hidden");
  const auto before_toggle = Snapshot(page);
  QListWidgetItem* reference = nullptr;
  for (int i = 0; i < channels->count(); ++i) {
    if (channels->item(i)->toolTip() == u"iq_ref"_s) { reference = channels->item(i); }
  }
  Require(reference != nullptr, "raw channel tooltip");
  reference->setCheckState(Qt::Unchecked);
  Require(Curves(page).size() == 2, "channel visibility did not update");
  // 取消再勾选通道只改变可见性，已载入的样点保持不变。
  reference->setCheckState(Qt::Checked);
  Require(Snapshot(page) == before_toggle, "channel visibility discarded loaded samples");

  const auto source = Detail(page, u"waveBaselineSource"_s);
  page.resize(1100, 720);
  page.show();
  QApplication::processEvents();
  const auto* chart = Curves(page).front()->plot();
  const auto before_import = chart->geometry();
  Require(!page.openBaseline(directory.filePath(u"missing.csv"_s)), "missing file accepted");
  Require(!page.openCandidate(directory.path()), "invalid experiment accepted");
  QApplication::processEvents();
  auto* feedback = page.findChild<QLabel*>(u"waveAlignment"_s);
  Require(feedback && feedback->isVisible() &&
              feedback->toolTip().startsWith(u"打开失败"_s) &&
              feedback->accessibleDescription() == feedback->toolTip() &&
              chart->geometry() == before_import,
          "failed import must report the full error without moving the plot");
  // 导入失败时现有波形和来源标题保持不变。
  Require(Snapshot(page) == before_toggle && Detail(page, u"waveBaselineSource"_s) == source,
          "failed import changed existing plot");
  actions->setCurrentIndex(actions->findData(u"iq_negative/1"_s));
  Require(CandidateCount(page) == 2, "matching negative action absent");
  for (auto* curve : Curves(page)) {
    Require(curve->sample(1).y() < 0, "positive samples leaked into negative action");
  }
  actions->setCurrentIndex(actions->findData(u"iq_positive/2"_s));
  // 基线第二次采集在候选中没有对应序号，必须不叠加。
  Require(CandidateCount(page) == 0, "candidate reused wrong capture occurrence");
  actions->setCurrentIndex(actions->findData(u"iq_positive/1"_s));
  // 候选文件没有匹配动作时只显示基线，不能叠到别的动作上。
  Require(page.openCandidate(other) && CandidateCount(page) == 0, "unmatched action overlaid");
  Require(Detail(page, u"waveAlignment"_s).contains(u"候选缺少匹配动作"_s),
          "successful import must restore alignment feedback");
  Require(page.openCandidate(candidate_dir), "restore matching candidate");
  clear->trigger();
  Require(CandidateCount(page) == 0 && !clear->isEnabled(), "clear candidate retained samples");

  Require(page.openDemo(), "paired model resources missing");
  // 演示数据成对加载，来源标明同一电机模型；内置时基为 170
  // MHz，不应标成“缺省”。
  Require(
      actions->currentData() == u"iq_positive/1"_s && CandidateCount(page) > 0,
      "demo selection");
  auto* ch_count = page.findChild<QLabel*>(u"waveChannelsCount"_s);
  auto* preset_motion = page.findChild<QPushButton*>(u"wavePresetMotion"_s);
  auto* preset_cur = page.findChild<QPushButton*>(u"wavePresetCurrent"_s);
  auto* preset_all = page.findChild<QPushButton*>(u"wavePresetAll"_s);
  Require(ch_count && preset_motion && preset_cur && preset_all,
          "channel header count and preset controls missing");
  Require(ch_count->text().startsWith(u"3 / "_s),
          "demo current loop action should default to 3 checked channels");
  preset_motion->click();
  QStringList motion_checked;
  for (int i = 0; i < channels->count(); ++i) {
    if (channels->item(i)->checkState() == Qt::Checked) {
      motion_checked.append(channels->item(i)->toolTip());
    }
  }
  Require(motion_checked.contains(u"position"_s) &&
              motion_checked.contains(u"velocity"_s) &&
              !motion_checked.contains(u"iq"_s),
          "motion preset did not select motion channels");
  preset_all->click();
  Require(ch_count->text().section(u" / "_s, 0, 0) ==
              ch_count->text().section(u" / "_s, 1, 1),
          "all-channels preset did not check every enabled channel");
  preset_cur->click();
  Require(ch_count->text().startsWith(u"3 / "_s),
          "current-loop preset did not restore current channels");
  Require(
      Detail(page, u"waveBaselineSource"_s).contains(u"电机模型"_s) &&
          Detail(page, u"waveCandidateSource"_s).contains(u"同一电机模型"_s),
      "model provenance");
  Require(!Detail(page, u"waveAlignment"_s).contains(u"缺省"_s),
          "model clock mislabeled as missing");
  Require(page.openBaseline(base_dir), "replace model baseline");
  // 替换基线时内置候选随之清除，来源标识不得残留模型说明。
  Require(CandidateCount(page) == 0 && !clear->isEnabled(), "model candidate leaked into external baseline");
  Require(!Detail(page, u"waveBaselineSource"_s).contains(u"电机模型"_s)
          && !Detail(page, u"waveCandidateSource"_s).contains(u"电机模型"_s), "stale model provenance");
  Require(page.openBaseline(unknown) && page.openCandidate(unknown), "unknown board fixture");
  // 触发源未知的板上录波不参与匹配，界面解释原因而不是静默叠加。
  Require(actions->currentText().contains(u"触发源未知"_s) && CandidateCount(page) == 0,
          "unknown board triggers treated as identical actions");
  Require(Detail(page, u"waveAlignment"_s).contains(u"触发源未知"_s), "unknown trigger not explained");

  Require(page.openBaseline(base_dir) && page.openCandidate(candidate_dir), "restore playback before live view");
  actions->setCurrentIndex(actions->findData(u"iq_negative/1"_s));
  reference = nullptr;
  for (int i = 0; i < channels->count(); ++i) {
    if (channels->item(i)->toolTip() == u"iq_ref"_s) { reference = channels->item(i); }
  }
  Require(reference != nullptr, "playback reference channel");
  auto* x_axis = page.findChild<QComboBox*>(u"waveXAxis"_s);
  auto* analysis_mode = page.findChild<QComboBox*>(u"waveAnalysisMode"_s);
  auto* show_primary = page.findChild<QCheckBox*>(u"waveShowPrimary"_s);
  auto* interval = page.findChild<QDoubleSpinBox*>(u"waveSampleInterval"_s);
  Require(x_axis && analysis_mode && show_primary && interval, "analysis controls");
  interval->setValue(250);
  Require(Curves(page).front()->sample(1).x() == 0.25, "manual playback interval did not change the time base");
  interval->setValue(0);
  x_axis->setCurrentIndex(x_axis->findText(u"Iq 参考"_s));
  auto* xy_view = page.findChild<QWidget*>(u"waveXyPlot"_s);
  auto* time_view = page.findChild<QWidget*>(u"wavePlotPanel"_s);
  Require(xy_view && !xy_view->isHidden() && time_view->isHidden(), "X–Y selection did not replace time view");
  x_axis->setCurrentIndex(0);
  analysis_mode->setCurrentIndex(2);
  Require(!time_view->isHidden() && !show_primary->isHidden(), "analysis did not show with time view");
  show_primary->setChecked(false);
  Require(time_view->isHidden(), "analysis could not display on its own");
  analysis_mode->setCurrentIndex(0);
  Require(!time_view->isHidden() && show_primary->isHidden(), "closing analysis did not restore time view");
  reference->setCheckState(Qt::Unchecked);
  const auto saved_playback = Snapshot(page);
  auto* time_plot = static_cast<WavePlot*>(time_view);
  time_plot->restoreCursors({0, 0.1, 0.05});
  auto* live = page.findChild<QPushButton*>(u"waveLive"_s);
  auto* replay = page.findChild<QPushButton*>(u"waveReplay"_s);
  auto* error = page.findChild<QLabel*>(u"waveAlignment"_s);
  Require(live && replay && error && !live->isEnabled() && replay->isHidden(), "live controls before connection");
  int starts = 0;
  int stops = 0;
  page.setLiveControls([&starts] { ++starts; }, [&stops] { ++stops; });
  page.setLiveAvailable(true);
  live->click();
  Require(starts == 1 && Snapshot(page) == saved_playback, "live request changed playback before acknowledgement");
  QApplication::processEvents();
  const auto* live_error_chart = Curves(page).front()->plot();
  const auto before_live_error = live_error_chart->geometry();
  const auto live_error = u"板卡拒绝示波请求\n"_s + QString(160, u'错');
  page.endLive(live_error);
  QApplication::processEvents();
  Require(!error->isHidden() && error->toolTip() == live_error &&
              error->text().endsWith(u'…') &&
              live_error_chart->geometry() == before_live_error &&
              Snapshot(page) == saved_playback,
          "live start failure was swallowed");
  page.beginLive(1000, 10);
  for (int i = 0; i < channels->count(); ++i) {
    if (channels->item(i)->toolTip().startsWith(u"adc_"_s)) {
      Require(!channels->item(i)->flags().testFlag(Qt::ItemIsEnabled), "legacy stream enabled ADC channels");
    }
  }
  auto* iq = IqCurve(page);
  Require(iq && iq->dataSize() == 0 && replay->isVisible() && actions->isHidden(), "live waiting view");
  auto* time_chart = iq->plot();
  Require(time_chart->axisMaxMajor(QwtPlot::yLeft) == 8,
          "normal live plot major tick count");
  // 用不同的刻度数验证刷新样点时不会再次应用主图的紧凑样式。
  time_chart->setAxisMaxMajor(QwtPlot::yLeft, 5);
  page.appendLiveSample(LiveRow(0xfffffffaU, 0xfffffffaU, 0.25));
  page.appendLiveSample(LiveRow(4, 4, 0.5));
  page.appendLiveSample(LiveRow(24, 24, 0.75));
  WaitForLivePaint([&] { return IqCurve(page) == iq && iq->dataSize() == 3; });
  Require(IqCurve(page) == iq && iq->dataSize() == 3,
          "live repaint rebuilt the curve or lost a raw sample");
  Require(iq->sample(0) == QPointF(0, 0.25) &&
              iq->sample(1) == QPointF(0.01, 0.5) &&
              iq->sample(2) == QPointF(0.03, 0.75),
          "live wraps or missing samples changed the time axis");
  Require(Detail(page, u"waveAlignment"_s).contains(u"缺失 1"_s), "missing live sample not reported");
  Require(time_chart->axisMaxMajor(QwtPlot::yLeft) == 5,
          "live samples reapplied unchanged view metrics");
  show_primary->setChecked(true);
  analysis_mode->setCurrentIndex(1);
  Require(time_chart->axisMaxMajor(QwtPlot::yLeft) == 2,
          "analysis did not compact the primary chart");
  analysis_mode->setCurrentIndex(0);
  Require(time_chart->axisMaxMajor(QwtPlot::yLeft) == 8,
          "closing analysis did not restore the primary chart");

  EnterManualRange(page, u"时域纵轴"_s, false, u"-2"_s, u"2"_s);
  page.appendLiveSample(LiveRow(34, 34, 4.0));
  WaitForLivePaint([&] { return iq->dataSize() == 4; });
  const auto y_range = [&]() -> const QwtScaleDiv& { return iq->plot()->axisScaleDiv(QwtPlot::yLeft); };
  Require(y_range().lowerBound() == -2 && y_range().upperBound() == 2 &&
              iq->sample(iq->dataSize() - 1).y() == 4.0,
          "live samples replaced the manual vertical range or were clipped in the data");

  auto* history = page.findChild<QSlider*>(u"waveHistory"_s);
  auto* follow = page.findChild<QPushButton*>(u"waveFollowLive"_s);
  Require(history && follow, "live history controls");
  for (quint32 tick = 44; tick <= 6024; tick += 10) { page.appendLiveSample(LiveRow(tick, tick, 1.0)); }
  WaitForLivePaint([&] { return history->value() > history->minimum(); });
  Require(history->isEnabled() && history->value() > history->minimum(), "live history is not at the latest window");
  history->setValue(history->minimum());
  Require(iq->sample(0) == QPointF(0, 0.25) && iq->sample(iq->dataSize() - 1).x() <= 5.0,
          "history scrub did not recover older samples");
  Require(follow->text() == u"跟随最新"_s, "history scrub did not pause live following");
  EnterManualRange(page, u"时间轴"_s, true, u"0.10"_s, u"0.40"_s);
  Require(time_plot->visibleTimeRange() == std::pair<double, double>{0.1, 0.4},
          "paused live view did not accept a manual time range");
  const auto* paused_series = iq->data();
  const auto prior_status = Detail(page, u"waveAlignment"_s);
  page.appendLiveSample(LiveRow(6034, 6034, 1.25));
  WaitForLivePaint([&] { return Detail(page, u"waveAlignment"_s) != prior_status; });
  Require(iq->data() == paused_series && iq->sample(0) == QPointF(0, 0.25),
          "a new sample outside the paused window rebuilt its series");
  Require(Detail(page, u"waveAlignment"_s) != prior_status, "paused view stopped updating the cache count");
  follow->click();
  Require(iq->sample(iq->dataSize() - 1) == QPointF(6.04, 1.25),
          "resuming did not show the sample from the paused interval");
  auto* window_span = page.findChild<QDoubleSpinBox*>(u"waveHistorySpan"_s);
  Require(window_span != nullptr, "live window width control");
  window_span->setValue(1);
  Require(iq->sample(0).x() >= 5.04 && time_plot->visibleTimeRange().second == 6.04,
          "changing window width did not preserve the right edge");
  Require(y_range().lowerBound() == -2 && y_range().upperBound() == 2,
          "changing the live time window reset the vertical range");
  interval->setValue(20);
  Require(iq->sample(iq->dataSize() - 1) == QPointF(12.08, 1.25), "manual live interval was not applied");
  interval->setValue(0);
  window_span->setValue(5);
  live->click();
  Require(stops == 1, "live stop command not requested");
  page.endLive({});
  Require(IqCurve(page) == iq && iq->dataSize() <= 501 && iq->sample(0).x() >= 1.0 &&
              iq->sample(iq->dataSize() - 1).x() == 6.04,
          "live stop did not retain only the rolling host window");
  const auto frozen = Snapshot(page);
  page.appendLiveSample(LiveRow(6044, 6044, 2.0));
  Require(Snapshot(page) == frozen, "sample after stopping modified frozen view");
  replay->click();
  Require(stops == 1 && actions->isVisible() && actions->currentData() == u"iq_negative/1"_s &&
              Snapshot(page) == saved_playback, "return from live did not restore loaded playback and its channels");
  Require(time_plot->cursorPositions() == QVector<double>{0, 0.1, 0.05}, "return from live lost playback cursors");
  const auto playback_range = time_plot->visibleTimeRange();
  EnterManualRange(page, u"时间轴"_s, true, u"0.01"_s, u"0.08"_s);
  Require(time_plot->visibleTimeRange() == std::pair<double, double>{0.01, 0.08},
          "manual time entry did not set the requested bounds");
  auto* auto_range = page.findChild<QPushButton*>(u"waveAutoRange"_s);
  Require(auto_range, "automatic range control missing");
  auto_range->click();
  Require(time_plot->visibleTimeRange() == playback_range, "auto range did not restore the playback window");
  auto* full_screen = page.findChild<QPushButton*>(u"waveFocus"_s);
  Require(full_screen != nullptr, "full screen control");
  full_screen->click();
  Require(page.isFullScreen() && !channels->isVisible(), "full screen did not maximize the chart area");
  full_screen->click();
  Require(!page.isFullScreen() && channels->isVisible(), "exiting full screen did not restore channel controls");

  // 样点序号仍需区分多个相同的 tick，即使缓存淘汰时窗内的总点数不变。
  auto* history_limit = page.findChild<QSpinBox*>(u"waveHistoryLimit"_s);
  Require(history_limit != nullptr, "live history capacity control");
  history_limit->setValue(100);
  page.beginLive(1000, 10);
  for (quint32 i = 0; i < 100; ++i) { page.appendLiveSample(LiveRow(100, i * 10, i)); }
  iq = IqCurve(page);
  Require(iq != nullptr, "repeated tick curve unavailable");
  WaitForLivePaint([&] { return iq->dataSize() == 100; });
  follow->click();
  iq = IqCurve(page);
  Require(iq && iq->dataSize() == 100 && iq->sample(0) == QPointF(0, 0), "repeated tick setup");
  page.appendLiveSample(LiveRow(100, 1000, 100));
  WaitForLivePaint([&] { return iq->dataSize() == 100 && iq->sample(99).y() == 100; });
  Require(iq->dataSize() == 100 && iq->sample(0) == QPointF(0, 1) && iq->sample(99) == QPointF(0, 100),
          "evicting a sample with the same tick did not update the paused window");
  // 追加覆盖整块和尾块。下一次刷新前仍应读到此前发布的样点。
  for (quint32 i = 101; i <= 300; ++i) {
    page.appendLiveSample(LiveRow(100, i * 10, i));
  }
  Require(iq->sample(0) == QPointF(0, 1) && iq->sample(99) == QPointF(0, 100),
          "trimming history modified the displayed snapshot before refresh");
  WaitForLivePaint([&] { return iq->sample(99) == QPointF(0, 300); });
  Require(iq->dataSize() == 100 && iq->sample(0) == QPointF(0, 201) &&
              iq->sample(99) == QPointF(0, 300),
          "trimming across cache blocks changed the live sample window");
  page.endLive({});
  page.beginLive(1000, 10, true);
  int adc_channels = 0;
  for (int i = 0; i < channels->count(); ++i) {
    auto* channel = channels->item(i);
    if (channel->toolTip().startsWith(u"adc_"_s)) {
      Require(channel->flags().testFlag(Qt::ItemIsEnabled), "ADC channel unavailable on extended stream");
      channel->setCheckState(Qt::Checked);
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
  page.appendLiveSample(raw_first);
  page.appendLiveSample(raw_second);
  WaitForLivePaint([&] {
    const auto* curve = IqCurve(page);
    return curve && curve->dataSize() == 2;
  });
  int adc_curves = 0;
  for (auto* curve : Curves(page)) {
    if (curve->title().text().contains(u"ADC 原始码"_s)) {
      const double expected[] = {0, 4095, 2048};
      const auto phase = curve->title().text().at(0).unicode() - u'A';
      Require(phase >= 0 && phase < 3 && curve->dataSize() == 2 &&
              curve->sample(0).y() == expected[phase] && std::isnan(curve->sample(1).y()),
              "ADC curve lost a sample or joined missing data");
      ++adc_curves;
    }
  }
  Require(adc_curves == 3, "expected three plotted ADC curves");
  // 位置只用作 X 轴，未勾选为 Y 通道；跨圈仍须在两个真实样点之间断线。
  const int position_x = x_axis->findText(u"位置"_s);
  Require(position_x > 0, "missing position channel for XY");
  x_axis->setCurrentIndex(position_x);
  bool found_live_xy = false;
  for (const auto* chart : xy_view->findChildren<QwtPlot*>()) {
    for (const auto* item : chart->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      const auto* curve = static_cast<const QwtPlotCurve*>(item);
      if (curve->title().text().contains(u"Iq 电流"_s) &&
          curve->pen().style() == Qt::SolidLine) {
        found_live_xy = curve->dataSize() == 3 &&
                        curve->sample(0) == QPointF(0.98, 0.25) &&
                        std::isnan(curve->sample(1).y()) &&
                        curve->sample(2) == QPointF(0.02, 0.25);
      }
    }
  }
  Require(found_live_xy,
          "live XY lost an unchecked X channel or the position wrap");
  page.endLive({});
  std::puts("wave page checks passed");
}
