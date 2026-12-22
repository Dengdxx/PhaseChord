/** @file parameter_identification.hpp
 *  @brief 锁轴死区电压、电流环电磁/机械参数与带载机械参数的辨识接口。
 */

#pragma once

#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <array>
#include <atomic>
#include <functional>

#include "communication/stream_wire.h"

namespace bench {
class Console;
}

namespace commissioning {

/** 锁轴小电流扫频拟合出的死区补偿结果。 */
struct DeadtimeFitResult {
  bool ok = false;
  double deadtime_comp_v = 0.0;
  double theoretical_max_v = 0.0;
  double r_eff_ohm = 0.0;
  double current_offset_a = 0.0;
  double r2 = 0.0;
  double rms_v = 0.0;
  int points = 0;
  QString error;

  /** 转为适合写入 result.json 与界面的摘要对象。 */
  QJsonObject toJson() const;
};

/** 遥测流采样点，字段语义与 StreamSample 对齐。
 *  单圈位置 position_turn 须在 [0, 1) 内，只有带载拟合读取位置。
 */
struct MechanicsSample {
  quint32 tick = 0;
  int state = 0;
  int fault = 0;
  int board_fault = 0;
  bool voltage_limited = false;
  bool current_limited = false;
  bool position_valid = false;
  qint32 position_whole = 0;
  float position_turn = 0.0F;
  double velocity = 0.0;
  double iq = 0.0;
  double vq = 0.0;
  double torque_ff = 0.0;  // 外部力矩前馈，N·m；遥测未附带时为 0。
};

/** 从串口推流帧提取辨识所需字段。 */
MechanicsSample toMechanicsSample(const StreamSample& s);

/** 由电流环脉冲与主动滑行辨识出的电磁/机械参数及保守速度环初值。 */
struct IdentifyResult {
  bool ok = false;
  double kt_nm_per_a = 0.0;
  double kt_r2 = 0.0;
  double kt_rms_v = 0.0;
  int kt_samples = 0;
  double friction_positive_nm = 0.0;
  double friction_negative_nm = 0.0;
  double viscous_nm_s_per_turn = 0.0;
  double inertia_kg_m2 = 0.0;
  double accel_spread_rad_s2 = 0.0;
  double torque_rms_nm = 0.0;
  int mech_windows = 0;
  double target_velocity_bw_hz = 0.0;
  double suggested_velocity_kp = 0.0;
  double suggested_velocity_ki = 0.0;
  double suggested_torque_limit_nm = 0.0;
  double suggested_velocity_limit_turns_s = 20.0;
  double suggested_friction_blend_turns_s = 0.1;
  QString error;

  /** 转为适合写入 result.json 与界面的摘要对象。 */
  QJsonObject toJson() const;
};

/** 带载往复运动拟合出的折算到电机轴的机械参数。 */
struct LoadFitResult {
  bool ok = false;
  double inertia_kg_m2 = 0.0;
  double viscous_nm_s_per_turn = 0.0;
  double friction_positive_nm = 0.0;
  double friction_negative_nm = 0.0;
  double torque_rms_nm = 0.0;
  int windows_positive = 0;
  int windows_negative = 0;
  QString error;

  /** 转为适合写入 result.json 与界面的摘要对象。 */
  QJsonObject toJson() const;
};

/** 由稳态平台点 (Vβ, Iβ) 以无噪声电压 Vβ 为自变量做 I-on-V 最小二乘拟合。
 *  同时包含正负 Vβ 平台点时启用双向共斜率拟合，自动消去电流零偏与静态电压
 *  不对称并在 current_offset_a 中回报估算零偏；仅含正电压点时保留单向兼容
 *  路径。theoretical_max_v <= 0 时不做上限钳位。数据不足、线性度过低、正反向
 *  电阻差异过大、拟合电阻偏离 expected_r_ohm 过大或拟合值 <= 2 mV 时返回
 *  ok=false 并填写 error（不钳位为 0 V）。
 */
DeadtimeFitResult fitDeadtimeFromPlateaus(
    const QList<QPair<double, double>>& v_i_points, double expected_r_ohm,
    double theoretical_max_v);

/** 按电流环与 PLL 带宽计算推荐的速度环目标带宽（Hz）。
 *  约束外环低于电流环带宽的 1/7 与 PLL 带宽的 1/10，结果钳位到 [10, 35] Hz
 *  并按 0.5 Hz 取整；两者均未配置（<= 0 或非有限）时返回默认值 25 Hz。
 */
double recommendedVelocityBandwidthHz(double current_bandwidth_hz,
                                      double pll_filter_hz);

/** 从电流环采样拟合 Kt、正反向库仑摩擦、转动惯量 J 及速度环初值。
 *  tick_hz 与 current_limit_a 须为正且有限；target_velocity_bw_hz <= 0
 *  或非有限时按 25 Hz 推导，否则钳位到 [3, 80] Hz。采样不足、加速度跨度不够或
 *  参数符号不符物理约束时返回 ok=false 并填写 error。
 */
IdentifyResult fitElectromechanical(const QList<MechanicsSample>& samples,
                                    double phase_resistance_ohm, double tick_hz,
                                    double current_limit_a,
                                    double target_velocity_bw_hz = 25.0);

/** 从位置模式正弦往复的遥测采样拟合带载 J、B 与正反向库仑摩擦。
 *  kt_nm_per_a 与 tick_hz 须为正且有限。采样至少覆盖两个激励频率：单一频率下，
 *  与转角成正比的外力矩会全部并入 J，残差也不会升高。恒定外力矩会并入摩擦。
 *  已由 torque_ff 平衡的外力矩按样本的 torque_ff 从电机力矩中扣除，因此遥测须
 *  附带该字段；前馈与实际外力矩的差仍按上述规则混入各参数。
 *  cogging_counts 与 cogging_scale_a 取板上启用的齿槽补偿表，补偿电流会从 iq
 *  中扣除；补偿未启用时 cogging_scale_a 传 0。
 *  有效窗口不足、激励不足、J 或摩擦符号不符物理约束、B 显著为负时返回
 *  ok=false 并填写 error。
 */
LoadFitResult fitLoadMechanics(const QList<MechanicsSample>& samples,
                               double kt_nm_per_a, double tick_hz,
                               const std::array<qint16, 256>& cogging_counts,
                               double cogging_scale_a);

/** 在锁轴条件下执行双向死区电压辨识（500 Hz 推流 + 12 档端点加权 ±6 档交错，
 *  临时置 deadtime_comp_v=0 防重复补偿）。调用方须独占串口并确认电机轴已锁定。
 *  需要支持有符号 open_loop 电压的固件。apply_to_ram 为 true 时拟合成功后
 *  写入 deadtime_comp_v 并读回校验；失败或取消时尽力恢复原值并关桥。
 */
DeadtimeFitResult runDeadtimeIdentification(
    bench::Console& port, const QJsonObject& params,
    const std::atomic_bool& cancel, bool apply_to_ram = true,
    const std::function<void(const QJsonObject&)>& progress = {});

/** 走电流环（start current）执行 ±Iq 脉冲拉速 + Iq=0 主动滑行自动辨识。
 *  不依赖 Kt > 0 或速度环增益。执行前临时关闭 cogging_enabled 防重复补偿，
 *  退出前无论成功或失败均停机并尽力恢复原 cogging_enabled。
 *  apply_to_ram 为 true 时写入辨识结果；apply_loop_init 为 true 时同步写入
 *  按 target_velocity_bw_hz 推导的速度环初值（<= 0 时按电流环/PLL
 * 带宽自动推荐） 与缺失的外环保护默认值以解锁高阶精修和齿槽标定。
 */
IdentifyResult runElectromechanicalIdentification(
    bench::Console& port, const QJsonObject& params, double tick_hz,
    bool apply_loop_init, const std::atomic_bool& cancel,
    bool apply_to_ram = true,
    const std::function<void(const QJsonObject&)>& progress = {},
    double target_velocity_bw_hz = 0.0);

}  // namespace commissioning
