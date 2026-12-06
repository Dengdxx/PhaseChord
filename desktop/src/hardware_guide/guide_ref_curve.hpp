/** @file guide_ref_curve.hpp
 *  @brief 外环参考曲线计算、串联/单环边界预检、协议格式化与稳态谐波解调。
 */

#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QVector>
#include <optional>

namespace guide {

/** 参考曲线波形类型。 */
enum class RefCurveKind { Sine, Triangle, Chirp };

/** 参考曲线运行期可调及形态参数。 */
struct SpinRefCurveConfig {
  double posAmpTurns = 0.5;
  double velAmpRps = 3.0;
  double velBiasRps = 0.0;
  double freqHz = 0.5;
  double chirpStartHz = 0.2;
  double chirpEndHz = 3.0;
  bool feedforward = true;
  double rampSec = 0.4;
};

/** 单个采样时刻的解析参考状态（与固件 ReferenceCurveGenerator 对应）。 */
struct RefCurvePoint {
  std::optional<double> posTurns;
  double velRps = 0.0;
  double accRps2 = 0.0;
  double instHz = 0.0;
  bool inSteady = false;
};

/** 边界预检结果；ok=false 时给出阻塞字段、原因码及中文说明。 */
struct RefCurveValidation {
  bool ok = false;
  QString field;
  QString code;
  QString message;
  QString warning;
  QString commandText;
  double peakPos = 0.0;
  double peakVel = 0.0;
  double peakAcc = 0.0;
};

/** 稳态性能统计输入样点。 */
struct RefCurveSample {
  double t = 0.0;
  double val = 0.0;
  double ref = 0.0;
  bool limited = false;
};

/** 稳态跟随误差统计与正弦最小二乘谐波解调结果。 */
struct RefCurveMetrics {
  bool hasData = false;
  bool inSteady = false;
  int sampleCount = 0;
  double peakErr = 0.0;
  double rmsErr = 0.0;
  bool saturated = false;
  std::optional<double> ampRatioPct;
  std::optional<double> phaseLagDeg;
  std::optional<double> phaseLagMs;
  bool hasHarmonic = false;
};

/** 一键预置点定义。 */
struct RefCurvePreset {
  QString id;
  QString label;
  QString tooltip;
  SpinRefCurveConfig values;
};

/** 按参考曲线类型、目标模式与时刻 tSec 计算解析参考值（含 C² 汉宁软起振）。
 *  chirp 在超过 durationSec 后以 chirpEndHz
 * 连续相位保持，确保连续模式下无跳变。 */
RefCurvePoint evaluateRefCurve(RefCurveKind kind, bool isVelocity, double tSec,
                               double durationSec,
                               const SpinRefCurveConfig& cfg);

/** 生成与固件 1 kHz 参考发生器一致的串口命令文本。 */
QString formatRefCurveCommand(RefCurveKind kind, bool isVelocity,
                              double durationSec,
                              const SpinRefCurveConfig& cfg);

/** 生成运行期在线切换前馈开关的串口命令文本。 */
QString formatRefCurveFeedforwardCommand(bool enabled);

/** 按已知 RAM 参数预检参考曲线边界，返回峰值估算、阻断信息与加速度提醒。 */
RefCurveValidation validateRefCurve(RefCurveKind kind, bool isVelocity,
                                    const QJsonObject& appliedParams,
                                    bool cascade, double durationSec,
                                    const SpinRefCurveConfig& cfg);

/** 对采集样点统计 Peak / RMS 跟随误差；Sine 稳态段叠加 3×3 最小二乘基频解调。
 */
RefCurveMetrics computeRefCurveMetrics(const QVector<RefCurveSample>& samples,
                                       RefCurveKind kind, double freqHz,
                                       double rampSec);

/** 返回当前波形与位移/定速组合的快捷预设清单。 */
QList<RefCurvePreset> refCurvePresetsFor(RefCurveKind kind, bool isVelocity,
                                         const SpinRefCurveConfig& current);

}  // namespace guide
