/** @file gpu_analysis_item.cpp
 *  @brief 实现最新值、直方图与频谱分析计算、缓存、游标及 GPU 绘制。
 */

#include "gpu_analysis_item.hpp"

#include <QMouseEvent>
#include <QVariantMap>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <limits>

using namespace Qt::StringLiterals;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

QString DisplayUnit(const QString& u) { return u.isEmpty() ? u"无量纲"_s : u; }

QString CursorName(int index) {
  if (index == 0) return u"A"_s;
  if (index == 1) return u"B"_s;
  return u"C%1"_s.arg(index - 1);
}

QString FormatNum(double v, int decimals) {
  if (!std::isfinite(v)) return u"—"_s;
  return wave_math::formatAxisValue(v, 1.0, decimals);
}

}  // namespace

GpuAnalysisItem::GpuAnalysisItem(QQuickItem* parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton | Qt::MiddleButton);
}

void GpuAnalysisItem::setController(WaveAnalysisController* controller) {
  if (controller_ == controller) return;
  if (controller_) disconnect(controller_, nullptr, this, nullptr);
  controller_ = controller;
  if (controller_) {
    connect(controller_, &WaveAnalysisController::redrawNeeded, this,
            &QQuickItem::update);
    connect(controller_, &WaveAnalysisController::viewChanged, this,
            &QQuickItem::update);
    connect(controller_, &WaveAnalysisController::readoutChanged, this,
            &QQuickItem::update);
  }
  emit controllerChanged();
  update();
}

void GpuAnalysisItem::wheelEvent(QWheelEvent* event) {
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
  controller_->zoom(xr, yr, factor, true, true);
  event->accept();
}

void GpuAnalysisItem::mousePressEvent(QMouseEvent* event) {
  if (!controller_ || width() <= 1.0) {
    QQuickItem::mousePressEvent(event);
    return;
  }
  if (event->button() == Qt::MiddleButton) {
    panning_ = true;
    pan_last_pos_ = event->position();
    event->accept();
    return;
  }
  if (event->button() == Qt::RightButton) {
    const int hit = controller_->hitTestCursor(event->position().x(), width());
    if (hit >= 0) {
      const QPointF sc = mapToScene(event->position());
      emit controller_->cursorContextRequested(
          hit, controller_->cursorPosAt(hit), sc.x(), sc.y());
    }
    event->accept();
    return;
  }
  if (event->button() == Qt::LeftButton) {
    drag_cursor_ = -1;
    drag_hist_bound_ = -1;
    controller_->handlePress(event->position().x(), width(),
                             event->modifiers().testFlag(Qt::ShiftModifier),
                             drag_cursor_, drag_hist_bound_);
    event->accept();
    return;
  }
  QQuickItem::mousePressEvent(event);
}

void GpuAnalysisItem::mouseMoveEvent(QMouseEvent* event) {
  if (!controller_ || width() <= 1.0 || height() <= 1.0) {
    QQuickItem::mouseMoveEvent(event);
    return;
  }
  if (panning_ && event->buttons().testFlag(Qt::MiddleButton)) {
    const double dx = event->position().x() - pan_last_pos_.x();
    const double dy = event->position().y() - pan_last_pos_.y();
    pan_last_pos_ = event->position();
    controller_->pan(-dx / width(), dy / height());
    event->accept();
    return;
  }
  if (drag_hist_bound_ >= 0 && event->buttons().testFlag(Qt::LeftButton)) {
    controller_->handleMoveHistBound(drag_hist_bound_, event->position().x(),
                                     width());
    event->accept();
    return;
  }
  if (drag_cursor_ >= 0 && event->buttons().testFlag(Qt::LeftButton)) {
    controller_->handleMoveCursor(drag_cursor_, event->position().x(), width());
    event->accept();
    return;
  }
  QQuickItem::mouseMoveEvent(event);
}

void GpuAnalysisItem::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::MiddleButton && panning_) {
    panning_ = false;
    event->accept();
    return;
  }
  if (event->button() == Qt::LeftButton &&
      (drag_cursor_ >= 0 || drag_hist_bound_ >= 0)) {
    drag_cursor_ = -1;
    drag_hist_bound_ = -1;
    event->accept();
    return;
  }
  QQuickItem::mouseReleaseEvent(event);
}

void GpuAnalysisItem::mouseDoubleClickEvent(QMouseEvent* event) {
  if (!controller_ || event->button() != Qt::LeftButton || width() <= 1.0) {
    QQuickItem::mouseDoubleClickEvent(event);
    return;
  }
  controller_->handleDoubleClickX(
      event->position().x(), width(),
      event->modifiers().testFlag(Qt::ShiftModifier));
  event->accept();
}

QSGNode* GpuAnalysisItem::updatePaintNode(QSGNode* oldNode,
                                          UpdatePaintNodeData*) {
  if (!controller_) {
    delete oldNode;
    return nullptr;
  }
  const auto dl = controller_->buildDrawList(size());
  return wave_gpu::updatePlotSceneGraphNode(window(), oldNode, size(), dl);
}

// ============================================================================

WaveAnalysisController::WaveAnalysisController(QObject* parent)
    : QObject(parent) {
  cursors_ = {kNaN, kNaN};
}

void WaveAnalysisController::setMode(Mode mode) {
  if (mode_ == mode) return;
  mode_ = mode;
  manual_x_ = false;
  manual_y_ = false;
  cursors_ = {kNaN, kNaN};
  ++state_token_;
  recompute(true);
}

void WaveAnalysisController::setModeInt(int mode) {
  if (mode < 0 || mode > 2) return;
  setMode(static_cast<Mode>(mode));
}

void WaveAnalysisController::setChannels(
    const QVector<WavePlotChannel>& channels, double min_s, double max_s) {
  raw_channels_ = channels;
  min_s_ = min_s;
  max_s_ = max_s;

  QString prev_unit;
  if (selected_unit_idx_ >= 0 && selected_unit_idx_ < unit_keys_.size()) {
    prev_unit = unit_keys_[selected_unit_idx_];
  }

  QStringList next_units;
  for (const auto& ch : raw_channels_) {
    if (!next_units.contains(ch.unit)) {
      next_units.append(ch.unit);
    }
  }
  if (next_units != unit_keys_) {
    unit_keys_ = next_units;
    selected_unit_idx_ =
        std::max(0, static_cast<int>(unit_keys_.indexOf(prev_unit)));
    ++state_token_;
    emit unitsChanged();
  }
  recompute(false);
}

void WaveAnalysisController::resetView() {
  manual_x_ = false;
  manual_y_ = false;
  x_min_ = auto_x_min_;
  x_max_ = auto_x_max_;
  y_min_ = auto_y_min_;
  y_max_ = auto_y_max_;
  emit viewChanged();
  emit redrawNeeded();
}

QVector<WaveRangeAxis> WaveAnalysisController::rangeAxes() {
  QVector<WaveRangeAxis> axes;
  if (!has_plot_) return axes;
  const int tok = state_token_;
  if (mode_ == Mode::Latest) {
    axes.append({u"analysis_y"_s, u"条形图 · 纵轴"_s, y_min_, y_max_,
                 [this, tok](double lo, double hi) {
                   if (tok != state_token_ || !has_plot_ ||
                       mode_ != Mode::Latest ||
                       !wave_math::validAxisRange(lo, hi)) {
                     return false;
                   }
                   y_min_ = lo;
                   y_max_ = hi;
                   manual_y_ = true;
                   emit viewChanged();
                   emit redrawNeeded();
                   return true;
                 }});
  } else {
    const QString prefix = mode_ == Mode::Histogram ? u"直方图"_s : u"频谱"_s;
    axes.append({u"analysis_x"_s, prefix + u" · 横轴"_s, x_min_, x_max_,
                 [this, tok](double lo, double hi) {
                   if (tok != state_token_ || !has_plot_ ||
                       mode_ == Mode::Latest ||
                       !wave_math::validAxisRange(lo, hi)) {
                     return false;
                   }
                   x_min_ = lo;
                   x_max_ = hi;
                   manual_x_ = true;
                   emit viewChanged();
                   emit redrawNeeded();
                   return true;
                 }});
    axes.append({u"analysis_y"_s, prefix + u" · 纵轴"_s, y_min_, y_max_,
                 [this, tok](double lo, double hi) {
                   if (tok != state_token_ || !has_plot_ ||
                       mode_ == Mode::Latest ||
                       !wave_math::validAxisRange(lo, hi)) {
                     return false;
                   }
                   y_min_ = lo;
                   y_max_ = hi;
                   manual_y_ = true;
                   emit viewChanged();
                   emit redrawNeeded();
                   return true;
                 }});
  }
  return axes;
}

void WaveAnalysisController::setPlotFormat(double line_width, int x_decimals,
                                           int y_decimals) {
  line_width_ = std::clamp(line_width, 0.5, 10.0);
  x_decimals_ = x_decimals;
  y_decimals_ = y_decimals;
  updateReadout();
  emit viewChanged();
  emit redrawNeeded();
}

void WaveAnalysisController::setAppearance(const AppearanceTheme& theme) {
  appearance_ = theme;
  emit stateChanged();
  emit viewChanged();
  emit redrawNeeded();
}

void WaveAnalysisController::setSelectedUnitIndex(int index) {
  if (index < 0 || index >= unit_keys_.size() || selected_unit_idx_ == index) {
    return;
  }
  selected_unit_idx_ = index;
  manual_x_ = false;
  manual_y_ = false;
  ++state_token_;
  recompute(true);
}

void WaveAnalysisController::setBaselineValue(double v) {
  if (!std::isfinite(v) || baseline_value_ == v) return;
  baseline_value_ = v;
  emit paramsChanged();
  recompute(false);
}

void WaveAnalysisController::setHistogramBins(int bins) {
  const int clamped = std::clamp(bins, 2, 512);
  if (hist_bins_ == clamped) return;
  hist_bins_ = clamped;
  emit paramsChanged();
  if (mode_ == Mode::Histogram) recompute(false);
}

void WaveAnalysisController::setHistogramAutoRange(bool auto_range) {
  if (hist_auto_ == auto_range) return;
  hist_auto_ = auto_range;
  emit paramsChanged();
  if (mode_ == Mode::Histogram) recompute(false);
}

void WaveAnalysisController::setHistogramLower(double v) {
  if (!std::isfinite(v) || hist_lower_ == v) return;
  hist_lower_ = v;
  hist_auto_ = false;
  emit paramsChanged();
  if (mode_ == Mode::Histogram) recompute(false);
}

void WaveAnalysisController::setHistogramUpper(double v) {
  if (!std::isfinite(v) || hist_upper_ == v) return;
  hist_upper_ = v;
  hist_auto_ = false;
  emit paramsChanged();
  if (mode_ == Mode::Histogram) recompute(false);
}

void WaveAnalysisController::setFftCount(int count) {
  if (count < 16 || count > 4096 || (count & (count - 1)) != 0 ||
      fft_count_ == count) {
    return;
  }
  fft_count_ = count;
  emit paramsChanged();
  if (mode_ == Mode::Spectrum) recompute(false);
}

QString WaveAnalysisController::xTitle() const {
  const QString u =
      (selected_unit_idx_ >= 0 && selected_unit_idx_ < unit_keys_.size())
          ? DisplayUnit(unit_keys_[selected_unit_idx_])
          : u"无量纲"_s;
  if (mode_ == Mode::Latest) return {};
  if (mode_ == Mode::Histogram) return u;
  return u"频率 (Hz)"_s;
}

QString WaveAnalysisController::yTitle() const {
  const QString u =
      (selected_unit_idx_ >= 0 && selected_unit_idx_ < unit_keys_.size())
          ? DisplayUnit(unit_keys_[selected_unit_idx_])
          : u"无量纲"_s;
  if (mode_ == Mode::Latest) return u;
  if (mode_ == Mode::Histogram) return u"样点数"_s;
  return u"幅度 (%1)"_s.arg(u);
}

QVariantList WaveAnalysisController::xTicks() const {
  if (!has_plot_ || mode_ == Mode::Latest) return {};
  QVariantList out;
  for (const auto& tk :
       wave_math::computeNiceTicks(x_min_, x_max_, 6, 1.0, x_decimals_)) {
    QVariantMap m;
    m.insert(u"ratio"_s, tk.ratio);
    m.insert(u"label"_s, tk.label);
    out.append(m);
  }
  return out;
}

QVariantList WaveAnalysisController::yTicks() const {
  if (!has_plot_) return {};
  QVariantList out;
  for (const auto& tk :
       wave_math::computeNiceTicks(y_min_, y_max_, 5, 1.0, y_decimals_)) {
    QVariantMap m;
    m.insert(u"ratio"_s, tk.ratio);
    m.insert(u"label"_s, tk.label);
    out.append(m);
  }
  return out;
}

QVariantList WaveAnalysisController::legendItems() const {
  QVariantList out;
  for (const auto& c : computed_) {
    QVariantMap m;
    m.insert(u"name"_s, c.name);
    m.insert(u"color"_s, curveColor(c));
    m.insert(u"dashed"_s, c.candidate);
    out.append(m);
  }
  return out;
}

bool WaveAnalysisController::hasCursors() const {
  return std::any_of(cursors_.cbegin(), cursors_.cend(),
                     [](double v) { return std::isfinite(v); });
}

void WaveAnalysisController::setCursorAt(int index, double pos) {
  if (index < 0 || index >= cursors_.size() || !std::isfinite(pos)) return;
  cursors_[index] = pos;
  updateReadout();
  emit readoutChanged();
  emit redrawNeeded();
}

void WaveAnalysisController::addCursorAt(double pos) {
  if (!std::isfinite(pos)) return;
  if (!std::isfinite(cursors_[0])) {
    cursors_[0] = pos;
  } else if (!std::isfinite(cursors_[1])) {
    cursors_[1] = pos;
  } else {
    cursors_.append(pos);
  }
  updateReadout();
  emit readoutChanged();
  emit redrawNeeded();
}

void WaveAnalysisController::removeCursor(int index) {
  if (index < 0 || index >= cursors_.size()) return;
  if (index < 2) {
    cursors_[index] = kNaN;
  } else {
    cursors_.removeAt(index);
  }
  updateReadout();
  emit readoutChanged();
  emit redrawNeeded();
}

void WaveAnalysisController::clearCursors() {
  cursors_ = {kNaN, kNaN};
  updateReadout();
  emit readoutChanged();
  emit redrawNeeded();
}

double WaveAnalysisController::cursorPosAt(int index) const {
  return (index >= 0 && index < cursors_.size()) ? cursors_[index] : kNaN;
}

QVector<QPointF> WaveAnalysisController::seriesPoints(int index) const {
  if (index < 0 || index >= computed_.size()) return {};
  return computed_[index].points;
}

QString WaveAnalysisController::seriesName(int index) const {
  if (index < 0 || index >= computed_.size()) return {};
  return computed_[index].name;
}

std::optional<double> WaveAnalysisController::seriesLatestValue(
    int index) const {
  if (index < 0 || index >= computed_.size()) return std::nullopt;
  if (mode_ != Mode::Latest) return std::nullopt;
  return computed_[index].barValue;
}

bool WaveAnalysisController::seriesCandidate(int index) const {
  if (index < 0 || index >= computed_.size()) return false;
  return computed_[index].candidate;
}

int WaveAnalysisController::hitTestCursor(double x_px, double width_px,
                                          double tol) const {
  if (mode_ == Mode::Latest || width_px <= 1.0 ||
      !wave_math::validAxisRange(x_min_, x_max_)) {
    return -1;
  }
  int best = -1;
  double best_d = tol;
  const double span = x_max_ - x_min_;
  for (int i = 0; i < cursors_.size(); ++i) {
    if (!std::isfinite(cursors_[i])) continue;
    const double cx = (cursors_[i] - x_min_) / span * width_px;
    const double d = std::abs(cx - x_px);
    if (d <= best_d) {
      best_d = d;
      best = i;
    }
  }
  return best;
}

int WaveAnalysisController::hitTestHistBound(double x_px, double width_px,
                                             double tol) const {
  if (mode_ != Mode::Histogram || hist_auto_ || width_px <= 1.0 ||
      !wave_math::validAxisRange(x_min_, x_max_)) {
    return -1;
  }
  const double span = x_max_ - x_min_;
  const double lx = (hist_lower_ - x_min_) / span * width_px;
  const double ux = (hist_upper_ - x_min_) / span * width_px;
  const double dl = std::abs(lx - x_px);
  const double du = std::abs(ux - x_px);
  if (dl <= tol && dl <= du) return 0;
  if (du <= tol) return 1;
  return -1;
}

void WaveAnalysisController::handlePress(double x_px, double width_px,
                                         bool shift, int& out_cursor,
                                         int& out_hist_bound) {
  if (mode_ == Mode::Latest) return;
  const int hb = hitTestHistBound(x_px, width_px);
  if (hb >= 0) {
    out_hist_bound = hb;
    handleMoveHistBound(hb, x_px, width_px);
    return;
  }
  const int hit = hitTestCursor(x_px, width_px);
  if (hit >= 0) {
    out_cursor = hit;
    handleMoveCursor(hit, x_px, width_px);
    return;
  }
  int slot = 0;
  if (shift) {
    slot = 1;
  } else if (std::isfinite(cursors_[0]) && !std::isfinite(cursors_[1])) {
    slot = 1;
  }
  out_cursor = slot;
  handleMoveCursor(slot, x_px, width_px);
}

void WaveAnalysisController::handleMoveCursor(int cursor_index, double x_px,
                                              double width_px) {
  if (cursor_index < 0 || cursor_index >= cursors_.size()) return;
  cursors_[cursor_index] = pixelToX(x_px, width_px);
  updateReadout();
  emit readoutChanged();
  emit redrawNeeded();
}

void WaveAnalysisController::handleMoveHistBound(int bound_index, double x_px,
                                                 double width_px) {
  if (mode_ != Mode::Histogram || hist_auto_) return;
  const double val = pixelToX(x_px, width_px);
  if (bound_index == 0 && val < hist_upper_ - 1e-9) {
    hist_lower_ = val;
  } else if (bound_index == 1 && val > hist_lower_ + 1e-9) {
    hist_upper_ = val;
  } else {
    return;
  }
  emit paramsChanged();
  recompute(false);
}

void WaveAnalysisController::handleDoubleClickX(double x_px, double width_px,
                                                bool shift) {
  if (mode_ == Mode::Latest) return;
  const double pos = pixelToX(x_px, width_px);
  if (shift) {
    cursors_[1] = pos;
    updateReadout();
    emit readoutChanged();
    emit redrawNeeded();
  } else {
    addCursorAt(pos);
  }
}

void WaveAnalysisController::zoom(double xr, double yr, double factor, bool zx,
                                  bool zy) {
  if (!has_plot_ || !(factor > 0.0)) return;
  if (zx && mode_ != Mode::Latest &&
      wave_math::validAxisRange(x_min_, x_max_)) {
    const double span = x_max_ - x_min_;
    const double anchor = x_min_ + xr * span;
    const double ns = std::max(1e-6, span * factor);
    x_min_ = anchor - xr * ns;
    x_max_ = anchor + (1.0 - xr) * ns;
    manual_x_ = true;
  }
  if (zy && wave_math::validAxisRange(y_min_, y_max_)) {
    const double span = y_max_ - y_min_;
    const double anchor = y_min_ + yr * span;
    const double ns = std::max(1e-6, span * factor);
    y_min_ = anchor - yr * ns;
    y_max_ = anchor + (1.0 - yr) * ns;
    manual_y_ = true;
  }
  emit viewChanged();
  emit redrawNeeded();
}

void WaveAnalysisController::pan(double dx_ratio, double dy_ratio) {
  if (!has_plot_) return;
  if (mode_ == Mode::Latest) {
    const double sy = dy_ratio * (y_max_ - y_min_);
    baseline_value_ += sy;
    emit paramsChanged();
    recompute(false);
    return;
  }
  const double sx = dx_ratio * (x_max_ - x_min_);
  const double sy = dy_ratio * (y_max_ - y_min_);
  x_min_ += sx;
  x_max_ += sx;
  y_min_ += sy;
  y_max_ += sy;
  manual_x_ = true;
  manual_y_ = true;
  emit viewChanged();
  emit redrawNeeded();
}

wave_gpu::PlotDrawList WaveAnalysisController::buildDrawList(
    const QSizeF& size) const {
  wave_gpu::PlotDrawList list;
  list.canvasBackground = appearance_.plotCanvas();
  list.borderColor = appearance_.panelLine();
  if (!has_plot_ || size.width() < 2.0 || size.height() < 2.0 ||
      !wave_math::validAxisRange(x_min_, x_max_) ||
      !wave_math::validAxisRange(y_min_, y_max_)) {
    return list;
  }
  const double w = size.width();
  const double h = size.height();
  const QColor gc = appearance_.plotGrid();
  if (mode_ != Mode::Latest) {
    for (const auto& xt :
         wave_math::computeNiceTicks(x_min_, x_max_, 6, 1.0, x_decimals_)) {
      list.gridLines.append({{xt.ratio * w, 0.0}, {xt.ratio * w, h}, gc, 1.0});
    }
  }
  for (const auto& yt :
       wave_math::computeNiceTicks(y_min_, y_max_, 5, 1.0, y_decimals_)) {
    const double y = (1.0 - yt.ratio) * h;
    list.gridLines.append({{0.0, y}, {w, y}, gc, 1.0});
  }

  const double xs = w / (x_max_ - x_min_);
  const double ys = h / (y_max_ - y_min_);
  const auto map_pt = [&](const QPointF& p) -> QPointF {
    return {(p.x() - x_min_) * xs, (y_max_ - p.y()) * ys};
  };

  if (mode_ == Mode::Latest) {
    const double base_y = std::clamp((y_max_ - baseline_value_) * ys, 0.0, h);
    const int n = static_cast<int>(computed_.size());
    for (int i = 0; i < n; ++i) {
      const auto& bar = computed_[i];
      const double cx = (i + 0.5) / std::max(1, n) * w;
      const double top_y = (y_max_ - bar.barValue) * ys;
      const QColor col = curveColor(bar);
      const qreal bar_w =
          std::min<qreal>(14.0, std::max<qreal>(4.0, w / (n * 3.0)));
      const double y0 = std::min(base_y, top_y);
      const double bh = std::max(2.0, std::abs(top_y - base_y));
      list.rects.append({{cx - bar_w * 0.5, y0, bar_w, bh}, col});
      list.dots.append({{cx, top_y}, col, QColor{}, 3.5});
    }
    list.markerLines.append(
        {{0.0, base_y}, {w, base_y}, appearance_.mutedText(), 1.2, true});
    return list;
  }

  for (const auto& curve : computed_) {
    const QColor col = curveColor(curve);
    QVector<QPointF> px_pts;
    px_pts.reserve(curve.points.size());
    for (const auto& pt : curve.points) {
      px_pts.append(map_pt(pt));
    }
    if (mode_ == Mode::Histogram && px_pts.size() >= 2) {
      QColor fill = col;
      fill.setAlpha(45);
      list.fills.append({px_pts, (y_max_ - 0.0) * ys, fill});
    }
    if (px_pts.size() >= 2) {
      list.polylines.append(
          {std::move(px_pts), col, line_width_, curve.candidate});
    }
  }

  if (mode_ == Mode::Histogram && !hist_auto_) {
    const double lx = (hist_lower_ - x_min_) * xs;
    const double ux = (hist_upper_ - x_min_) * xs;
    const QColor bc = appearance_.primary();
    list.markerLines.append({{lx, 0.0}, {lx, h}, bc, 1.5, true});
    list.markerLines.append({{ux, 0.0}, {ux, h}, bc, 1.5, true});
  }

  for (int i = 0; i < cursors_.size(); ++i) {
    if (!std::isfinite(cursors_[i]) || cursors_[i] < x_min_ ||
        cursors_[i] > x_max_) {
      continue;
    }
    const double cx = (cursors_[i] - x_min_) * xs;
    list.markerLines.append({{cx, 0.0}, {cx, h}, cursorColor(i), 1.5, false});
  }
  return list;
}

void WaveAnalysisController::recompute(bool reset_view) {
  computed_.clear();
  bar_labels_.clear();
  has_plot_ = false;

  const QString active_unit =
      (selected_unit_idx_ >= 0 && selected_unit_idx_ < unit_keys_.size())
          ? unit_keys_[selected_unit_idx_]
          : QString{};

  filtered_series_.clear();
  for (int i = 0; i < raw_channels_.size(); ++i) {
    const auto& ch = raw_channels_[i];
    if (ch.unit != active_unit) continue;
    const int cidx = ch.colorIndex >= 0 ? ch.colorIndex : i;
    if (mode_ == Mode::Latest) {
      const auto latest = wave_math::latestLiveValueInRange(ch, min_s_, max_s_);
      if (latest) {
        filtered_series_.append(
            {ch.name, ch.unit, cidx, ch.reference, {}, latest});
      }
      if (!ch.candidate.isEmpty()) {
        WavePlotChannel cand_ch = ch;
        cand_ch.baseline = ch.candidate;
        cand_ch.liveSeries.reset();
        const auto c_latest =
            wave_math::latestLiveValueInRange(cand_ch, min_s_, max_s_);
        if (c_latest) {
          filtered_series_.append(
              {ch.name + u"（候选）"_s, ch.unit, cidx, true, {}, c_latest});
        }
      }
    } else {
      if (!ch.baseline.isEmpty()) {
        filtered_series_.append(
            {ch.name, ch.unit, cidx, ch.reference, ch.baseline, std::nullopt});
      }
      if (!ch.candidate.isEmpty()) {
        filtered_series_.append({ch.name + u"（候选）"_s, ch.unit, cidx, true,
                                 ch.candidate, std::nullopt});
      }
    }
  }

  double lx = std::numeric_limits<double>::infinity();
  double hx = -lx;
  double ly = lx;
  double hy = -ly;

  if (mode_ == Mode::Latest) {
    const int n = static_cast<int>(filtered_series_.size());
    for (int i = 0; i < n; ++i) {
      const auto& s = filtered_series_[i];
      if (!s.latestValue) continue;
      computed_.append({s.name, s.colorIndex, s.candidate, {}, *s.latestValue});
      QVariantMap bm;
      bm.insert(u"name"_s, s.name);
      bm.insert(u"valueText"_s, FormatNum(*s.latestValue, y_decimals_));
      bm.insert(u"ratio"_s, (i + 0.5) / std::max(1, n));
      bm.insert(u"color"_s, curveColor(computed_.back()));
      bar_labels_.append(bm);
      ly = std::min({ly, *s.latestValue, baseline_value_});
      hy = std::max({hy, *s.latestValue, baseline_value_});
    }
    has_plot_ = !computed_.isEmpty();
    lx = 0.0;
    hx = std::max(1.0, static_cast<double>(computed_.size()));
    ++compute_revision_;
  } else if (mode_ == Mode::Histogram) {
    bool any_recomputed = false;
    for (const auto& s : filtered_series_) {
      const auto [b, e] =
          wave_math::visibleSampleRange(s.points, min_s_, max_s_);
      const auto hres = hist_cache_.compute(
          s.points.constData(), s.points.size(), min_s_, max_s_, hist_bins_,
          hist_auto_, hist_lower_, hist_upper_, s.points, b, e);
      if (!hres.cacheHit) {
        any_recomputed = true;
      }
      if (!hres.valid) continue;
      if (hist_auto_) {
        hist_lower_ = hres.lower;
        hist_upper_ = hres.upper;
      }
      computed_.append(
          {s.name, s.colorIndex, s.candidate, hres.data.stepPolygon, 0.0});
      lx = std::min(lx, hres.lower);
      hx = std::max(hx, hres.upper);
      ly = 0.0;
      hy = std::max(hy, hres.data.maxCount);
    }
    if (any_recomputed) {
      ++compute_revision_;
    }
    has_plot_ = !computed_.isEmpty();
  } else {
    for (const auto& s : filtered_series_) {
      const auto [b, e] =
          wave_math::visibleSampleRange(s.points, min_s_, max_s_);
      const auto sp = wave_math::computeSpectrum(s.points, b, e, fft_count_);
      if (!sp.valid) continue;
      computed_.append({s.name, s.colorIndex, s.candidate, sp.points, 0.0});
      lx = 0.0;
      hx = std::max(hx, sp.maxFreq);
      ly = 0.0;
      hy = std::max(hy, sp.maxAmp);
    }
    has_plot_ = !computed_.isEmpty();
    ++compute_revision_;
  }

  if (has_plot_) {
    if (ly == hy) {
      const double p = std::max(0.1, std::abs(ly) * 0.1);
      ly -= p;
      hy += p;
    } else if (mode_ == Mode::Latest) {
      const double pad = (hy - ly) * 0.1;
      ly -= pad;
      hy += pad;
    } else {
      hy *= 1.08;
    }
    auto_x_min_ = lx;
    auto_x_max_ = hx > lx ? hx : lx + 1.0;
    auto_y_min_ = ly;
    auto_y_max_ = hy;
    if (reset_view || !manual_x_) {
      x_min_ = auto_x_min_;
      x_max_ = auto_x_max_;
    }
    if (reset_view || !manual_y_) {
      y_min_ = auto_y_min_;
      y_max_ = auto_y_max_;
    }
  }
  updateReadout();
  emit stateChanged();
  emit viewChanged();
  emit readoutChanged();
  emit redrawNeeded();
}

void WaveAnalysisController::updateReadout() {
  if (!has_plot_) {
    readout_ =
        mode_ == Mode::Spectrum
            ? u"当前可见窗口内连续等间隔有效样点不足（需 >= %1 点）。"_s.arg(
                  fft_count_)
            : u"当前单位下无有效分析样点。"_s;
    return;
  }
  if (mode_ == Mode::Latest) {
    readout_ = u"最新值对比 · 基准线 %1"_s.arg(
        FormatNum(baseline_value_, y_decimals_));
    return;
  }
  if (!hasCursors()) {
    readout_ = u"单击放置游标 A/B · 双击横轴追加游标 · 滚轮缩放"_s;
    return;
  }
  QStringList parts;
  for (int i = 0; i < cursors_.size(); ++i) {
    if (!std::isfinite(cursors_[i])) continue;
    QStringList vals;
    for (const auto& c : computed_) {
      const auto y = evalCurveAt(c.points, cursors_[i]);
      if (y) vals.append(u"%1=%2"_s.arg(c.name, FormatNum(*y, y_decimals_)));
    }
    parts.append(u"%1: %2 (%3)"_s.arg(CursorName(i),
                                      FormatNum(cursors_[i], x_decimals_),
                                      vals.join(u", "_s)));
  }
  if (std::isfinite(cursors_[0]) && std::isfinite(cursors_[1])) {
    parts.append(
        u"Δx: %1"_s.arg(FormatNum(cursors_[1] - cursors_[0], x_decimals_)));
  }
  readout_ = parts.join(u"　·　"_s);
}

double WaveAnalysisController::pixelToX(double x_px, double width_px) const {
  if (width_px <= 1.0) return x_min_;
  return x_min_ + (x_px / width_px) * (x_max_ - x_min_);
}

std::optional<double> WaveAnalysisController::evalCurveAt(
    const QVector<QPointF>& pts, double x) const {
  if (pts.isEmpty() || x < pts.first().x() || x > pts.last().x()) {
    return std::nullopt;
  }
  const auto it =
      std::lower_bound(pts.cbegin(), pts.cend(), x,
                       [](const QPointF& p, double v) { return p.x() < v; });
  if (it == pts.cend()) return pts.last().y();
  if (it == pts.cbegin() || it->x() == x) return it->y();
  const auto prev = std::prev(it);
  if (mode_ == Mode::Histogram) {
    return prev->y();
  }
  const double dx = it->x() - prev->x();
  if (!(dx > 0.0)) return it->y();
  const double t = (x - prev->x()) / dx;
  return prev->y() + t * (it->y() - prev->y());
}

QColor WaveAnalysisController::curveColor(const ComputedCurve& c) const {
  return appearance_.semanticInk(wavePlotChannelColor(c.colorIndex),
                                 appearance_.plotCanvas(), 3.0);
}

QColor WaveAnalysisController::cursorColor(int idx) const {
  const QColor raw = (idx % 2 == 0) ? QColor("#7f2651") : QColor("#155b41");
  return appearance_.semanticInk(raw, appearance_.plotCanvas(), 3.0);
}
