/** @file servo.hpp
 *  @brief 实现位置 PID、串联外环、纯阻抗外环和 dq 电流 PI 内环。
 *
 *  调用方提供采样、换相角和控制周期，并负责提交占空比或关桥。
 *  算法来源见 docs/servo-source.md。
 */

#pragma once

#include <cmath>
#include <cstdint>

#ifndef PHASECHORD_CACHE_MODULATION
#define PHASECHORD_CACHE_MODULATION 1
#endif

namespace phasechord {

// kDisabled 不产生输出；kCurrent 跟踪
// command_iq_a；位置和阻抗模式跟踪各自外环保持的 Iq。
enum class ServoMode { kDisabled, kCurrent, kPosition, kImpedance };

struct ServoCurrentGains {
  float kp_v_per_a = 0.0f;
  float ki_v_per_a_s = 0.0f;

  // 按一阶 RL 对象整定：Kp = L × 2πf，Ki = R × 2πf。
  // 调用方须提供有效相电阻（Ω）、相电感（H）和带宽（Hz）；本函数不校验输入。
  static ServoCurrentGains FromBandwidthHz(float phase_resistance_ohm,
                                           float phase_inductance_h,
                                           float bandwidth_hz);
};

struct ServoConfig {
  ServoCurrentGains d_gains{};
  ServoCurrentGains q_gains{};
  float max_current_a = 0.0f;  // Iq 限幅基准，A（dq 幅值，与相电流峰值同尺度）。
  float min_duty = 0.0f;  // 须在 [0, 0.5) 内；按实测采样窗口确定，调制区间为 [min_duty, 1 - min_duty]。
  float torque_constant_nm_per_a =
      0.0f;  // 以 dq 电流幅值为准的 N·m/A；位置和阻抗模式要求为正。
  float max_torque_nm = 0.0f;  // 外环力矩上限，N·m。
  float position_kp = 0.0f;  // N·m / turn
  float position_ki = 0.0f;  // N·m / (turn · s)
  float position_kd = 0.0f;  // N·m / (turn / s)
  float position_integral_limit_nm = 0.0f;  // 位置环积分项绝对值上限，N·m。
  float deadtime_comp_v = 0.0f;  // 每相死区补偿的电压幅值上限，V；0 关闭。
  float deadtime_blend_a = 0.1f;  // 补偿达到半幅时的相电流绝对值，A；必须为正。
  float phase_resistance_ohm = 0.0f;  // 相电阻，Ω。
  float phase_inductance_h = 0.0f;  // 相电感，H。
  float back_emf_v_per_rad_s = 0.0f;  // 相电压峰值 / 电角速度，V/(rad/s)。
  bool enable_resistance_feedforward = false;  // 启用 R × Iq_target 压降前馈。
  bool enable_inductance_feedforward = false;  // 启用电感交叉耦合前馈。
  bool enable_back_emf_feedforward = false;  // 启用反电势前馈，系数取 back_emf_v_per_rad_s。
  float inertia_kg_m2 = 0.0f;  // 折算到电机轴的惯量，kg·m²。
  float friction_positive_nm = 0.0f;  // 正转方向摩擦前馈幅值，N·m。
  float friction_negative_nm = 0.0f;  // 反转方向摩擦前馈幅值，N·m。
  float friction_blend_turns_s =
      0.01f;  // 代数平滑过渡特征速度（约达 70.7% 幅值），turn/s；须为正。
  float viscous_nm_s_per_turn = 0.0f;  // 粘性阻尼前馈系数，N·m·s/turn。
  bool use_cascade = false;          // true 时位置 P 的速度目标送入速度 PI。
  float cascade_position_kp = 0.0f;  // 位置比例增益，1/s。
  float velocity_kp = 0.0f;          // 速度比例增益，N·m / (turn / s)。
  float velocity_ki = 0.0f;          // 速度积分增益，N·m / turn。
  // 速度积分限幅，N·m；0 沿用 max_torque_nm，正值时与其取小。
  float velocity_integral_limit_nm = 0.0f;
};

// 电角度的正弦/余弦，角度以 rad 计。
struct ServoSinCos {
  float sin_theta;
  float cos_theta;
};

// 计算弧度角的 {sin, cos}，供宿主测试及不使用 CORDIC 的调用方使用。
ServoSinCos SoftwareSinCos(float radians);
// 接收 [0, 2π) 的电角度（rad），返回 {sin, cos}；目标板使用 CORDIC 实现。
using SinCosFunction = ServoSinCos (*)(float radians);

struct ServoCurrentInput {
  // 从同一时刻采得的 A/B 相电流重构 C 相：Ic = -Ia - Ib。
  float phase_a_a;
  float phase_b_a;
  ServoSinCos sample_angle;  // ADC 采样时刻的电角度正弦和余弦，用于 Park 变换。
  ServoSinCos pwm_angle;  // PWM 生效区间中点的电角度正余弦，用于逆 Park。
  float bus_voltage_v;  // 母线电压，V；必须 >0 且有限。
  float command_iq_a;   // 电流模式的目标 Iq，A；位置和阻抗模式忽略。
  float cogging_iq_a;   // 齿槽补偿电流，A；在统一限幅点之前加入，阻抗模式忽略。
  float electrical_velocity_rad_s = 0.0f;  // 有符号电角速度，rad/s；仅电感/反电势前馈启用时必需。
  // 叠加到 q 轴电压前馈的注入电压，V；必须有限。
  // 与前馈一样经过电压圆限幅和积分回算，并计入输出的 vq_v。
  float injection_q_v = 0.0f;
  // 叠加到 d 轴电压前馈的注入电压，V；必须有限。
  float injection_d_v = 0.0f;
};

struct ServoPositionInput {
  float position_error_turns;  // 电机轴实测减目标，turn。
  float measured_velocity_turns_s;  // 电机轴实测速度，turn/s。
  float desired_velocity_turns_s;  // 轨迹给定速度，turn/s；也决定摩擦前馈方向。
  float feedforward_torque_nm;  // 外部力矩前馈，N·m。
  float desired_acceleration_turns_s2 = 0.0f;  // 轨迹给定加速度，turn/s²；用于惯量前馈。
  // 串联外环置 false 时执行定速，直接跟踪轨迹给定速度。
  bool track_position = true;
  // 串联位置跟踪时须为有限正值，限制叠加位置修正后的速度目标，turn/s。
  float velocity_limit_turns_s = 0.0f;
  // 参考曲线试验前馈比例因子，有效范围 [0, 1]：0 关闭速度/摩擦/惯量前馈，
  // 1 全幅启用，中间值用于在线平滑切换；定速模式始终保留期望速度给定。
  float feedforward_scale = 1.0f;
};

/** 电机轴 SI 阻抗输入；误差采用实测减目标，不使用位置积分或机械补偿。 */
struct ServoImpedanceInput {
  float position_error_rad;
  float measured_velocity_rad_s;
  float desired_velocity_rad_s;
  float stiffness_nm_per_rad;
  float damping_nm_s_per_rad;
  float feedforward_torque_nm;
};

struct ServoCurrentOutput {
  float id_a = 0.0f;  // 采样角下的实测 dq 电流，A。
  float iq_a = 0.0f;
  float iq_target_a = 0.0f;  // 齿槽补偿后、限幅后的 Iq 目标，A。
  float vd_v = 0.0f;  // 实际送入逆 Park 的 dq 电压，V。
  float vq_v = 0.0f;
  float duty_a = 0.5f;  // 已注入共模偏置并限制在 [min_duty, 1 - min_duty]。
  float duty_b = 0.5f;
  float duty_c = 0.5f;
  bool current_limited = false;  // 补偿后的 Iq 目标因电流限值被削顶。
  bool voltage_limited = false;  // 电压圆限幅或最终占空比削顶。
  bool valid = false;  // false 表示本拍输出不可用，调用方应丢弃输出并停桥。
};

/** 供无锁外环计算使用的伺服可变状态快照。 */
struct ServoOuterSnapshot {
  ServoMode mode = ServoMode::kDisabled;
  float outer_integral_nm = 0.0f;
  float cogging_iq_a = 0.0f;
  float min_iq_a = 0.0f;
  float max_iq_a = 0.0f;
  std::uint8_t iq_voltage_limit = 0;
};

/** 外环纯计算输出，需在串行上下文中通过 CommitOuterResult 写回。 */
struct ServoOuterResult {
  float outer_integral_nm = 0.0f;
  float position_iq_a = 0.0f;
  float outer_velocity_target_turns_s = 0.0f;
  bool update_velocity_target = false;
  bool valid = false;
  bool reset_required = false;
};

class Servo {
 public:
  // 默认周期分别对应 20 kHz 快环和 1 kHz 外环，实际间隔由 dt_s 传入。
  static constexpr float kCurrentPeriodS = 1.0f / 20000.0f;
  static constexpr float kPositionPeriodS = 1.0f / 1000.0f;

  // 配置在构造时校验一次；不合法时对象仍可构造，但后续各步只返回无效输出。
  explicit Servo(const ServoConfig& config);

  // 切换模式会清空积分、外环保持目标和齿槽缓存；相同模式不清状态。
  void SetMode(ServoMode mode);
  // 清空积分、外环参考、齿槽缓存和限压状态，保留模式及 Iq 限值。
  void Reset();

  // 将预构造的伺服实例调整为齿槽校准所需的限流和纯反馈外环配置：
  // 启用专用电流限幅并清零摩擦/惯量前馈；仅当配置有效且 max_current_a
  // 为有限正值时生效。
  void ConfigureForCoggingCalibration(float max_current_a) {
    if (!config_valid_ || !(max_current_a > 0.0f) ||
        !std::isfinite(max_current_a)) {
      return;
    }
    config_.max_current_a = max_current_a;
    config_.friction_positive_nm = 0.0f;
    config_.friction_negative_nm = 0.0f;
    config_.viscous_nm_s_per_turn = 0.0f;
    config_.inertia_kg_m2 = 0.0f;
    min_iq_a_ = -max_current_a;
    max_iq_a_ = max_current_a;
  }

  // 设置齿槽补偿后的 Iq 限值。传入有限的 min_a 和 max_a，单位 A。
  // 下限夹到 [-max_current_a, 0]，上限夹到 [0, max_current_a]；配置无效时忽略。
  void SetCurrentLimits(float min_a, float max_a);

  // 恢复本对象配置对应的对称 Iq 限值，避免在轴锁内整块拷贝伺服模板。
  void RestoreCurrentLimits() {
    if (!config_valid_) {
      min_iq_a_ = 0.0f;
      max_iq_a_ = 0.0f;
      return;
    }
    min_iq_a_ = -config_.max_current_a;
    max_iq_a_ = config_.max_current_a;
  }

  // 抓取外环纯计算所需的伺服可变状态快照；调用方须与快环串行化访问。
  ServoOuterSnapshot CaptureOuterSnapshot() const {
    return {mode_,
            outer_integral_nm_,
            cogging_iq_a_,
            min_iq_a_,
            max_iq_a_,
            static_cast<std::uint8_t>(iq_voltage_limit_)};
  }

  // 无副作用计算位置外环输出；仅读取不可变配置与传入快照。
  // 调用前提与 StepOuter 相同；输入非法时返回 valid=false、reset_required=true。
  ServoOuterResult ComputeOuter(const ServoPositionInput& input,
                                const ServoOuterSnapshot& snapshot,
                                float dt_s = kPositionPeriodS) const;

  // 无副作用计算纯阻抗外环输出；仅读取不可变配置与传入快照。
  // 调用前提与 StepImpedance 相同；输入非法时返回 valid=false、reset_required=true。
  ServoOuterResult ComputeImpedance(const ServoImpedanceInput& input,
                                    const ServoOuterSnapshot& snapshot) const;

  // 将 ComputeOuter / ComputeImpedance 结果写回伺服；失败时按 reset_required 清空状态。
  bool CommitOuterResult(const ServoOuterResult& result);

  // 更新外环参考与 Iq 保持目标。生效拍由轴调度决定，平均 1 kHz 调用。
  // dt_s 须在 (0, 0.1]。串联定速忽略位置误差和速度限值；串联位置跟踪
  // 要求速度限值为有限正值；单外环忽略速度限值。参与运算的字段须为有限值。
  // 配置无效、模式不符或 Kt 不为正时返回 false 并保留状态；输入非法时
  // 清空控制器状态并返回 false。失败后调用方须停止驱动。
  bool StepOuter(const ServoPositionInput& input,
                 float dt_s = kPositionPeriodS);

  // 返回最近一次成功更新的速度参考，串联时为进入速度 PI 的目标，单位 turn/s。
  // Reset 后返回零。
  float outer_velocity_target_turns_s() const {
    return outer_velocity_target_turns_s_;
  }

  // 返回最近一次外环更新计算出的反馈 Iq 指令（不含齿槽前馈），单位 A。
  // Reset 后返回零。
  float outer_iq_a() const { return position_iq_a_; }

  /** 更新纯阻抗律的 Iq 保持目标；调用方按外环节拍提供同一份 SI 输入。
   *  模式不符、配置无效或 Kt 非正时返回 false；非有限输入或负增益会清状态并返回
   * false。
   *  不叠加位置积分、轨迹、惯量、摩擦或齿槽补偿，力矩与方向性电流限幅仍生效。
   */
  bool StepImpedance(const ServoImpedanceInput& input);

  // 计算本拍占空比。按实际 PWM
  // 周期调用，传入同拍相电流、两个时刻的换相角和实际间隔（s）。
  // 调用方须保证所有输入字段均为有限值、bus_voltage_v > 0 且 dt_s > 0；
  // 轴层通过配置字段范围校验、命令入口校验和固定的 20/30/40 kHz 时基保证
  // 这些条件，本函数不再逐拍复查，违反时输出无意义。
  // 禁用、配置无效或位置/阻抗模式 Kt 不为正时返回无效输出，不改状态；
  // 扣除死区与占空比余量后无可用电压时，返回无效输出并清空控制器状态。
  ServoCurrentOutput StepCurrent(const ServoCurrentInput& input,
                                 float dt_s = kCurrentPeriodS);

 private:
  enum class IqVoltageLimit { kNone, kIncrease, kDecrease };

  ServoConfig config_;
  bool config_valid_;
  ServoMode mode_ = ServoMode::kDisabled;
  float d_integral_v_ = 0.0f;  // 电流环积分项，V。
  float q_integral_v_ = 0.0f;
  float outer_integral_nm_ = 0.0f;  // 位置 PID 或速度 PI 的积分力矩，N·m。
  float position_iq_a_ = 0.0f;      // 位置或阻抗外环保持的 Iq 指令，A。
  float outer_velocity_target_turns_s_ = 0.0f;
  float cogging_iq_a_ = 0.0f;  // 上一电流拍的齿槽电流，A；外环据此预留电流余量。
  IqVoltageLimit iq_voltage_limit_ =
      IqVoltageLimit::kNone;  // 上一拍受限的 Iq 调节方向。
  float min_iq_a_;  // 含齿槽补偿的 Iq 限幅，A。
  float max_iq_a_;
  // 构造时预计算的倒数，减少 1 kHz 外环和阻抗律中的浮点除法。
  float inv_kt_;
  float inv_friction_blend_;
#if PHASECHORD_CACHE_MODULATION
  // 配置随对象固定；母线输入变化时重算，不依赖积分或模式状态。
  float modulation_bus_v_ = 0.0f;
  float modulation_inv_bus_v_ = 0.0f;
  float modulation_max_v_ = 0.0f;
  float modulation_max_v_sq_ = 0.0f;
#endif
};

}  // namespace phasechord
