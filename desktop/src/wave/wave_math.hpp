/** @file wave_math.hpp
 *  @brief 波形抽取、X-Y 配对、直方图与频谱 FFT 等纯数值计算接口。
 */

#pragma once

#include <QList>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector>
#include <limits>
#include <optional>
#include <utility>

#include "wave_series.hpp"

namespace wave_math {

/** 判断坐标轴区间 [minimum, maximum] 是否有效。 */
bool validAxisRange(double minimum, double maximum);

/** 坐标轴刻度标签描述。 */
struct AxisTick {
  double value = 0.0;
  double ratio = 0.0;  // 0.0..1.0（从 min 到 max）
  QString label;
};

/** 格式化坐标轴或读数标签；decimals < 0 使用通用精度，否则按固定小数位格式。 */
QString formatAxisValue(double value, double display_scale = 1.0,
                        int decimals = -1);

/** 生成坐标轴主刻度与归一化位置（0..1）。 */
QVector<AxisTick> computeNiceTicks(double minimum, double maximum,
                                   int max_major = 5,
                                   double display_scale = 1.0,
                                   int decimals = -1);

/** 在递增时间序列 QVector<QPointF> 中查找最接近 target_x
 * 的有限值样点索引；无有效点返回 -1。 */
int nearestFiniteSample(const QVector<QPointF>& samples, double target_x,
                        double min_x = -std::numeric_limits<double>::infinity(),
                        double max_x = std::numeric_limits<double>::infinity());

/** 在增量分块实时视图 WaveLiveSeries 中查找最接近 target_x 的有限值样点索引。
 */
int nearestFiniteLiveSample(
    const WaveLiveSeries& series, double target_x,
    double min_x = -std::numeric_limits<double>::infinity(),
    double max_x = std::numeric_limits<double>::infinity());

/** 读取实时或基线通道在闭区间 [min_s, max_s] 内的最后一个有限样点 Y 值。 */
std::optional<double> latestLiveValueInRange(const WavePlotChannel& channel,
                                             double min_s, double max_s);

/** 将一段时域样点投影到像素坐标（0..width,
 * 0..height），执行列极值抽取并分离孤立单点。
 *  @param discrete 为 true 时按阶梯保持转换连续段（前值水平延伸至下一点时刻）。
 */
struct DecimatedCurve {
  QVector<QVector<QPointF>> segments;  // 每段均为像素空间连续折线
  QVector<QPointF> isolatedDots;       // 长度为 1 的孤立有效点（像素坐标）
};

DecimatedCurve decimateTimeSeries(const QVector<QPointF>& samples,
                                  const WaveLiveSeries* live_series,
                                  double x_min, double x_max, double y_min,
                                  double y_max, double width_px,
                                  double height_px, bool discrete);

/** X-Y 通道按精确时间戳配对输出。 */
struct PairedXySamples {
  QVector<QPointF> points;
  QRectF bounds{1, 1, -2, -2};
};

/** 按相同采样时刻（非递减）在闭区间 [min_s, max_s] 配对 X 与
 * Y；缺测或不匹配时刻插入 NaN 断开。 */
PairedXySamples pairXySamples(const QVector<QPointF>& x_samples,
                              const QVector<QPointF>& y_samples, double min_s,
                              double max_s);

/** 将闭区间 [min_s, max_s] 内的一条分析通道展开为有限值段与总包围盒。 */
std::pair<int, int> visibleSampleRange(const QVector<QPointF>& points,
                                       double min_s, double max_s);

/** 统计指定数值区间与分箱数下的直方图折线点及最大计数。 */
struct HistogramData {
  QVector<QPointF> stepPolygon;
  double maxCount = 0.0;
};

HistogramData computeHistogram(const QVector<QPointF>& points, int begin_idx,
                               int end_idx, double lower, double upper,
                               int bins);

/** 对可见时间窗末尾最近一段连续等间隔样点执行 Hann 窗基 2 单边幅度 FFT。 */
struct SpectrumData {
  QVector<QPointF> points;
  double maxFreq = 0.0;
  double maxAmp = 0.0;
  bool valid = false;
};

SpectrumData computeSpectrum(const QVector<QPointF>& points, int begin_idx,
                             int end_idx, int fft_count);

/** 带 LRU 淘汰的自动直方图范围及结果缓存（容量 8）。 */
class HistogramCache {
 public:
  struct Result {
    double lower = 0.0;
    double upper = 0.0;
    HistogramData data;
    bool valid = false;
    bool cacheHit = false;
  };

  Result compute(const void* data_ptr, qsizetype size, double min_s,
                 double max_s, int bins, bool auto_range, double manual_lower,
                 double manual_upper, const QVector<QPointF>& points,
                 int begin_idx, int end_idx);
  void clear();

 private:
  struct Entry {
    const void* dataPtr = nullptr;
    qsizetype size = 0;
    double minS = 0.0;
    double maxS = 0.0;
    int bins = 0;
    bool autoRange = true;
    double manualLower = 0.0;
    double manualUpper = 0.0;
    Result result;
  };

  QList<Entry> entries_;
};

}  // namespace wave_math
