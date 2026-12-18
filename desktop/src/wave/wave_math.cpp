/** @file wave_math.cpp
 *  @brief 实现波形分块极值抽取、游标吸附、X-Y 配对与频谱分析计算。
 */

#include "wave_math.hpp"

#include <QtGlobal>
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <tuple>

using namespace Qt::StringLiterals;

namespace wave_math {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct SpectrumTables {
  int count = 0;
  QVector<double> hann;
  QVector<std::complex<double>> twiddles;
};

const SpectrumTables& spectrumTables(int count) {
  thread_local SpectrumTables cached;
  if (cached.count == count) {
    return cached;
  }
  cached.count = count;
  cached.hann.resize(count);
  for (int i = 0; i < count; ++i) {
    cached.hann[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * i / count);
  }
  cached.twiddles.clear();
  cached.twiddles.reserve(count - 1);
  for (int width = 2; width <= count; width *= 2) {
    for (int i = 0; i < width / 2; ++i) {
      cached.twiddles.append(std::polar(1.0, -2.0 * kPi * i / width));
    }
  }
  return cached;
}

double roundPx(double value) {
  return value >= 0.0 ? std::floor(value + 0.5) : std::ceil(value - 0.5);
}

bool continuesStraight(const QPointF& a, const QPointF& b, const QPointF& c) {
  if (a.x() == b.x() && b.x() == c.x()) {
    return (b.y() > a.y()) == (c.y() > b.y());
  }
  return a.y() == b.y() && b.y() == c.y() && (b.x() > a.x()) == (c.x() > b.x());
}

void appendDecimatedPixel(QVector<QPointF>& out, QPointF pt) {
  if (!out.isEmpty() && out.back().x() == pt.x() && out.back().y() == pt.y()) {
    return;
  }
  if (out.size() >= 2 &&
      continuesStraight(out[out.size() - 2], out.back(), pt)) {
    out.back() = pt;
  } else {
    out.append(pt);
  }
}

std::optional<double> consumeSameTimeSample(const QPointF*& point,
                                            const QPointF* end,
                                            bool& disconnected) {
  const double time = point->x();
  std::optional<double> value;
  for (; point != end && point->x() == time; ++point) {
    if (std::isfinite(point->y())) {
      value = point->y();
    } else {
      disconnected = true;
    }
  }
  return value;
}

template <typename FetchFn>
int lowerBoundTimeFn(int count, double target_x, FetchFn&& fetch_x) {
  int first = 0;
  int end = count;
  while (first < end) {
    const int mid = first + (end - first) / 2;
    if (fetch_x(mid) < target_x) {
      first = mid + 1;
    } else {
      end = mid;
    }
  }
  return first;
}

template <typename FetchFn>
int upperBoundTimeFn(int count, double target_x, FetchFn&& fetch_x) {
  int first = 0;
  int end = count;
  while (first < end) {
    const int mid = first + (end - first) / 2;
    if (fetch_x(mid) <= target_x) {
      first = mid + 1;
    } else {
      end = mid;
    }
  }
  return first;
}

}  // namespace

bool validAxisRange(double minimum, double maximum) {
  return minimum < maximum && std::isfinite(maximum - minimum);
}

QString formatAxisValue(double value, double display_scale, int decimals) {
  const double displayed = value * display_scale;
  const double clean = std::abs(displayed) < 1e-12 ? 0.0 : displayed;
  if (decimals < 0) {
    return QString::number(clean, 'g', 7);
  }
  return QString::number(clean, 'f', decimals);
}

QVector<AxisTick> computeNiceTicks(double minimum, double maximum,
                                   int max_major, double display_scale,
                                   int decimals) {
  if (!validAxisRange(minimum, maximum)) {
    return {};
  }
  const int target = std::max(2, max_major);
  const double span = maximum - minimum;
  const double d_span = span * display_scale;
  const double raw_step = d_span / std::max(1, target - 1);
  const double exp10 = std::pow(10.0, std::floor(std::log10(raw_step)));
  const double norm = raw_step / exp10;
  double nice_norm = 10.0;
  if (norm <= 1.5) {
    nice_norm = 1.0;
  } else if (norm <= 3.0) {
    nice_norm = 2.0;
  } else if (norm <= 7.0) {
    nice_norm = 5.0;
  }
  const double step = (nice_norm * exp10) / display_scale;
  if (!(step > 0.0) || !std::isfinite(step)) {
    return {};
  }
  const double start_k = std::ceil((minimum - step * 1e-9) / step);
  const double end_k = std::floor((maximum + step * 1e-9) / step);
  QVector<AxisTick> ticks;
  const int max_iter = 32;
  int iter = 0;
  for (double k = start_k; k <= end_k && iter < max_iter; k += 1.0, ++iter) {
    const double val = k * step;
    const double ratio = (val - minimum) / span;
    if (ratio < -1e-6 || ratio > 1.0 + 1e-6) {
      continue;
    }
    ticks.append({val, std::clamp(ratio, 0.0, 1.0),
                  formatAxisValue(val, display_scale, decimals)});
  }
  if (ticks.size() < 2) {
    ticks = {
        {minimum, 0.0, formatAxisValue(minimum, display_scale, decimals)},
        {maximum, 1.0, formatAxisValue(maximum, display_scale, decimals)},
    };
  }
  return ticks;
}

int nearestFiniteSample(const QVector<QPointF>& samples, double target_x,
                        double min_x, double max_x) {
  if (samples.isEmpty()) {
    return -1;
  }
  const int n = static_cast<int>(samples.size());
  const auto fetch_x = [&](int i) { return samples[i].x(); };
  const int lo = lowerBoundTimeFn(n, min_x, fetch_x);
  const int hi = upperBoundTimeFn(n, max_x, fetch_x);
  if (lo >= hi) {
    return -1;
  }
  int pivot = lowerBoundTimeFn(n, target_x, fetch_x);
  pivot = std::clamp(pivot, lo, hi - 1);

  int best = -1;
  double best_dist = std::numeric_limits<double>::infinity();
  for (int i = pivot; i < hi; ++i) {
    if (std::isfinite(samples[i].y())) {
      const double d = std::abs(samples[i].x() - target_x);
      if (d < best_dist) {
        best = i;
        best_dist = d;
      }
      break;
    }
  }
  for (int i = pivot - 1; i >= lo; --i) {
    if (std::abs(samples[i].x() - target_x) > best_dist) {
      break;
    }
    if (std::isfinite(samples[i].y())) {
      const double d = std::abs(samples[i].x() - target_x);
      if (d < best_dist) {
        best = i;
        best_dist = d;
      }
      break;
    }
  }
  return best;
}

int nearestFiniteLiveSample(const WaveLiveSeries& series, double target_x,
                            double min_x, double max_x) {
  const int n = series.size();
  if (n <= 0) {
    return -1;
  }
  const auto fetch_x = [&](int i) { return series.sample(i).x(); };
  const int lo = lowerBoundTimeFn(n, min_x, fetch_x);
  const int hi = upperBoundTimeFn(n, max_x, fetch_x);
  if (lo >= hi) {
    return -1;
  }
  int pivot = lowerBoundTimeFn(n, target_x, fetch_x);
  pivot = std::clamp(pivot, lo, hi - 1);

  int best = -1;
  double best_dist = std::numeric_limits<double>::infinity();
  for (int i = pivot; i < hi; ++i) {
    const QPointF pt = series.sample(i);
    if (std::isfinite(pt.y())) {
      const double d = std::abs(pt.x() - target_x);
      if (d < best_dist) {
        best = i;
        best_dist = d;
      }
      break;
    }
  }
  for (int i = pivot - 1; i >= lo; --i) {
    const QPointF pt = series.sample(i);
    if (std::abs(pt.x() - target_x) > best_dist) {
      break;
    }
    if (std::isfinite(pt.y())) {
      const double d = std::abs(pt.x() - target_x);
      if (d < best_dist) {
        best = i;
        best_dist = d;
      }
      break;
    }
  }
  return best;
}

std::optional<double> latestLiveValueInRange(const WavePlotChannel& channel,
                                             double min_s, double max_s) {
  if (channel.liveSeries) {
    const auto& src = *channel.liveSeries;
    const int n = src.size();
    if (n <= 0) {
      return std::nullopt;
    }
    const int hi =
        upperBoundTimeFn(n, max_s, [&](int i) { return src.sample(i).x(); });
    if (hi == 0) {
      return std::nullopt;
    }
    // 最右侧可见样点为缺测时返回空，避免把前一有效值误显示为当前最新值。
    const QPointF pt = src.sample(hi - 1);
    if (pt.x() < min_s || !std::isfinite(pt.y())) {
      return std::nullopt;
    }
    return pt.y();
  }
  const auto& pts = channel.baseline;
  const int n = static_cast<int>(pts.size());
  const int hi = upperBoundTimeFn(n, max_s, [&](int i) { return pts[i].x(); });
  if (hi == 0) {
    return std::nullopt;
  }
  const QPointF& pt = pts[hi - 1];
  if (pt.x() < min_s || !std::isfinite(pt.y())) {
    return std::nullopt;
  }
  return pt.y();
}

DecimatedCurve decimateTimeSeries(const QVector<QPointF>& samples,
                                  const WaveLiveSeries* live_series,
                                  double x_min, double x_max, double y_min,
                                  double y_max, double width_px,
                                  double height_px, bool discrete) {
  DecimatedCurve result;
  if (!validAxisRange(x_min, x_max) || !validAxisRange(y_min, y_max) ||
      width_px <= 1.0 || height_px <= 1.0) {
    return result;
  }
  const int count =
      live_series ? live_series->size() : static_cast<int>(samples.size());
  if (count <= 0) {
    return result;
  }

  const auto sample_at = [&](int i) -> QPointF {
    return live_series ? live_series->sample(i) : samples[i];
  };
  const auto break_before = [&](int i) -> bool {
    return live_series ? live_series->breakBefore(i) : false;
  };
  const auto fetch_x = [&](int i) -> double { return sample_at(i).x(); };

  int first = lowerBoundTimeFn(count, x_min, fetch_x);
  if (first > 0) {
    --first;
  }
  int last = upperBoundTimeFn(count, x_max, fetch_x);
  last = std::min(count - 1, last);
  if (first > last) {
    return result;
  }

  const double x_scale = width_px / (x_max - x_min);
  const double y_scale = height_px / (y_max - y_min);
  const auto map_pt = [&](const QPointF& p) -> QPointF {
    return {(p.x() - x_min) * x_scale, (y_max - p.y()) * y_scale};
  };

  // 将索引区间拆分到各个不含缺测/断点的连续子段再投影。
  const int visible_count = last - first + 1;
  const bool dense =
      !discrete && visible_count > std::max(512, qRound(width_px * 2.0));

  if (live_series && dense) {
    // 百万点实时/索引序列采用 O(像素宽度 * log N) 分桶极值索引，
    // 避免整段线性扫描样本；仅对包含有效且有断点的像素列内扫描。
    QVector<QPointF> poly;
    poly.reserve(std::min(visible_count, qRound(width_px) * 4));
    auto flush_poly = [&] {
      if (poly.size() >= 2) {
        result.segments.append(std::move(poly));
      } else if (poly.size() == 1) {
        result.isolatedDots.append(poly.front());
      }
      poly.clear();
    };
    for (int col_start = first; col_start <= last;) {
      const double col_x = roundPx(map_pt(live_series->sample(col_start)).x());
      const double col_max_time = x_min + ((col_x + 0.5) / x_scale);
      int col_end = upperBoundTimeFn(last + 1, col_max_time, fetch_x) - 1;
      col_end = std::clamp(col_end, col_start, last);

      const auto ex = live_series->extrema(col_start, col_end);
      if (ex.minimum < 0) {
        flush_poly();
      } else if (ex.hasGap) {
        for (int s = col_start; s <= col_end;) {
          const QPointF p0 = live_series->sample(s);
          if (live_series->breakBefore(s) || !std::isfinite(p0.y())) {
            flush_poly();
          }
          if (!std::isfinite(p0.y())) {
            ++s;
            continue;
          }
          int min_i = s;
          int max_i = s;
          double min_y = p0.y();
          double max_y = p0.y();
          int seg_end = s;
          while (seg_end + 1 <= col_end) {
            if (live_series->breakBefore(seg_end + 1)) {
              break;
            }
            const double y = live_series->sample(seg_end + 1).y();
            if (!std::isfinite(y)) {
              break;
            }
            ++seg_end;
            if (y < min_y) {
              min_y = y;
              min_i = seg_end;
            }
            if (y > max_y) {
              max_y = y;
              max_i = seg_end;
            }
          }
          std::array<int, 4> picks{s, min_i, max_i, seg_end};
          std::sort(picks.begin(), picks.end());
          const auto unique_end = std::unique(picks.begin(), picks.end());
          for (auto it = picks.begin(); it != unique_end; ++it) {
            const QPointF px = map_pt(live_series->sample(*it));
            appendDecimatedPixel(poly, {roundPx(px.x()), px.y()});
          }
          s = seg_end + 1;
        }
      } else {
        std::array<int, 4> picks{col_start, ex.minimum, ex.maximum, col_end};
        std::sort(picks.begin(), picks.end());
        const auto unique_end = std::unique(picks.begin(), picks.end());
        for (auto it = picks.begin(); it != unique_end; ++it) {
          const QPointF px = map_pt(live_series->sample(*it));
          appendDecimatedPixel(poly, {roundPx(px.x()), px.y()});
        }
      }
      col_start = col_end + 1;
    }
    flush_poly();
    return result;
  }

  for (int i = first; i <= last;) {
    const QPointF p0 = sample_at(i);
    if (!std::isfinite(p0.y())) {
      ++i;
      continue;
    }
    int seg_end = i;
    while (seg_end + 1 <= last) {
      if (break_before(seg_end + 1)) {
        break;
      }
      if (!std::isfinite(sample_at(seg_end + 1).y())) {
        break;
      }
      ++seg_end;
    }
    const int seg_len = seg_end - i + 1;
    if (seg_len == 1) {
      result.isolatedDots.append(map_pt(p0));
      i = seg_end + 1;
      continue;
    }

    QVector<QPointF> poly;
    if (discrete) {
      poly.reserve(seg_len * 2);
      QPointF prev = map_pt(p0);
      poly.append(prev);
      for (int k = i + 1; k <= seg_end; ++k) {
        const QPointF cur = map_pt(sample_at(k));
        poly.append({cur.x(), prev.y()});
        poly.append(cur);
        prev = cur;
      }
    } else if (!dense) {
      poly.reserve(seg_len);
      for (int k = i; k <= seg_end; ++k) {
        poly.append(map_pt(sample_at(k)));
      }
    } else {
      // 按像素列保留首、极小、极大与末样点；分块视图优先走 O(块数) 极值索引。
      poly.reserve(std::min(seg_len, qRound(width_px) * 4));
      for (int col_start = i; col_start <= seg_end;) {
        const double col_x = roundPx(map_pt(sample_at(col_start)).x());
        const double col_max_time = x_min + ((col_x + 0.5) / x_scale);
        int col_end = upperBoundTimeFn(seg_end + 1, col_max_time, fetch_x) - 1;
        col_end = std::clamp(col_end, col_start, seg_end);

        int min_idx = col_start;
        int max_idx = col_start;
        if (live_series && (col_end - col_start) >= 64) {
          const auto ex = live_series->extrema(col_start, col_end);
          if (ex.minimum >= 0) {
            min_idx = ex.minimum;
          }
          if (ex.maximum >= 0) {
            max_idx = ex.maximum;
          }
        } else {
          double min_y = sample_at(col_start).y();
          double max_y = min_y;
          for (int k = col_start + 1; k <= col_end; ++k) {
            const double y = sample_at(k).y();
            if (y < min_y) {
              min_y = y;
              min_idx = k;
            }
            if (y > max_y) {
              max_y = y;
              max_idx = k;
            }
          }
        }
        std::array<int, 4> picks{col_start, min_idx, max_idx, col_end};
        std::sort(picks.begin(), picks.end());
        const auto unique_end = std::unique(picks.begin(), picks.end());
        for (auto it = picks.begin(); it != unique_end; ++it) {
          const QPointF px = map_pt(sample_at(*it));
          appendDecimatedPixel(poly, {roundPx(px.x()), px.y()});
        }
        col_start = col_end + 1;
      }
    }
    if (poly.size() >= 2) {
      result.segments.append(std::move(poly));
    } else if (poly.size() == 1) {
      result.isolatedDots.append(poly.front());
    }
    i = seg_end + 1;
  }
  return result;
}

PairedXySamples pairXySamples(const QVector<QPointF>& x_samples,
                              const QVector<QPointF>& y_samples, double min_s,
                              double max_s) {
  if (x_samples.isEmpty() || y_samples.isEmpty() || min_s > max_s) {
    return {};
  }
  const auto before = [](const QPointF& pt, double t) { return pt.x() < t; };
  const auto after = [](double t, const QPointF& pt) { return t < pt.x(); };
  auto x_it =
      std::lower_bound(x_samples.constData(),
                       x_samples.constData() + x_samples.size(), min_s, before);
  auto y_it =
      std::lower_bound(y_samples.constData(),
                       y_samples.constData() + y_samples.size(), min_s, before);
  const auto x_end = std::upper_bound(
      x_it, x_samples.constData() + x_samples.size(), max_s, after);
  const auto y_end = std::upper_bound(
      y_it, y_samples.constData() + y_samples.size(), max_s, after);

  PairedXySamples result;
  bool disconnected = false;
  double min_x = std::numeric_limits<double>::infinity();
  double max_x = -min_x;
  double min_y = min_x;
  double max_y = -min_y;
  const double qNan = std::numeric_limits<double>::quiet_NaN();

  while (x_it != x_end && y_it != y_end) {
    if (x_it->x() < y_it->x()) {
      ++x_it;
      disconnected = true;
      continue;
    }
    if (x_it->x() > y_it->x()) {
      ++y_it;
      disconnected = true;
      continue;
    }
    const auto xv = consumeSameTimeSample(x_it, x_end, disconnected);
    const auto yv = consumeSameTimeSample(y_it, y_end, disconnected);
    if (!xv || !yv) {
      disconnected = true;
      continue;
    }
    if (disconnected && !result.points.isEmpty()) {
      result.points.append({qNan, qNan});
    }
    disconnected = false;
    result.points.append({*xv, *yv});
    min_x = std::min(min_x, *xv);
    max_x = std::max(max_x, *xv);
    min_y = std::min(min_y, *yv);
    max_y = std::max(max_y, *yv);
  }
  if (std::isfinite(min_x)) {
    result.bounds = QRectF(QPointF(min_x, min_y), QPointF(max_x, max_y));
  }
  return result;
}

std::pair<int, int> visibleSampleRange(const QVector<QPointF>& points,
                                       double min_s, double max_s) {
  const auto begin =
      std::lower_bound(points.cbegin(), points.cend(), min_s,
                       [](const QPointF& p, double t) { return p.x() < t; });
  const auto end =
      std::upper_bound(begin, points.cend(), max_s,
                       [](double t, const QPointF& p) { return t < p.x(); });
  return {static_cast<int>(begin - points.cbegin()),
          static_cast<int>(end - points.cbegin())};
}

HistogramData computeHistogram(const QVector<QPointF>& points, int begin_idx,
                               int end_idx, double lower, double upper,
                               int bins) {
  HistogramData out;
  if (!(lower < upper) || bins < 1 || begin_idx >= end_idx) {
    return out;
  }
  QVector<int> counts(bins, 0);
  const double step = (upper - lower) / bins;
  for (int i = begin_idx; i < end_idx; ++i) {
    const double y = points[i].y();
    if (y >= lower && y <= upper) {
      const int idx = std::min(bins - 1, static_cast<int>((y - lower) / step));
      ++counts[idx];
    }
  }
  out.stepPolygon.reserve(2 * bins + 2);
  out.stepPolygon.append({lower, 0.0});
  for (int i = 0; i < bins; ++i) {
    const double c = static_cast<double>(counts[i]);
    out.maxCount = std::max(out.maxCount, c);
    out.stepPolygon.append({lower + i * step, c});
    out.stepPolygon.append({lower + (i + 1) * step, c});
  }
  out.stepPolygon.append({upper, 0.0});
  return out;
}

SpectrumData computeSpectrum(const QVector<QPointF>& points, int begin_idx,
                             int end_idx, int fft_count) {
  SpectrumData result;
  if (fft_count < 2 || (fft_count & (fft_count - 1)) != 0 ||
      end_idx - begin_idx < fft_count) {
    return result;
  }
  int first = end_idx;
  int length = 0;
  double step_s = 0.0;
  for (int p = end_idx; p > begin_idx && length < fft_count;) {
    --p;
    if (!std::isfinite(points[p].y())) {
      length = 0;
      continue;
    }
    if (length > 0) {
      const double delta_s = points[first].x() - points[p].x();
      if (delta_s <= 0.0) {
        length = 0;
      } else {
        if (length > 1 && std::abs(step_s - delta_s) > step_s * 0.001) {
          length = 1;
        }
        if (length == 1) {
          step_s = delta_s;
        }
      }
    }
    first = p;
    ++length;
  }
  if (length < fft_count) {
    return result;
  }

  const auto& tables = spectrumTables(fft_count);
  QVector<std::complex<double>> values(fft_count);
  for (int i = 0, index = 0; i < fft_count; ++i) {
    values[index] = points[first + i].y() * tables.hann[i];
    int bit = fft_count / 2;
    while (bit && (index & bit)) {
      index ^= bit;
      bit /= 2;
    }
    index ^= bit;
  }
  int twiddle_offset = 0;
  for (int width = 2; width <= fft_count; width *= 2) {
    for (int i = 0; i < width / 2; ++i) {
      const auto factor = tables.twiddles[twiddle_offset + i];
      for (int start = 0; start < fft_count; start += width) {
        const int a = start + i;
        const int b = a + width / 2;
        const auto other = values[b] * factor;
        values[b] = values[a] - other;
        values[a] += other;
      }
    }
    twiddle_offset += width / 2;
  }

  const double span_s = points[first + fft_count - 1].x() - points[first].x();
  if (!(span_s > 0.0)) {
    return result;
  }
  result.points.reserve(fft_count / 2 + 1);
  for (int i = 0; i <= fft_count / 2; ++i) {
    const double amp = std::abs(values[i]) *
                       (i == 0 || i == fft_count / 2 ? 2.0 : 4.0) / fft_count;
    const double freq = i * (fft_count - 1.0) / (fft_count * span_s);
    result.points.append({freq, amp});
    result.maxFreq = std::max(result.maxFreq, freq);
    result.maxAmp = std::max(result.maxAmp, amp);
  }
  result.valid = true;
  return result;
}

HistogramCache::Result HistogramCache::compute(
    const void* data_ptr, qsizetype size, double min_s, double max_s, int bins,
    bool auto_range, double manual_lower, double manual_upper,
    const QVector<QPointF>& points, int begin_idx, int end_idx) {
  constexpr int kMaxEntries = 8;
  for (int i = 0; i < entries_.size(); ++i) {
    const auto& e = entries_[i];
    if (e.dataPtr == data_ptr && e.size == size && e.minS == min_s &&
        e.maxS == max_s && e.bins == bins && e.autoRange == auto_range &&
        (auto_range ||
         (e.manualLower == manual_lower && e.manualUpper == manual_upper))) {
      if (i > 0) {
        entries_.move(i, 0);
      }
      Result hit = entries_.front().result;
      hit.cacheHit = true;
      return hit;
    }
  }

  Result res;
  double lo = manual_lower;
  double hi = manual_upper;
  if (auto_range) {
    double min_y = std::numeric_limits<double>::infinity();
    double max_y = -min_y;
    for (int i = begin_idx; i < end_idx; ++i) {
      const double y = points[i].y();
      if (std::isfinite(y)) {
        min_y = std::min(min_y, y);
        max_y = std::max(max_y, y);
      }
    }
    if (!std::isfinite(min_y)) {
      return res;
    }
    if (min_y == max_y) {
      const double pad = std::max(1e-6, std::abs(min_y) * 0.05);
      min_y -= pad;
      max_y += pad;
    }
    lo = min_y;
    hi = max_y;
  }
  if (!(lo < hi)) {
    return res;
  }
  res.lower = lo;
  res.upper = hi;
  res.data = computeHistogram(points, begin_idx, end_idx, lo, hi, bins);
  res.valid = !res.data.stepPolygon.isEmpty();

  entries_.prepend({data_ptr, size, min_s, max_s, bins, auto_range,
                    manual_lower, manual_upper, res});
  if (entries_.size() > kMaxEntries) {
    entries_.removeLast();
  }
  return res;
}

void HistogramCache::clear() { entries_.clear(); }

}  // namespace wave_math
