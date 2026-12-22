/** @file gpu_xy_plot_item.cpp
 *  @brief 实现 X-Y 李萨如通道配对、GPU 渲染与交互测量。
 */

#include "gpu_xy_plot_item.hpp"

#include <QMouseEvent>
#include <QVariantMap>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <limits>

using namespace Qt::StringLiterals;

namespace {

QString UnitLabel(const QString& unit, bool discrete) {
  return unit.isEmpty() ? (discrete ? u"离散值"_s : u"无量纲"_s) : unit;
}

QString WithUnit(const QString& name, const QString& unit) {
  return unit.isEmpty() ? name : u"%1 (%2)"_s.arg(name, unit);
}

QString FormatMeasure(double v, const QString& unit, bool delta = false) {
  QString s = QString::number(std::abs(v) < 1e-12 ? 0.0 : v, 'g', 8);
  if (delta && v > 0.0) s.prepend(u'+');
  return unit.isEmpty() ? s : u"%1 %2"_s.arg(s, unit);
}

void ExpandBounds(const QRectF& b, double& min_x, double& max_x, double& min_y,
                  double& max_y) {
  if (b.width() < 0.0 || b.height() < 0.0) return;
  min_x = std::min(min_x, b.left());
  max_x = std::max(max_x, b.right());
  min_y = std::min(min_y, b.top());
  max_y = std::max(max_y, b.bottom());
}

void PadBounds(double& lo, double& hi) {
  if (!std::isfinite(lo) || !std::isfinite(hi)) {
    lo = -1.0;
    hi = 1.0;
  } else if (lo == hi) {
    const double p = std::max(0.1, std::abs(lo) * 0.1);
    lo -= p;
    hi += p;
  } else {
    const double m = (hi - lo) * 0.06;
    lo -= m;
    hi += m;
  }
}

}  // namespace

GpuXySubplotItem::GpuXySubplotItem(QQuickItem* parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  setAcceptedMouseButtons(Qt::LeftButton | Qt::MiddleButton);
}

void GpuXySubplotItem::setController(WaveXyController* controller) {
  if (controller_ == controller) return;
  if (controller_) disconnect(controller_, nullptr, this, nullptr);
  controller_ = controller;
  if (controller_) {
    connect(controller_, &WaveXyController::redrawNeeded, this,
            &QQuickItem::update);
    connect(controller_, &WaveXyController::viewChanged, this,
            &QQuickItem::update);
    connect(controller_, &WaveXyController::measurementChanged, this,
            &QQuickItem::update);
  }
  emit controllerChanged();
  update();
}

void GpuXySubplotItem::setSubplotIndex(int index) {
  if (subplot_index_ == index) return;
  subplot_index_ = index;
  emit subplotIndexChanged();
  update();
}

void GpuXySubplotItem::wheelEvent(QWheelEvent* event) {
  if (!controller_ || width() <= 1.0 || height() <= 1.0) {
    event->ignore();
    return;
  }
  const int dy = event->angleDelta().y();
  if (dy == 0) {
    event->ignore();
    return;
  }
  const double factor = std::pow(1.2, -dy / 120.0);
  const double xr = std::clamp(event->position().x() / width(), 0.0, 1.0);
  const double yr =
      std::clamp(1.0 - event->position().y() / height(), 0.0, 1.0);
  controller_->zoomSubplot(subplot_index_, xr, yr, factor, true, true);
  event->accept();
}

void GpuXySubplotItem::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::MiddleButton && controller_) {
    panning_ = true;
    pan_last_pos_ = event->position();
    event->accept();
    return;
  }
  QQuickItem::mousePressEvent(event);
}

void GpuXySubplotItem::mouseMoveEvent(QMouseEvent* event) {
  if (panning_ && controller_ && event->buttons().testFlag(Qt::MiddleButton) &&
      width() > 1.0 && height() > 1.0) {
    const double dx = event->position().x() - pan_last_pos_.x();
    const double dy = event->position().y() - pan_last_pos_.y();
    pan_last_pos_ = event->position();
    controller_->panSubplot(subplot_index_, -dx / width(), dy / height());
    event->accept();
    return;
  }
  QQuickItem::mouseMoveEvent(event);
}

void GpuXySubplotItem::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::MiddleButton && panning_) {
    panning_ = false;
    event->accept();
    return;
  }
  QQuickItem::mouseReleaseEvent(event);
}

void GpuXySubplotItem::mouseDoubleClickEvent(QMouseEvent* event) {
  if (!controller_ || event->button() != Qt::LeftButton || width() <= 1.0 ||
      height() <= 1.0) {
    QQuickItem::mouseDoubleClickEvent(event);
    return;
  }
  controller_->handleSubplotDoubleClick(subplot_index_, event->position().x(),
                                        event->position().y(), width(),
                                        height());
  event->accept();
}

QSGNode* GpuXySubplotItem::updatePaintNode(QSGNode* oldNode,
                                           UpdatePaintNodeData*) {
  if (!controller_ || subplot_index_ < 0 ||
      subplot_index_ >= controller_->subplotCount()) {
    delete oldNode;
    return nullptr;
  }
  const auto dl = controller_->buildSubplotDrawList(subplot_index_, size());
  return wave_gpu::updatePlotSceneGraphNode(window(), oldNode, size(), dl);
}

// ============================================================================

WaveXyController::WaveXyController(QObject* parent) : QObject(parent) {
  measurement_summary_ =
      u"在同一分图双击两个样点可测量坐标差值，双击空白清除。"_s;
}

void WaveXyController::setChannels(const WavePlotChannel& x_channel,
                                   const QVector<WavePlotChannel>& y_channels,
                                   double min_s, double max_s) {
  setChannels(QVector<WavePlotChannel>{x_channel}, y_channels, min_s, max_s);
}

void WaveXyController::setChannels(const QVector<WavePlotChannel>& x_channels,
                                   const QVector<WavePlotChannel>& y_channels,
                                   double min_s, double max_s) {
  QVector<Subplot> old = std::move(subplots_);
  subplots_.clear();

  const bool multi_x = x_channels.size() > 1;
  for (const auto& xc : x_channels) {
    for (int yi = 0; yi < y_channels.size(); ++yi) {
      const auto& yc = y_channels[yi];
      ScaleKey sk{xc.unit, xc.discrete, yc.unit, yc.discrete};
      int sp_idx = -1;
      for (int i = 0; i < subplots_.size(); ++i) {
        if (subplots_[i].key == sk) {
          sp_idx = i;
          break;
        }
      }
      if (sp_idx < 0) {
        sp_idx = static_cast<int>(subplots_.size());
        QString xl = multi_x ? UnitLabel(xc.unit, xc.discrete)
                             : WithUnit(xc.name, xc.unit);
        QString yl = multi_x ? UnitLabel(yc.unit, yc.discrete)
                             : WithUnit(yc.name, yc.unit);
        subplots_.append({sk, xl, yl, {}});
      } else if (multi_x) {
        subplots_[sp_idx].xLabel = UnitLabel(xc.unit, xc.discrete);
        subplots_[sp_idx].yLabel = UnitLabel(yc.unit, yc.discrete);
      }

      auto add_pair = [&](const QString& run_suffix, const QVector<QPointF>& xs,
                          const QVector<QPointF>& ys, bool candidate) {
        if (xs.isEmpty() || ys.isEmpty()) return;
        SourceKey key{xs.constData(), xs.size(), ys.constData(),
                      ys.size(),      min_s,     max_s};
        wave_math::PairedXySamples paired;
        bool reused = false;
        for (const auto& osp : old) {
          for (const auto& oc : osp.curves) {
            if (oc.cacheKey == key && oc.candidate == candidate) {
              paired = oc.paired;
              reused = true;
              break;
            }
          }
          if (reused) break;
        }
        if (!reused) {
          paired = wave_math::pairXySamples(xs, ys, min_s, max_s);
          ++pair_revision_;
        }
        if (paired.points.isEmpty()) return;
        const QString legend =
            (multi_x ? u"%1 × %2"_s.arg(xc.name, yc.name) : yc.name) +
            run_suffix;
        subplots_[sp_idx].curves.append(
            {legend, yc.colorIndex >= 0 ? yc.colorIndex : yi, candidate, key,
             xs, ys, std::move(paired)});
      };
      add_pair(u""_s, xc.baseline, yc.baseline, false);
      add_pair(u"（候选）"_s, xc.candidate, yc.candidate, true);
    }
  }

  // 移除空分图
  subplots_.erase(
      std::remove_if(subplots_.begin(), subplots_.end(),
                     [](const Subplot& s) { return s.curves.isEmpty(); }),
      subplots_.end());

  QVector<ScaleKey> next_layout;
  next_layout.reserve(subplots_.size());
  for (auto& sp : subplots_) {
    next_layout.append(sp.key);
    double lx = std::numeric_limits<double>::infinity();
    double hx = -lx;
    double ly = lx;
    double hy = -ly;
    for (const auto& c : sp.curves) {
      ExpandBounds(c.paired.bounds, lx, hx, ly, hy);
    }
    PadBounds(lx, hx);
    PadBounds(ly, hy);
    sp.autoXMin = lx;
    sp.autoXMax = hx;
    sp.autoYMin = ly;
    sp.autoYMax = hy;
    sp.xMin = lx;
    sp.xMax = hx;
    sp.yMin = ly;
    sp.yMax = hy;
  }

  if (next_layout == prev_layout_ && old.size() == subplots_.size()) {
    // 继承同结构的手动缩放与仍在曲线上的测量点
    for (int i = 0; i < subplots_.size(); ++i) {
      if (old[i].manualRange) {
        subplots_[i].xMin = old[i].xMin;
        subplots_[i].xMax = old[i].xMax;
        subplots_[i].yMin = old[i].yMin;
        subplots_[i].yMax = old[i].yMax;
        subplots_[i].manualRange = true;
      }
    }
    pruneExpiredMeasurements();
  } else {
    ++rebuild_token_;
    prev_layout_ = next_layout;
    picks_.clear();
    measured_subplot_ = -1;
    updateMeasurementSummary();
  }

  emitLayoutChanged();
  emitViewChanged();
  emit redrawNeeded();
}

void WaveXyController::setCompact(bool compact) {
  if (compact_ == compact) return;
  compact_ = compact;
  emitLayoutChanged();
  emitViewChanged();
}

void WaveXyController::setAppearance(const AppearanceTheme& theme) {
  appearance_ = theme;
  emitLayoutChanged();
  emitViewChanged();
  emit redrawNeeded();
}

void WaveXyController::setPlotFormat(double line_width, int x_decimals,
                                     int y_decimals) {
  line_width_ = std::clamp(line_width, 0.5, 10.0);
  x_decimals_ = x_decimals;
  y_decimals_ = y_decimals;
  emitViewChanged();
  emit redrawNeeded();
}

void WaveXyController::resetView() {
  for (auto& sp : subplots_) {
    sp.xMin = sp.autoXMin;
    sp.xMax = sp.autoXMax;
    sp.yMin = sp.autoYMin;
    sp.yMax = sp.autoYMax;
    sp.manualRange = false;
  }
  emitViewChanged();
  emit redrawNeeded();
}

QVector<WaveRangeAxis> WaveXyController::rangeAxes() {
  QVector<WaveRangeAxis> axes;
  const int tok = rebuild_token_;
  for (int i = 0; i < subplots_.size(); ++i) {
    const auto& sp = subplots_[i];
    const QString title = u"X–Y（%1 × %2）"_s.arg(sp.xLabel, sp.yLabel);
    axes.append({u"xy_x:%1"_s.arg(i), title + u" · 横轴"_s, sp.xMin, sp.xMax,
                 [this, i, tok](double lo, double hi) {
                   if (tok != rebuild_token_ || i >= subplots_.size() ||
                       !wave_math::validAxisRange(lo, hi)) {
                     return false;
                   }
                   subplots_[i].xMin = lo;
                   subplots_[i].xMax = hi;
                   subplots_[i].manualRange = true;
                   emitViewChanged();
                   emit redrawNeeded();
                   return true;
                 }});
    axes.append({u"xy_y:%1"_s.arg(i), title + u" · 纵轴"_s, sp.yMin, sp.yMax,
                 [this, i, tok](double lo, double hi) {
                   if (tok != rebuild_token_ || i >= subplots_.size() ||
                       !wave_math::validAxisRange(lo, hi)) {
                     return false;
                   }
                   subplots_[i].yMin = lo;
                   subplots_[i].yMax = hi;
                   subplots_[i].manualRange = true;
                   emitViewChanged();
                   emit redrawNeeded();
                   return true;
                 }});
  }
  return axes;
}

QString WaveXyController::subplotXTitle(int index) const {
  return (index >= 0 && index < subplots_.size()) ? subplots_[index].xLabel
                                                  : QString{};
}

int WaveXyController::subplotCurveCount(int subplot_index) const {
  if (subplot_index < 0 || subplot_index >= subplots_.size()) return 0;
  return static_cast<int>(subplots_[subplot_index].curves.size());
}

wave_math::PairedXySamples WaveXyController::subplotCurveSamples(
    int subplot_index, int curve_index) const {
  if (subplot_index < 0 || subplot_index >= subplots_.size()) return {};
  const auto& curves = subplots_[subplot_index].curves;
  if (curve_index < 0 || curve_index >= curves.size()) return {};
  return curves[curve_index].paired;
}

QString WaveXyController::subplotCurveLegend(int subplot_index,
                                             int curve_index) const {
  if (subplot_index < 0 || subplot_index >= subplots_.size()) return {};
  const auto& curves = subplots_[subplot_index].curves;
  if (curve_index < 0 || curve_index >= curves.size()) return {};
  return curves[curve_index].legend;
}

bool WaveXyController::subplotCurveCandidate(int subplot_index,
                                             int curve_index) const {
  if (subplot_index < 0 || subplot_index >= subplots_.size()) return false;
  const auto& curves = subplots_[subplot_index].curves;
  if (curve_index < 0 || curve_index >= curves.size()) return false;
  return curves[curve_index].candidate;
}

std::pair<double, double> WaveXyController::subplotXRange(
    int subplot_index) const {
  if (subplot_index < 0 || subplot_index >= subplots_.size()) {
    return {-1.0, 1.0};
  }
  return {subplots_[subplot_index].xMin, subplots_[subplot_index].xMax};
}

std::pair<double, double> WaveXyController::subplotYRange(
    int subplot_index) const {
  if (subplot_index < 0 || subplot_index >= subplots_.size()) {
    return {-1.0, 1.0};
  }
  return {subplots_[subplot_index].yMin, subplots_[subplot_index].yMax};
}

bool WaveXyController::subplotHasManualRange(int subplot_index) const {
  if (subplot_index < 0 || subplot_index >= subplots_.size()) return false;
  return subplots_[subplot_index].manualRange;
}

QString WaveXyController::subplotYTitle(int index) const {
  return (index >= 0 && index < subplots_.size()) ? subplots_[index].yLabel
                                                  : QString{};
}

QVariantList WaveXyController::subplotXTicks(int index) const {
  if (index < 0 || index >= subplots_.size()) return {};
  const auto& sp = subplots_[index];
  QVariantList out;
  for (const auto& tk :
       wave_math::computeNiceTicks(sp.xMin, sp.xMax, 5, 1.0, x_decimals_)) {
    QVariantMap m;
    m.insert(u"ratio"_s, tk.ratio);
    m.insert(u"label"_s, tk.label);
    out.append(m);
  }
  return out;
}

QVariantList WaveXyController::subplotYTicks(int index) const {
  if (index < 0 || index >= subplots_.size()) return {};
  const auto& sp = subplots_[index];
  QVariantList out;
  for (const auto& tk : wave_math::computeNiceTicks(
           sp.yMin, sp.yMax, compact_ ? 4 : 6, 1.0, y_decimals_)) {
    QVariantMap m;
    m.insert(u"ratio"_s, tk.ratio);
    m.insert(u"label"_s, tk.label);
    out.append(m);
  }
  return out;
}

QVariantList WaveXyController::subplotLegend(int index) const {
  if (index < 0 || index >= subplots_.size()) return {};
  QVariantList out;
  for (const auto& c : subplots_[index].curves) {
    QVariantMap m;
    m.insert(u"name"_s, c.legend);
    m.insert(u"color"_s,
             appearance_.semanticInk(wavePlotChannelColor(c.colorIndex),
                                     appearance_.surface(), 3.0));
    m.insert(u"dashed"_s, c.candidate);
    out.append(m);
  }
  return out;
}

void WaveXyController::zoomSubplot(int subplot_index, double xr, double yr,
                                   double factor, bool zoom_x, bool zoom_y) {
  if (subplot_index < 0 || subplot_index >= subplots_.size() ||
      !(factor > 0.0)) {
    return;
  }
  auto& sp = subplots_[subplot_index];
  if (zoom_x && wave_math::validAxisRange(sp.xMin, sp.xMax)) {
    const double span = sp.xMax - sp.xMin;
    const double anchor = sp.xMin + xr * span;
    const double ns = std::max(1e-6, span * factor);
    sp.xMin = anchor - xr * ns;
    sp.xMax = anchor + (1.0 - xr) * ns;
    sp.manualRange = true;
  }
  if (zoom_y && wave_math::validAxisRange(sp.yMin, sp.yMax)) {
    const double span = sp.yMax - sp.yMin;
    const double anchor = sp.yMin + yr * span;
    const double ns = std::max(1e-6, span * factor);
    sp.yMin = anchor - yr * ns;
    sp.yMax = anchor + (1.0 - yr) * ns;
    sp.manualRange = true;
  }
  emitViewChanged();
  emit redrawNeeded();
}

void WaveXyController::panSubplot(int subplot_index, double dx_ratio,
                                  double dy_ratio) {
  if (subplot_index < 0 || subplot_index >= subplots_.size()) return;
  auto& sp = subplots_[subplot_index];
  const double sx = dx_ratio * (sp.xMax - sp.xMin);
  const double sy = dy_ratio * (sp.yMax - sp.yMin);
  sp.xMin += sx;
  sp.xMax += sx;
  sp.yMin += sy;
  sp.yMax += sy;
  sp.manualRange = true;
  emitViewChanged();
  emit redrawNeeded();
}

void WaveXyController::handleSubplotDoubleClick(int subplot_index, double x_px,
                                                double y_px, double width_px,
                                                double height_px) {
  if (subplot_index < 0 || subplot_index >= subplots_.size() ||
      width_px <= 1.0 || height_px <= 1.0) {
    return;
  }
  const auto& sp = subplots_[subplot_index];
  int best_curve = -1;
  QPointF best_pt;
  double best_dist = 18.0;
  const double xs = width_px / (sp.xMax - sp.xMin);
  const double ys = height_px / (sp.yMax - sp.yMin);

  for (int ci = 0; ci < sp.curves.size(); ++ci) {
    for (const auto& pt : sp.curves[ci].paired.points) {
      if (!std::isfinite(pt.x()) || !std::isfinite(pt.y())) continue;
      const double px = (pt.x() - sp.xMin) * xs;
      const double py = (sp.yMax - pt.y()) * ys;
      const double d = std::hypot(px - x_px, py - y_px);
      if (d < best_dist) {
        best_dist = d;
        best_curve = ci;
        best_pt = pt;
      }
    }
  }
  if (best_curve < 0) {
    picks_.clear();
    measured_subplot_ = -1;
  } else {
    if (measured_subplot_ != subplot_index || picks_.size() >= 2) {
      picks_.clear();
      measured_subplot_ = subplot_index;
    }
    const QString src = sp.curves[best_curve].candidate ? u"候选"_s : u"基线"_s;
    picks_.append({best_curve, src, best_pt});
  }
  updateMeasurementSummary();
  emit measurementChanged();
  emit redrawNeeded();
}

wave_gpu::PlotDrawList WaveXyController::buildSubplotDrawList(
    int subplot_index, const QSizeF& size) const {
  wave_gpu::PlotDrawList list;
  list.canvasBackground = appearance_.plotCanvas();
  list.borderColor = appearance_.panelLine();
  if (subplot_index < 0 || subplot_index >= subplots_.size() ||
      size.width() < 2.0 || size.height() < 2.0) {
    return list;
  }
  const auto& sp = subplots_[subplot_index];
  if (!wave_math::validAxisRange(sp.xMin, sp.xMax) ||
      !wave_math::validAxisRange(sp.yMin, sp.yMax)) {
    return list;
  }
  const double w = size.width();
  const double h = size.height();
  const QColor gc = appearance_.plotGrid();
  for (const auto& xt :
       wave_math::computeNiceTicks(sp.xMin, sp.xMax, 5, 1.0, x_decimals_)) {
    list.gridLines.append({{xt.ratio * w, 0.0}, {xt.ratio * w, h}, gc, 1.0});
  }
  for (const auto& yt : wave_math::computeNiceTicks(
           sp.yMin, sp.yMax, compact_ ? 4 : 6, 1.0, y_decimals_)) {
    const double y = (1.0 - yt.ratio) * h;
    list.gridLines.append({{0.0, y}, {w, y}, gc, 1.0});
  }

  const double xs = w / (sp.xMax - sp.xMin);
  const double ys = h / (sp.yMax - sp.yMin);
  const auto map_pt = [&](const QPointF& p) -> QPointF {
    return {(p.x() - sp.xMin) * xs, (sp.yMax - p.y()) * ys};
  };

  for (const auto& curve : sp.curves) {
    const QColor col = appearance_.semanticInk(
        wavePlotChannelColor(curve.colorIndex), appearance_.plotCanvas(), 3.0);
    QVector<QPointF> seg;
    for (const auto& pt : curve.paired.points) {
      if (!std::isfinite(pt.x()) || !std::isfinite(pt.y())) {
        if (seg.size() >= 2) {
          list.polylines.append(
              {std::move(seg), col, line_width_, curve.candidate});
        } else if (seg.size() == 1) {
          list.dots.append(
              {seg.front(), col, QColor{}, std::max(2.0, line_width_)});
        }
        seg.clear();
        continue;
      }
      seg.append(map_pt(pt));
    }
    if (seg.size() >= 2) {
      list.polylines.append(
          {std::move(seg), col, line_width_, curve.candidate});
    } else if (seg.size() == 1) {
      list.dots.append(
          {seg.front(), col, QColor{}, std::max(2.0, line_width_)});
    }
  }

  if (measured_subplot_ == subplot_index) {
    for (const auto& pick : picks_) {
      list.dots.append(
          {map_pt(pick.pt), appearance_.primary(), QColor(Qt::white), 4.0});
    }
  }
  return list;
}

void WaveXyController::pruneExpiredMeasurements() {
  if (measured_subplot_ < 0 || measured_subplot_ >= subplots_.size()) {
    picks_.clear();
    measured_subplot_ = -1;
    updateMeasurementSummary();
    return;
  }
  const auto& sp = subplots_[measured_subplot_];
  QVector<MeasurementPick> kept;
  for (const auto& pk : picks_) {
    bool alive = false;
    if (pk.curveIndex >= 0 && pk.curveIndex < sp.curves.size()) {
      for (const auto& pt : sp.curves[pk.curveIndex].paired.points) {
        if (pt.x() == pk.pt.x() && pt.y() == pk.pt.y()) {
          alive = true;
          break;
        }
      }
    }
    if (alive) kept.append(pk);
  }
  picks_ = std::move(kept);
  if (picks_.isEmpty()) measured_subplot_ = -1;
  updateMeasurementSummary();
}

void WaveXyController::updateMeasurementSummary() {
  if (picks_.isEmpty() || measured_subplot_ < 0 ||
      measured_subplot_ >= subplots_.size()) {
    measurement_summary_ =
        u"在同一分图双击两个样点可测量坐标差值，双击空白清除。"_s;
    measurement_tooltip_.clear();
    return;
  }
  const auto& sp = subplots_[measured_subplot_];
  const QString xu = UnitLabel(sp.key.xUnit, sp.key.xDiscrete);
  const QString yu = UnitLabel(sp.key.yUnit, sp.key.yDiscrete);
  if (picks_.size() == 1) {
    const auto& p = picks_[0];
    measurement_summary_ = u"已选 1 点: (%1, %2) · 再双击另一点测 ΔX/ΔY"_s.arg(
        FormatMeasure(p.pt.x(), xu), FormatMeasure(p.pt.y(), yu));
    measurement_tooltip_ = u"%1: (%2, %3)"_s.arg(
        p.sourceName, FormatMeasure(p.pt.x(), xu), FormatMeasure(p.pt.y(), yu));
  } else {
    const auto& a = picks_[0];
    const auto& b = picks_[1];
    measurement_summary_ = u"ΔX: %1　·　ΔY: %2"_s.arg(
        FormatMeasure(b.pt.x() - a.pt.x(), xu, true),
        FormatMeasure(b.pt.y() - a.pt.y(), yu, true));
    measurement_tooltip_ = u"1 [%1]: (%2, %3)\n2 [%4]: (%5, %6)"_s.arg(
        a.sourceName, FormatMeasure(a.pt.x(), xu), FormatMeasure(a.pt.y(), yu),
        b.sourceName, FormatMeasure(b.pt.x(), xu), FormatMeasure(b.pt.y(), yu));
  }
}

void WaveXyController::emitViewChanged() {
  view_revision_ = (view_revision_ == std::numeric_limits<int>::max())
                       ? 0
                       : view_revision_ + 1;
  emit viewChanged();
}

void WaveXyController::emitLayoutChanged() {
  layout_revision_ = (layout_revision_ == std::numeric_limits<int>::max())
                         ? 0
                         : layout_revision_ + 1;
  emit layoutChanged();
}
