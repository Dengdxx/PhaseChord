// 覆盖波形页：基线与候选的打开/匹配、动作与通道选择、模型演示来源标识及失败时保持现状。
#include "wave_page.hpp"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QListWidget>
#include <QPen>
#include <QTemporaryDir>
#include <QToolButton>

#include <qwt_plot.h>
#include <qwt_plot_curve.h>
#include <qwt_text.h>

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
  for (auto* plot : page.findChildren<QwtPlot*>()) {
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

  WavePage page;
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
  Require(!page.openBaseline(directory.filePath(u"missing.csv"_s)), "missing file accepted");
  Require(!page.openCandidate(directory.path()), "invalid experiment accepted");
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
  Require(page.openCandidate(candidate_dir), "restore matching candidate");
  clear->trigger();
  Require(CandidateCount(page) == 0 && !clear->isEnabled(), "clear candidate retained samples");

  Require(page.openDemo(), "paired model resources missing");
  // 演示数据成对加载，来源标明同一电机模型；内置时基为 170 MHz，不应标成“缺省”。
  Require(actions->currentData() == u"iq_positive/1"_s && CandidateCount(page) > 0, "demo selection");
  Require(Detail(page, u"waveBaselineSource"_s).contains(u"电机模型"_s)
          && Detail(page, u"waveCandidateSource"_s).contains(u"同一电机模型"_s), "model provenance");
  Require(!Detail(page, u"waveAlignment"_s).contains(u"缺省"_s), "model clock mislabeled as missing");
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
  std::puts("wave page checks passed");
}
