/** @file gpu_wave_plot_item.cpp
 *  @brief 实现多轨时域 GPU 波形图与游标、量程、测量点交互逻辑。
 */

#include "gpu_wave_plot_item.hpp"

#include <QMouseEvent>
#include <QQuickWindow>
#include <QVariantMap>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <limits>

using namespace Qt::StringLiterals;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kDefaultRangeMinDelta = 1e-6;

QString CursorName(int index) {
  if (index == 0) return u"A"_s;
  if (index == 1) return u"B"_s;
  return u"C%1"_s.arg(index - 1);
}

QString FormatVal(double v, double scale = 1.0) {
  if (!std::isfinite(v)) return u"—"_s;
  const double displayed = v * scale;
  const double clean = std::abs(displayed) < 1e-12 ? 0.0 : displayed;
  return QString::number(clean, 'g', 8);
}

QString FormatDelta(double v, double scale = 1.0) {
  if (!std::isfinite(v)) return u"—"_s;
  QString s = FormatVal(v, scale);
  if (v * scale > 0.0) s.prepend(u'+');
  return s;
}

std::optional<double> EvalSeriesInBounds(const QVector<QPointF>& pts,
                                         const WaveLiveSeries* live, double t,
                                         double& out_snapped_time) {
  const int n = live ? live->size() : static_cast<int>(pts.size());
  if (n <= 0) return std::nullopt;
  const auto sample_at = [&](int idx) -> QPointF {
    return live ? live->sample(idx) : pts[idx];
  };
  const auto break_before = [&](int idx) -> bool {
    return live && live->breakBefore(idx);
  };
  const double first_t = sample_at(0).x();
  const double last_t = sample_at(n - 1).x();
  if (t < first_t - 1e-9 || t > last_t + 1e-9) {
    return std::nullopt;
  }

  int lo = 0;
  int hi = n;
  while (lo < hi) {
    const int mid = lo + (hi - lo) / 2;
    if (sample_at(mid).x() < t) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  int next = lo;
  // 跳过同一时刻附带在真实样点前的 NaN 断点标记，保留真实读数。
  while (next + 1 < n && !std::isfinite(sample_at(next).y()) &&
         sample_at(next + 1).x() == sample_at(next).x()) {
    ++next;
  }

  QPointF chosen;
  if (next < n && (next == 0 || sample_at(next).x() == t)) {
    chosen = sample_at(next);
  } else if (next < n && break_before(next)) {
    // 游标落在两段之间时按缺测处理，不跨段吸附。
    return std::nullopt;
  } else if (next == n ||
             t - sample_at(next - 1).x() <= sample_at(next).x() - t) {
    chosen = sample_at(next - 1);
  } else {
    chosen = sample_at(next);
  }
  if (!std::isfinite(chosen.y())) {
    return std::nullopt;
  }
  out_snapped_time = chosen.x();
  return chosen.y();
}

}  // namespace

GpuWaveTrackItem::GpuWaveTrackItem(QQuickItem* parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton | Qt::MiddleButton);
}

void GpuWaveTrackItem::setController(WavePlotController* controller) {
  if (controller_ == controller) return;
  if (controller_) {
    disconnect(controller_, nullptr, this, nullptr);
  }
  controller_ = controller;
  if (controller_) {
    connect(controller_, &WavePlotController::redrawNeeded, this,
            &QQuickItem::update);
    connect(controller_, &WavePlotController::viewChanged, this,
            &QQuickItem::update);
    connect(controller_, &WavePlotController::cursorsChanged, this,
            &QQuickItem::update);
  }
  emit controllerChanged();
  update();
}

void GpuWaveTrackItem::setTrackIndex(int index) {
  if (track_index_ == index) return;
  track_index_ = index;
  emit trackIndexChanged();
  update();
}

void GpuWaveTrackItem::geometryChange(const QRectF& newGeometry,
                                      const QRectF& oldGeometry) {
  QQuickItem::geometryChange(newGeometry, oldGeometry);
  if (controller_ && newGeometry.width() > 2.0 &&
      newGeometry.width() != oldGeometry.width()) {
    controller_->setCanvasWidthHint(newGeometry.width());
  }
  update();
}

void GpuWaveTrackItem::wheelEvent(QWheelEvent* event) {
  if (!controller_ || width() <= 1.0 || height() <= 1.0) {
    event->ignore();
    return;
  }
  if (controller_->liveRunning()) {
    event->accept();
    return;
  }
  const int dy = event->angleDelta().y();
  if (dy == 0) {
    event->ignore();
    return;
  }
  const double factor = std::pow(1.25, -dy / 120.0);
  const double xr = std::clamp(event->position().x() / width(), 0.0, 1.0);
  const double yr =
      std::clamp(1.0 - event->position().y() / height(), 0.0, 1.0);
  controller_->zoomTrack(track_index_, xr, yr, factor, true, true);
  event->accept();
}

void GpuWaveTrackItem::mousePressEvent(QMouseEvent* event) {
  if (!controller_ || width() <= 1.0) {
    QQuickItem::mousePressEvent(event);
    return;
  }
  if (event->button() == Qt::MiddleButton) {
    if (!controller_->liveRunning()) {
      panning_ = true;
      pan_last_pos_ = event->position();
    }
    event->accept();
    return;
  }
  if (event->button() == Qt::RightButton) {
    const int hit = controller_->hitTestCursor(event->position().x(), width());
    if (hit >= 0) {
      const double t = controller_->cursorTimeAt(hit);
      const QPointF scene_pt = mapToScene(event->position());
      emit controller_->cursorContextRequested(hit, t, scene_pt.x(),
                                               scene_pt.y());
    }
    event->accept();
    return;
  }
  if (event->button() == Qt::LeftButton) {
    if (controller_->liveRunning()) {
      event->accept();
      return;
    }
    pre_press_cursors_ = controller_->cursorPositions();
    had_pre_press_cursors_ = true;
    dragging_cursor_ = -1;
    controller_->handleTrackPress(
        track_index_, event->position().x(), width(),
        event->modifiers().testFlag(Qt::ShiftModifier), dragging_cursor_);
    event->accept();
    return;
  }
  QQuickItem::mousePressEvent(event);
}

void GpuWaveTrackItem::mouseMoveEvent(QMouseEvent* event) {
  if (!controller_ || width() <= 1.0) {
    QQuickItem::mouseMoveEvent(event);
    return;
  }
  if (panning_ && event->buttons().testFlag(Qt::MiddleButton)) {
    const double dx = event->position().x() - pan_last_pos_.x();
    pan_last_pos_ = event->position();
    controller_->panTime(-dx / width());
    event->accept();
    return;
  }
  if (dragging_cursor_ >= 0 && event->buttons().testFlag(Qt::LeftButton)) {
    controller_->handleTrackMoveCursor(track_index_, dragging_cursor_,
                                       event->position().x(), width());
    event->accept();
    return;
  }
  QQuickItem::mouseMoveEvent(event);
}

void GpuWaveTrackItem::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::MiddleButton && panning_) {
    panning_ = false;
    event->accept();
    return;
  }
  if (event->button() == Qt::LeftButton && dragging_cursor_ >= 0) {
    dragging_cursor_ = -1;
    event->accept();
    return;
  }
  QQuickItem::mouseReleaseEvent(event);
}

void GpuWaveTrackItem::mouseDoubleClickEvent(QMouseEvent* event) {
  if (!controller_ || event->button() != Qt::LeftButton || width() <= 1.0 ||
      height() <= 1.0 || controller_->liveRunning()) {
    QQuickItem::mouseDoubleClickEvent(event);
    return;
  }
  dragging_cursor_ = -1;
  controller_->handleTrackDoubleClick(
      track_index_, event->position().x(), event->position().y(), width(),
      height(), pre_press_cursors_, had_pre_press_cursors_);
  had_pre_press_cursors_ = false;
  event->accept();
}

QSGNode* GpuWaveTrackItem::updatePaintNode(QSGNode* oldNode,
                                           UpdatePaintNodeData*) {
  if (!controller_ || track_index_ < 0 ||
      track_index_ >= controller_->trackCount()) {
    delete oldNode;
    return nullptr;
  }
  const auto draw_list = controller_->buildTrackDrawList(track_index_, size());
  return wave_gpu::updatePlotSceneGraphNode(window(), oldNode, size(),
                                            draw_list);
}

// ============================================================================

WavePlotController::WavePlotController(QObject* parent) : QObject(parent) {
  cursors_ = {kNaN, kNaN};
}

void WavePlotController::setChannels(QVector<WavePlotChannel> channels,
                                     bool reset_view) {
  showing_live_ = false;
  live_running_ = false;
  channels_ = std::move(channels);
  ++data_revision_;
  if (reset_view) {
    manual_time_range_ = false;
    cursors_ = {kNaN, kNaN};
    next_cursor_ = 0;
    measurements_.clear();
    measurement_summary_.clear();
  }
  rebuildTracks(reset_view);
}

void WavePlotController::setLiveWindow(QVector<WavePlotChannel> channels,
                                       double start_s, double end_s,
                                       bool running) {
  if (!wave_math::validAxisRange(start_s, end_s)) {
    return;
  }
  const bool was_live = showing_live_;
  showing_live_ = true;
  live_running_ = running;

  QVector<QPair<QString, bool>> prev_groups;
  for (const auto& t : tracks_) {
    prev_groups.append({t.groupKey, t.discrete});
  }

  channels_ = std::move(channels);
  ++data_revision_;

  QVector<QPair<QString, bool>> next_groups;
  for (const auto& ch : channels_) {
    const QString key = ch.trackGroup.isEmpty() ? ch.unit : ch.trackGroup;
    const QPair<QString, bool> gk{key, ch.discrete};
    if (!next_groups.contains(gk)) {
      next_groups.append(gk);
    }
  }

  data_x_min_ = start_s;
  data_x_max_ = end_s;
  if (running || !manual_time_range_ || !was_live) {
    time_min_ = start_s;
    time_max_ = end_s;
    manual_time_range_ = false;
  } else {
    if (time_max_ > end_s || time_min_ < start_s) {
      time_min_ = std::clamp(time_min_, start_s, end_s);
      time_max_ = std::clamp(time_max_, start_s, end_s);
      if (!wave_math::validAxisRange(time_min_, time_max_)) {
        time_min_ = start_s;
        time_max_ = end_s;
      }
    }
  }

  if (prev_groups == next_groups && !tracks_.isEmpty()) {
    // 分轨结构一致时原地更新样点与范围，避免 QML Repeater 重建节点。
    for (auto& tr : tracks_) {
      tr.channelIndices.clear();
    }
    for (int i = 0; i < channels_.size(); ++i) {
      const QString key = channels_[i].trackGroup.isEmpty()
                              ? channels_[i].unit
                              : channels_[i].trackGroup;
      for (auto& tr : tracks_) {
        if (tr.groupKey == key && tr.discrete == channels_[i].discrete) {
          tr.channelIndices.append(i);
          break;
        }
      }
    }
    for (auto& tr : tracks_) {
      computeTrackAutoBounds(tr);
      applyTrackYRange(tr);
    }
    refreshReadouts();
    emit stateChanged();
    emitViewChanged();
    emit redrawNeeded();
    return;
  }

  measurements_.clear();
  measurement_summary_.clear();
  rebuildTracks(true);
}

void WavePlotController::resetView() {
  manual_time_range_ = false;
  manual_y_ranges_.clear();
  time_min_ = data_x_min_;
  time_max_ = data_x_max_;
  for (auto& tr : tracks_) {
    applyTrackYRange(tr);
  }
  notifyTimeRangeChanged();
  emitViewChanged();
  emit redrawNeeded();
}

void WavePlotController::resetTimeRange() {
  manual_time_range_ = false;
  time_min_ = data_x_min_;
  time_max_ = data_x_max_;
  notifyTimeRangeChanged();
  emitViewChanged();
  emit redrawNeeded();
}

QVector<WaveRangeAxis> WavePlotController::rangeAxes() {
  QVector<WaveRangeAxis> axes;
  if (tracks_.isEmpty()) {
    return axes;
  }
  if (!live_running_) {
    const int tok = rebuild_token_;
    axes.append({u"time"_s, u"时间轴 (s)"_s, time_min_, time_max_,
                 [this, tok](double lo, double hi) {
                   if (tok != rebuild_token_ ||
                       !wave_math::validAxisRange(lo, hi) || live_running_) {
                     return false;
                   }
                   time_min_ = lo;
                   time_max_ = hi;
                   manual_time_range_ = true;
                   notifyTimeRangeChanged();
                   emitViewChanged();
                   emit redrawNeeded();
                   return true;
                 }});
  }
  for (int idx = 0; idx < tracks_.size(); ++idx) {
    const auto& tr = tracks_[idx];
    QString lbl;
    if (tr.groupKey == u"error"_s) {
      lbl = tr.unit.isEmpty() ? u"时域纵轴 (误差)"_s
                              : u"时域纵轴 (误差 %1)"_s.arg(tr.unit);
    } else {
      const QString u = tr.unit.isEmpty()
                            ? (tr.discrete ? u"离散状态"_s : u"无量纲"_s)
                            : tr.unit;
      lbl = u"时域纵轴 (%1)"_s.arg(u);
    }
    const QPair<QString, bool> gk{tr.groupKey, tr.discrete};
    const int tok = rebuild_token_;
    axes.append({u"y:%1:%2"_s.arg(idx).arg(tr.groupKey), lbl, tr.yMin, tr.yMax,
                 [this, idx, gk, tok](double lo, double hi) {
                   if (tok != rebuild_token_ || idx >= tracks_.size() ||
                       !wave_math::validAxisRange(lo, hi)) {
                     return false;
                   }
                   auto& t = tracks_[idx];
                   if (t.groupKey != gk.first || t.discrete != gk.second) {
                     return false;
                   }
                   manual_y_ranges_[gk] = {lo, hi};
                   t.yMin = lo;
                   t.yMax = hi;
                   emitViewChanged();
                   emit redrawNeeded();
                   return true;
                 }});
  }
  return axes;
}

void WavePlotController::setCompact(bool compact) {
  if (compact_ == compact) return;
  compact_ = compact;
  emitLayoutChanged();
  emitViewChanged();
}

void WavePlotController::setShowLegend(bool show) {
  if (show_legend_ == show) return;
  show_legend_ = show;
  emitLayoutChanged();
}

void WavePlotController::setTrackOverlays(
    const QVector<WavePlotTrackOverlay>& overlays, bool replot) {
  bool changed = overlays_.size() != overlays.size();
  if (!changed) {
    for (int i = 0; i < overlays.size(); ++i) {
      if (overlays_[i].title != overlays[i].title ||
          overlays_[i].readout != overlays[i].readout ||
          overlays_[i].colorIndex != overlays[i].colorIndex) {
        changed = true;
        break;
      }
    }
  }
  if (!changed) return;
  overlays_ = overlays;
  emitOverlayChanged();
  if (replot) {
    emit redrawNeeded();
  }
}

double WavePlotController::liveDataStart(double start_s, double end_s) const {
  const double span = std::max(0.0, end_s - start_s);
  const double pad =
      span * (line_width_ + 2.0) / std::max(120.0, canvas_width_px_);
  return start_s - pad;
}

std::pair<double, double> WavePlotController::trackYRange(
    int track_index) const {
  if (track_index < 0 || track_index >= tracks_.size()) {
    return {-1.0, 1.0};
  }
  return {tracks_[track_index].yMin, tracks_[track_index].yMax};
}

bool WavePlotController::trackHasManualYRange(int track_index) const {
  if (track_index < 0 || track_index >= tracks_.size()) {
    return false;
  }
  const auto& tr = tracks_[track_index];
  return manual_y_ranges_.contains({tr.groupKey, tr.discrete});
}

void WavePlotController::setTimeRangeChanged(std::function<void()> on_change) {
  time_range_changed_ = std::move(on_change);
}

void WavePlotController::setAppearance(const AppearanceTheme& theme) {
  appearance_ = theme;
  refreshReadouts();
  emitLayoutChanged();
  emitViewChanged();
  emitOverlayChanged();
  emit cursorsChanged();
  emit redrawNeeded();
}

void WavePlotController::setPlotFormat(double line_width, int x_decimals,
                                       int y_decimals) {
  line_width_ = std::clamp(line_width, 0.5, 10.0);
  x_decimals_ = x_decimals;
  y_decimals_ = y_decimals;
  emitViewChanged();
  emit redrawNeeded();
}

void WavePlotController::restoreCursors(const QVector<double>& positions) {
  cursors_ = {kNaN, kNaN};
  next_cursor_ = 0;
  for (int i = 0; i < positions.size(); ++i) {
    const double t = positions[i];
    if (i < 2) {
      cursors_[i] = std::isfinite(t) ? t : kNaN;
    } else if (std::isfinite(t)) {
      cursors_.append(t);
    }
  }
  measurements_.clear();
  measurement_summary_.clear();
  refreshReadouts();
  emit cursorsChanged();
  emit redrawNeeded();
}

void WavePlotController::clearCursors() {
  cursors_ = {kNaN, kNaN};
  next_cursor_ = 0;
  measurements_.clear();
  measurement_summary_.clear();
  refreshReadouts();
  emit cursorsChanged();
  emit redrawNeeded();
}

void WavePlotController::clearMeasurements() {
  if (measurements_.isEmpty() && measurement_summary_.isEmpty()) return;
  measurements_.clear();
  measurement_summary_.clear();
  emit cursorsChanged();
  emit redrawNeeded();
}

void WavePlotController::setCursorAt(int index, double time_sec) {
  if (index < 0 || index >= cursors_.size() || !std::isfinite(time_sec)) {
    return;
  }
  cursors_[index] = time_sec;
  refreshReadouts();
  emit cursorsChanged();
  emit redrawNeeded();
}

void WavePlotController::addCursorAt(double time_sec) {
  if (!std::isfinite(time_sec)) return;
  if (!std::isfinite(cursors_[0])) {
    cursors_[0] = time_sec;
  } else if (!std::isfinite(cursors_[1])) {
    cursors_[1] = time_sec;
  } else {
    cursors_.append(time_sec);
  }
  refreshReadouts();
  emit cursorsChanged();
  emit redrawNeeded();
}

void WavePlotController::removeCursor(int index) {
  if (index < 0 || index >= cursors_.size()) return;
  if (index < 2) {
    cursors_[index] = kNaN;
  } else {
    cursors_.removeAt(index);
  }
  measurements_.erase(std::remove_if(measurements_.begin(), measurements_.end(),
                                     [index](const MeasurementPoint& m) {
                                       return m.cursorIndex == index;
                                     }),
                      measurements_.end());
  if (index >= 2) {
    for (auto& m : measurements_) {
      if (m.cursorIndex > index) {
        --m.cursorIndex;
      }
    }
  }
  refreshReadouts();
  emit cursorsChanged();
  emit redrawNeeded();
}

bool WavePlotController::hasCursors() const {
  return std::any_of(cursors_.cbegin(), cursors_.cend(),
                     [](double v) { return std::isfinite(v); });
}

QString WavePlotController::cursorSummary() const {
  if (!hasCursors()) {
    return {};
  }
  const bool ms = useMilliseconds();
  const double scale = ms ? 1000.0 : 1.0;
  const QString unit = ms ? u"ms"_s : u"s"_s;
  QStringList parts;
  for (int i = 0; i < cursors_.size(); ++i) {
    if (std::isfinite(cursors_[i])) {
      parts.append(u"%1: %2 %3"_s.arg(CursorName(i),
                                      FormatVal(cursors_[i], scale), unit));
    }
  }
  if (std::isfinite(cursors_[0]) && std::isfinite(cursors_[1])) {
    parts.append(u"Δt (B−A): %1 %2"_s.arg(
        FormatDelta(cursors_[1] - cursors_[0], scale), unit));
  }
  return parts.join(u"　·　"_s);
}

bool WavePlotController::useMilliseconds() const {
  const double span = time_max_ - time_min_;
  return span > 0.0 && span < 1.0;
}

QString WavePlotController::xUnitTitle() const {
  return useMilliseconds() ? u"时间 (ms)"_s : u"时间 (s)"_s;
}

QVariantList WavePlotController::xTicks() const {
  const auto ticks = wave_math::computeNiceTicks(
      time_min_, time_max_, 6, useMilliseconds() ? 1000.0 : 1.0, x_decimals_);
  QVariantList out;
  for (const auto& tk : ticks) {
    QVariantMap m;
    m.insert(u"ratio"_s, tk.ratio);
    m.insert(u"label"_s, tk.label);
    out.append(m);
  }
  return out;
}

QVariantList WavePlotController::cursorMarks() const {
  QVariantList out;
  for (int i = 0; i < cursors_.size(); ++i) {
    out.append(QVariantMap{{u"name"_s, CursorName(i)},
                           {u"color"_s, cursorColorFor(i)},
                           {u"time"_s, cursors_[i]}});
  }
  return out;
}

void WavePlotController::setNextCursor(int index) {
  next_cursor_ = index == 1 ? 1 : 0;
  emit cursorsChanged();
}

QString WavePlotController::trackHeading(int track_index) const {
  if (track_index < 0 || track_index >= tracks_.size()) return {};
  const auto& tr = tracks_[track_index];
  if (tr.discrete) return u"状态码"_s;
  if (tr.unit.isEmpty()) return u"占空比"_s;
  if (tr.unit == u"A") return u"电流 / A"_s;
  if (tr.unit == u"turn") return u"位置 / turn"_s;
  if (tr.unit == u"turn/s") return u"速度 / (turn/s)"_s;
  if (tr.unit == u"turn/s²") return u"加速度 / (turn/s²)"_s;
  if (tr.unit == u"码") return u"ADC 原始码"_s;
  return tr.unit;
}

QVariantList WavePlotController::trackLegend(int track_index) const {
  if (track_index < 0 || track_index >= tracks_.size()) return {};
  QVariantList out;
  for (int ci : tracks_[track_index].channelIndices) {
    out.append(QVariantMap{{u"name"_s, channels_[ci].name},
                           {u"color"_s, channelColorFor(ci)}});
  }
  return out;
}

QString WavePlotController::trackUnit(int track_index) const {
  if (track_index < 0 || track_index >= tracks_.size()) return {};
  const auto& tr = tracks_[track_index];
  return tr.unit.isEmpty() ? (tr.discrete ? u"离散状态"_s : u"无量纲"_s)
                           : tr.unit;
}

bool WavePlotController::trackDiscrete(int track_index) const {
  if (track_index < 0 || track_index >= tracks_.size()) return false;
  return tracks_[track_index].discrete;
}

int WavePlotController::yTickTarget() const {
  // 分图多时每张都矮，刻度少一些才不会叠在一起。
  return compact_ ? 3 : (tracks_.size() >= 3 ? 4 : 6);
}

QVariantList WavePlotController::trackYTicks(int track_index) const {
  if (track_index < 0 || track_index >= tracks_.size()) return {};
  const auto& tr = tracks_[track_index];
  const auto ticks = wave_math::computeNiceTicks(
      tr.yMin, tr.yMax, yTickTarget(), 1.0, y_decimals_);
  QVariantList out;
  for (const auto& tk : ticks) {
    QVariantMap m;
    m.insert(u"ratio"_s, tk.ratio);
    m.insert(u"label"_s, tk.label);
    out.append(m);
  }
  return out;
}

QString WavePlotController::trackOverlayTitle(int track_index) const {
  if (track_index >= 0 && track_index < overlays_.size()) {
    return overlays_[track_index].title;
  }
  return {};
}

QString WavePlotController::trackOverlayReadout(int track_index) const {
  if (track_index >= 0 && track_index < overlays_.size()) {
    return overlays_[track_index].readout;
  }
  return {};
}

QColor WavePlotController::trackOverlayColor(int track_index) const {
  if (track_index >= 0 && track_index < overlays_.size() &&
      overlays_[track_index].colorIndex >= 0) {
    return appearance_.semanticInk(
        wavePlotChannelColor(overlays_[track_index].colorIndex),
        appearance_.surface(), 3.0);
  }
  if (track_index >= 0 && track_index < tracks_.size() &&
      !tracks_[track_index].channelIndices.isEmpty()) {
    return channelColorFor(tracks_[track_index].channelIndices.front());
  }
  return appearance_.headingText();
}

double WavePlotController::cursorTimeAt(int index) const {
  return (index >= 0 && index < cursors_.size()) ? cursors_[index] : kNaN;
}

QString WavePlotController::cursorNameAt(int index) const {
  return CursorName(index);
}

void WavePlotController::setCanvasWidthHint(double width_px) {
  canvas_width_px_ = std::max(64.0, width_px);
}

int WavePlotController::hitTestCursor(double x_px, double width_px,
                                      double tolerance_px) const {
  if (width_px <= 1.0 || !wave_math::validAxisRange(time_min_, time_max_)) {
    return -1;
  }
  int best = -1;
  double best_dist = tolerance_px;
  const double span = time_max_ - time_min_;
  for (int i = 0; i < cursors_.size(); ++i) {
    if (!std::isfinite(cursors_[i])) continue;
    const double cx = (cursors_[i] - time_min_) / span * width_px;
    const double dist = std::abs(cx - x_px);
    if (dist <= best_dist) {
      best_dist = dist;
      best = i;
    }
  }
  return best;
}

double WavePlotController::pixelToTime(double x_px, double width_px) const {
  if (width_px <= 1.0) return time_min_;
  return time_min_ + (x_px / width_px) * (time_max_ - time_min_);
}

void WavePlotController::handleTrackPress(int track_index, double x_px,
                                          double width_px, bool shift,
                                          int& out_dragging_cursor) {
  // 按在已有游标上是拖动它，按在空白处才放置下一个。
  const int hit = shift ? -1 : hitTestCursor(x_px, width_px);
  const int slot = shift ? 1 : (hit >= 0 ? hit : next_cursor_);
  next_before_press_ = next_cursor_;
  if (hit < 0) next_cursor_ = 1 - slot;
  out_dragging_cursor = slot;
  handleTrackMoveCursor(track_index, slot, x_px, width_px);
}

void WavePlotController::handleTrackMoveCursor(int track_index,
                                               int cursor_index, double x_px,
                                               double width_px) {
  if (cursor_index < 0 || cursor_index >= cursors_.size()) return;
  const double raw_t = pixelToTime(x_px, width_px);
  const double snapped = snapToTrackTime(track_index, raw_t);
  cursors_[cursor_index] = std::isfinite(snapped) ? snapped : raw_t;
  refreshReadouts();
  emit cursorsChanged();
  emit redrawNeeded();
}

void WavePlotController::handleTrackDoubleClick(
    int track_index, double x_px, double y_px, double width_px,
    double height_px, const QVector<double>& pre_press_cursors,
    bool restore_pre_press) {
  if (restore_pre_press && pre_press_cursors.size() >= 2) {
    cursors_ = pre_press_cursors;
    next_cursor_ = next_before_press_;
  }
  const int hit = hitTestCursor(x_px, width_px, 9.0);
  int picked_cursor = -1;
  double picked_x = kNaN;
  double picked_y = kNaN;
  if (hit >= 0 && std::isfinite(cursors_[hit])) {
    picked_cursor = hit;
    picked_x = cursors_[hit];
    if (const auto pt = snapToTrackPoint(track_index, picked_x)) {
      picked_y = pt->y();
    }
  } else {
    const double target_x = pixelToTime(x_px, width_px);
    if (const auto pt = snapToTrackPoint(track_index, target_x)) {
      if (track_index >= 0 && track_index < tracks_.size()) {
        const auto& tr = tracks_[track_index];
        const double sx =
            (pt->x() - time_min_) / (time_max_ - time_min_) * width_px;
        const double sy = (tr.yMax - pt->y()) / (tr.yMax - tr.yMin) * height_px;
        if (std::abs(sx - x_px) <= 18.0 && std::abs(sy - y_px) <= 24.0) {
          picked_x = pt->x();
          picked_y = pt->y();
        }
      }
    }
  }

  if (!std::isfinite(picked_x)) {
    measurements_.clear();
    measurement_summary_.clear();
    refreshReadouts();
    emit cursorsChanged();
    emit redrawNeeded();
    return;
  }

  // 检查是否重复双击同一点/同游标 -> 清除
  for (int i = 0; i < measurements_.size(); ++i) {
    const bool same = picked_cursor >= 0
                          ? (measurements_[i].cursorIndex == picked_cursor)
                          : (measurements_[i].cursorIndex < 0 &&
                             measurements_[i].trackIndex == track_index &&
                             std::abs(measurements_[i].x - picked_x) < 1e-12);
    if (same) {
      measurements_.removeAt(i);
      goto finalize;
    }
  }
  if (measurements_.size() >= 3) {
    measurements_.clear();
  }
  measurements_.append({picked_cursor, track_index, picked_x, picked_y,
                        std::isfinite(picked_y)});

finalize:
  refreshReadouts();
  emit cursorsChanged();
  emit redrawNeeded();
}

void WavePlotController::handleXAxisDoubleClick(double x_px, double width_px,
                                                bool shift) {
  if (live_running_ || width_px <= 1.0) return;
  const double t = pixelToTime(x_px, width_px);
  if (shift) {
    cursors_[1] = t;
    refreshReadouts();
    emit cursorsChanged();
    emit redrawNeeded();
  } else {
    addCursorAt(t);
  }
}

void WavePlotController::zoomTrack(int track_index, double x_ratio,
                                   double y_ratio, double factor, bool zoom_x,
                                   bool zoom_y) {
  if (live_running_ || !(factor > 0.0)) return;
  if (zoom_x && wave_math::validAxisRange(time_min_, time_max_)) {
    const double span = time_max_ - time_min_;
    const double anchor = time_min_ + x_ratio * span;
    const double next_span = std::max(kDefaultRangeMinDelta, span * factor);
    time_min_ = anchor - x_ratio * next_span;
    time_max_ = anchor + (1.0 - x_ratio) * next_span;
    manual_time_range_ = true;
    notifyTimeRangeChanged();
  }
  if (zoom_y && track_index >= 0 && track_index < tracks_.size()) {
    auto& tr = tracks_[track_index];
    if (wave_math::validAxisRange(tr.yMin, tr.yMax)) {
      const double span = tr.yMax - tr.yMin;
      const double anchor = tr.yMin + y_ratio * span;
      const double next_span = std::max(kDefaultRangeMinDelta, span * factor);
      tr.yMin = anchor - y_ratio * next_span;
      tr.yMax = anchor + (1.0 - y_ratio) * next_span;
      manual_y_ranges_[{tr.groupKey, tr.discrete}] = {tr.yMin, tr.yMax};
    }
  }
  emitViewChanged();
  emit redrawNeeded();
}

void WavePlotController::panTime(double dx_ratio) {
  if (live_running_ || !wave_math::validAxisRange(time_min_, time_max_)) {
    return;
  }
  const double shift = dx_ratio * (time_max_ - time_min_);
  time_min_ += shift;
  time_max_ += shift;
  manual_time_range_ = true;
  notifyTimeRangeChanged();
  emitViewChanged();
  emit redrawNeeded();
}

wave_gpu::PlotDrawList WavePlotController::buildTrackDrawList(
    int track_index, const QSizeF& size) const {
  wave_gpu::PlotDrawList list;
  list.canvasBackground = appearance_.plotCanvas();
  list.borderColor = appearance_.panelLine();
  if (track_index < 0 || track_index >= tracks_.size() || size.width() < 2.0 ||
      size.height() < 2.0 || !wave_math::validAxisRange(time_min_, time_max_)) {
    return list;
  }
  const auto& tr = tracks_[track_index];
  if (!wave_math::validAxisRange(tr.yMin, tr.yMax)) {
    return list;
  }

  const QColor grid_color = appearance_.plotGrid();
  for (const auto& xt : wave_math::computeNiceTicks(
           time_min_, time_max_, 6, useMilliseconds() ? 1000.0 : 1.0,
           x_decimals_)) {
    const qreal x = xt.ratio * size.width();
    list.gridLines.append(
        {{x, 0.0}, {x, size.height()}, grid_color, 1.0, false});
  }
  for (const auto& yt : wave_math::computeNiceTicks(
           tr.yMin, tr.yMax, yTickTarget(), 1.0, y_decimals_)) {
    const qreal y = (1.0 - yt.ratio) * size.height();
    list.gridLines.append(
        {{0.0, y}, {size.width(), y}, grid_color, 1.0, false});
  }

  const double w = size.width();
  const double h = size.height();
  const auto add_curve = [&](const QVector<QPointF>& pts,
                             const WaveLiveSeries* live, const QColor& color,
                             bool dashed, bool discrete) {
    const auto dec = wave_math::decimateTimeSeries(
        pts, live, time_min_, time_max_, tr.yMin, tr.yMax, w, h, discrete);
    for (const auto& seg : dec.segments) {
      list.polylines.append({seg, color, line_width_, dashed});
    }
    for (const auto& dot : dec.isolatedDots) {
      list.dots.append({dot, color, QColor{}, std::max(2.0, line_width_)});
    }
  };

  for (int ci : tr.channelIndices) {
    const auto& ch = channels_[ci];
    const QColor c = channelColorFor(ci);
    if (ch.liveSeries) {
      add_curve({}, ch.liveSeries.get(), c, ch.reference, ch.discrete);
    } else if (!ch.baseline.isEmpty()) {
      add_curve(ch.baseline, nullptr, c, ch.reference, ch.discrete);
    }
    if (!ch.candidate.isEmpty()) {
      add_curve(ch.candidate, nullptr, c, true, ch.discrete);
    }
  }

  // 游标线
  const double t_span = time_max_ - time_min_;
  for (int i = 0; i < cursors_.size(); ++i) {
    const double t = cursors_[i];
    if (!std::isfinite(t) || t < time_min_ || t > time_max_) continue;
    const qreal x = (t - time_min_) / t_span * w;
    list.markerLines.append({{x, 0.0}, {x, h}, cursorColorFor(i), 1.5, false});
  }

  // 测量高亮圆点
  for (const auto& m : measurements_) {
    if (m.trackIndex != track_index || !m.valid || m.x < time_min_ ||
        m.x > time_max_) {
      continue;
    }
    const qreal mx = (m.x - time_min_) / t_span * w;
    const qreal my = (tr.yMax - m.y) / (tr.yMax - tr.yMin) * h;
    list.dots.append({{mx, my}, appearance_.primary(), QColor(Qt::white), 4.0});
  }

  return list;
}

void WavePlotController::rebuildTracks(bool reset_view) {
  ++rebuild_token_;
  tracks_.clear();

  double min_x = std::numeric_limits<double>::infinity();
  double max_x = -min_x;

  for (int i = 0; i < channels_.size(); ++i) {
    const auto& ch = channels_[i];
    const QString key = ch.trackGroup.isEmpty() ? ch.unit : ch.trackGroup;
    int found = -1;
    for (int t = 0; t < tracks_.size(); ++t) {
      if (tracks_[t].groupKey == key && tracks_[t].discrete == ch.discrete) {
        found = t;
        break;
      }
    }
    if (found < 0) {
      found = static_cast<int>(tracks_.size());
      tracks_.append({key, ch.unit, ch.discrete, {}, -1.0, 1.0, -1.0, 1.0});
    }
    tracks_[found].channelIndices.append(i);

    if (ch.liveSeries && ch.liveSeries->size() > 0) {
      min_x = std::min(min_x, ch.liveSeries->sample(0).x());
      max_x =
          std::max(max_x, ch.liveSeries->sample(ch.liveSeries->size() - 1).x());
    }
    if (!ch.baseline.isEmpty()) {
      min_x = std::min(min_x, ch.baseline.first().x());
      max_x = std::max(max_x, ch.baseline.last().x());
    }
    if (!ch.candidate.isEmpty()) {
      min_x = std::min(min_x, ch.candidate.first().x());
      max_x = std::max(max_x, ch.candidate.last().x());
    }
  }

  if (!showing_live_) {
    if (!std::isfinite(min_x)) {
      data_x_min_ = 0.0;
      data_x_max_ = 1.0;
    } else if (min_x == max_x) {
      data_x_min_ = min_x - 0.005;
      data_x_max_ = max_x + 0.005;
    } else {
      data_x_min_ = min_x;
      data_x_max_ = max_x;
    }
    if (reset_view || !manual_time_range_) {
      time_min_ = data_x_min_;
      time_max_ = data_x_max_;
    } else {
      if (time_min_ > data_x_max_ || time_max_ < data_x_min_) {
        // 保留用户手动设置的时间范围
      }
    }
  }

  for (auto& tr : tracks_) {
    computeTrackAutoBounds(tr);
    applyTrackYRange(tr);
  }
  refreshReadouts();
  emit stateChanged();
  emitLayoutChanged();
  emitViewChanged();
  emitOverlayChanged();
  emit cursorsChanged();
  emit redrawNeeded();
}

void WavePlotController::computeTrackAutoBounds(Track& track) const {
  double lo = std::numeric_limits<double>::infinity();
  double hi = -lo;
  for (int ci : track.channelIndices) {
    const auto& ch = channels_[ci];
    if (ch.liveBounds && std::isfinite(ch.liveBounds->first) &&
        std::isfinite(ch.liveBounds->second) &&
        ch.liveBounds->first <= ch.liveBounds->second) {
      lo = std::min(lo, ch.liveBounds->first);
      hi = std::max(hi, ch.liveBounds->second);
      continue;
    }
    if (ch.liveSeries && ch.liveSeries->size() > 0) {
      const auto ex = ch.liveSeries->extrema(0, ch.liveSeries->size() - 1);
      if (ex.minimum >= 0) {
        lo = std::min(lo, ch.liveSeries->sample(ex.minimum).y());
        hi = std::max(hi, ch.liveSeries->sample(ex.maximum).y());
      }
    }
    for (const auto& pt : ch.baseline) {
      if (std::isfinite(pt.y())) {
        lo = std::min(lo, pt.y());
        hi = std::max(hi, pt.y());
      }
    }
    for (const auto& pt : ch.candidate) {
      if (std::isfinite(pt.y())) {
        lo = std::min(lo, pt.y());
        hi = std::max(hi, pt.y());
      }
    }
  }
  if (!std::isfinite(lo)) {
    track.autoYMin = -1.0;
    track.autoYMax = 1.0;
    return;
  }
  if (lo == hi) {
    const double pad = std::max(0.1, std::abs(lo) * 0.1);
    track.autoYMin = lo - pad;
    track.autoYMax = hi + pad;
    return;
  }
  const double margin = (hi - lo) * 0.06;
  track.autoYMin = lo - margin;
  track.autoYMax = hi + margin;
}

void WavePlotController::applyTrackYRange(Track& track) {
  const auto it = manual_y_ranges_.constFind({track.groupKey, track.discrete});
  if (it != manual_y_ranges_.constEnd() &&
      wave_math::validAxisRange(it->first, it->second)) {
    track.yMin = it->first;
    track.yMax = it->second;
  } else {
    track.yMin = track.autoYMin;
    track.yMax = track.autoYMax;
  }
}

void WavePlotController::updateMeasurementSummary() {
  measurements_.erase(
      std::remove_if(measurements_.begin(), measurements_.end(),
                     [this](const MeasurementPoint& m) {
                       return m.cursorIndex >= 0 &&
                              (m.cursorIndex >= cursors_.size() ||
                               !std::isfinite(cursors_[m.cursorIndex]));
                     }),
      measurements_.end());
  for (auto& m : measurements_) {
    if (m.cursorIndex < 0) continue;
    m.x = cursors_[m.cursorIndex];
    if (const auto pt = snapToTrackPoint(m.trackIndex, m.x)) {
      m.y = pt->y();
      m.valid = std::isfinite(m.y);
    } else {
      m.y = kNaN;
      m.valid = false;
    }
  }
  if (measurements_.isEmpty()) {
    measurement_summary_.clear();
    return;
  }
  const bool ms = useMilliseconds();
  const double scale = ms ? 1000.0 : 1.0;
  const QString unit = ms ? u"ms"_s : u"s"_s;
  if (measurements_.size() == 1) {
    const auto& m0 = measurements_[0];
    measurement_summary_ = u"已选 1 点 t = %1 %2（再双击一点测 Δt / Δy）"_s.arg(
        FormatVal(m0.x, scale), unit);
    return;
  }
  const auto& m0 = measurements_[0];
  const auto& m1 = measurements_[1];
  QString text = u"测量 Δt: %1 %2"_s.arg(FormatDelta(m1.x - m0.x, scale), unit);
  if (m0.valid && m1.valid && m0.trackIndex == m1.trackIndex &&
      m0.trackIndex < tracks_.size()) {
    const QString u = trackUnit(m0.trackIndex);
    text += u"　·　Δy: %1 %2"_s.arg(FormatDelta(m1.y - m0.y), u);
  }
  if (measurements_.size() >= 3) {
    QVector<double> ts{measurements_[0].x, measurements_[1].x,
                       measurements_[2].x};
    std::sort(ts.begin(), ts.end());
    const double span = ts[2] - ts[0];
    text += span > 0.0 ? u"　·　占空比 %1%"_s.arg(
                             100.0 * (ts[1] - ts[0]) / span, 0, 'f', 4)
                       : u"　·　占空比 —"_s;
  }
  measurement_summary_ = text;
}

void WavePlotController::refreshReadouts() {
  updateMeasurementSummary();
  readout_rows_.clear();
  if (!hasCursors() || channels_.isEmpty()) {
    return;
  }
  const double ta = cursors_[0];
  const double tb = cursors_[1];
  const bool has_a = std::isfinite(ta);
  const bool has_b = std::isfinite(tb);

  for (int i = 0; i < channels_.size(); ++i) {
    const auto& ch = channels_[i];
    const QColor col = channelColorFor(i);
    const auto add_run = [&](const QString& run_name,
                             const QVector<QPointF>& pts,
                             const WaveLiveSeries* live) {
      double snap_a = ta;
      double snap_b = tb;
      const auto va = has_a ? EvalSeriesInBounds(pts, live, ta, snap_a)
                            : std::optional<double>{};
      const auto vb = has_b ? EvalSeriesInBounds(pts, live, tb, snap_b)
                            : std::optional<double>{};
      QString delta_str = u"—"_s;
      if (va && vb) {
        delta_str = FormatDelta(*vb - *va);
      }
      QVariantMap row;
      row.insert(u"channel"_s, ch.name);
      row.insert(u"unit"_s, ch.unit);
      row.insert(u"run"_s, run_name);
      row.insert(u"valA"_s, va ? FormatVal(*va) : u"—"_s);
      row.insert(u"valB"_s, vb ? FormatVal(*vb) : u"—"_s);
      row.insert(u"delta"_s, delta_str);
      row.insert(
          u"tooltip"_s,
          (va ? u"A @ %1 s"_s.arg(snap_a, 0, 'g', 7) : u"A 超出范围"_s) +
              u" · "_s +
              (vb ? u"B @ %1 s"_s.arg(snap_b, 0, 'g', 7) : u"B 超出范围"_s));
      row.insert(u"color"_s, col);
      readout_rows_.append(row);
    };

    if (ch.liveSeries) {
      add_run(ch.reference ? u"参考"_s : u"实时"_s, {}, ch.liveSeries.get());
    } else {
      add_run(u"基线"_s, ch.baseline, nullptr);
      if (!ch.candidate.isEmpty()) {
        add_run(u"候选"_s, ch.candidate, nullptr);
      }
    }
  }
}

double WavePlotController::snapToTrackTime(int track_index,
                                           double target_x) const {
  const auto pt = snapToTrackPoint(track_index, target_x);
  return pt ? pt->x() : target_x;
}

std::optional<QPointF> WavePlotController::snapToTrackPoint(
    int track_index, double target_x) const {
  if (track_index < 0 || track_index >= tracks_.size()) {
    return std::nullopt;
  }
  const auto& tr = tracks_[track_index];
  std::optional<QPointF> best;
  double best_dx = std::numeric_limits<double>::infinity();
  auto try_pt = [&](const QPointF& pt) {
    const double d = std::abs(pt.x() - target_x);
    if (d < best_dx) {
      best_dx = d;
      best = pt;
    }
  };
  for (int ci : tr.channelIndices) {
    const auto& ch = channels_[ci];
    if (ch.liveSeries) {
      const int idx =
          wave_math::nearestFiniteLiveSample(*ch.liveSeries, target_x);
      if (idx >= 0) try_pt(ch.liveSeries->sample(idx));
    } else if (!ch.baseline.isEmpty()) {
      const int idx = wave_math::nearestFiniteSample(ch.baseline, target_x);
      if (idx >= 0) try_pt(ch.baseline[idx]);
    }
    if (!ch.candidate.isEmpty()) {
      const int idx = wave_math::nearestFiniteSample(ch.candidate, target_x);
      if (idx >= 0) try_pt(ch.candidate[idx]);
    }
  }
  return best;
}

QColor WavePlotController::channelColorFor(int channel_idx) const {
  const int color_idx = (channel_idx >= 0 && channel_idx < channels_.size() &&
                         channels_[channel_idx].colorIndex >= 0)
                            ? channels_[channel_idx].colorIndex
                            : channel_idx;
  return appearance_.semanticInk(wavePlotChannelColor(color_idx),
                                 appearance_.plotCanvas(), 3.0);
}

QColor WavePlotController::cursorColorFor(int cursor_idx) const {
  const QColor raw =
      (cursor_idx % 2 == 0) ? QColor("#7f2651") : QColor("#155b41");
  return appearance_.semanticInk(raw, appearance_.plotCanvas(), 3.0);
}

void WavePlotController::notifyTimeRangeChanged() {
  if (time_range_changed_) {
    time_range_changed_();
  }
}

void WavePlotController::emitViewChanged() {
  view_revision_ = (view_revision_ == std::numeric_limits<int>::max())
                       ? 0
                       : view_revision_ + 1;
  emit viewChanged();
}

void WavePlotController::emitLayoutChanged() {
  layout_revision_ = (layout_revision_ == std::numeric_limits<int>::max())
                         ? 0
                         : layout_revision_ + 1;
  emit layoutChanged();
}

void WavePlotController::emitOverlayChanged() {
  overlay_revision_ = (overlay_revision_ == std::numeric_limits<int>::max())
                          ? 0
                          : overlay_revision_ + 1;
  emit overlayChanged();
}
