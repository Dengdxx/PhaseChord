/** @file calibration.hpp
 *  @brief 定义电机标定状态机、采样输入与标定结果。
 */

#pragma once

#include <array>
#include <cstdint>

#include "position_estimator.hpp"
#include "servo.hpp"

namespace phasechord {

// 齿槽表按单圈 256 个等距节点组织，与编码器校正表同尺寸，首末节点跨零相邻。
constexpr std::uint16_t kCoggingTableSize = 256;
using CoggingTable = std::array<std::int16_t, kCoggingTableSize>;

// 标定类型。kNone 只是默认值，不能启动。
enum class CalibrationKind {
  kNone,
  kResistance,
  kInductance,
  kCommutation,
  kEncoderCorrection,
  kEncoderRefine,
  kCogging
};
// kRunning 期间调用方每拍驱动 Step；kComplete 时结果可读；本轮标定失败时进入 kFailed。
enum class CalibrationState { kIdle, kRunning, kComplete, kFailed };
// 标定失败原因：
// kSettings 配置不满足启动条件；kCancelled 外部取消；kTimeout 超过总时限；
// kInvalidSample 本阶段需要的样本无效；kOvercurrent αβ 电流矢量越限；
// kMotion 锁轴位移越限、扫转跟随异常或校正表不单调；kInsufficientResponse
// 电气响应不足或拟合无效。
enum class CalibrationFailure {
  kNone, kSettings, kCancelled, kTimeout, kInvalidSample, kOvercurrent, kMotion, kInsufficientResponse,
};
// 本拍要执行的驱动方式。kOff 关闭桥臂，kVoltage 在 αβ 施加电压，kPosition 由轴状态机保持位置目标。
enum class CalibrationDrive { kOff, kVoltage, kPosition };

// 标定参数。调用方须按母线电压、功率级和电机限制选择激励与保护阈值。
// SettingsBlocker 只检查当前标定类型所需参数的数值和组合约束。
struct CalibrationSettings {
  float voltage_v = 0.0f;  // αβ 电压幅值上限；L 和固定电压 R 用半幅与全幅，扫转用全幅。
  // kEncoderCorrection 第二趟低刚度扫转电压，V；零表示单趟，非零须 <
  // voltage_v。
  float sweep_low_voltage_v = 0.0f;
  float max_current_a = 0.0f;  // αβ 电流矢量的幅值上限；超限时标定失败。逐相保护由调用方负责。
  float min_current_a = 0.0f;  // R 两档均值之差或 L 测量期间的最小电流摆幅。
  float phase_resistance_ohm = 0.0f;  // L 拟合须使用已知且有效的相电阻。
  float resistance_max_beta_ratio = 0.0f;  // R 两档最终平台的 |mean Iβ| / |mean Iα| 上限；零关闭检查。
  float resistance_target_a = 0.0f;  // R 高档目标电流，须在 (2 × min_current_a, max_current_a) 内；零用固定电压。
  float timeout_s = 0.0f;  // 整个标定的总时限，含稳定等待、搜寻和关输出后的表项处理。
  float settle_s = 0.0f;  // R/L 电流建立、扫转换向及齿槽逐点保持的等待时长。
  float average_s = 0.0f;  // R/齿槽单点的均值窗口，或 L 的总测量时长（至少两个半周期）。
  float pulse_s = 0.0f;  // L 激励的半周期；测量期间采样间隔不得超过它。
  float sweep_electrical_turns_s = 0.0f;  // 扫转的电气转速，电气圈/s；除以极对数得到机械转速。
  std::uint16_t pole_pairs = 0;  // 机械角到电角度的换算系数；扫转要求非零。
  float cogging_speed_turns_s = 0.0f;  // 齿槽精调终速，turn/s。
  float cogging_start_speed_turns_s =
      0.0f;  // 齿槽粗调初速，须 >= cogging_speed_turns_s，turn/s。
  float cogging_current_limit_a =
      0.0f;  // 齿槽工作表与标定伺服电流限幅，A；须 <= max_current_a。
  float cogging_ramp_s = 0.5f;    // 齿槽斜坡起转时长，s。
  float cogging_coarse_s = 6.0f;  // 齿槽粗调降速扫转时长，s。
  float cogging_fine_s = 12.0f;   // 齿槽精调恒速扫转时长，s。
  float cogging_min_turns =
      1.0f;  // 单向粗精调合计要求的最少有效转动圈数，turns。
  // 编码器非参数 256 点自由滑行精修参数（kEncoderRefine 使用）。
  float pll_filter_hz = 0.0f;         // 兼容既有就绪检查，Hz。
  float refine_speed_turns_s = 0.0f;  // 滑行起跳机械目标速度，turn/s。
  float refine_ramp_s = 0.35f;        // 单次起转斜坡时长，s。
  float refine_hold_s = 0.25f;        // 起跳前恒速保持时长，s。
  float refine_max_coast_s = 3.0f;    // 单次滑行最长采集时长，s。
  std::int8_t refine_direction = 1;   // 编码器方向，只取 +1 或 -1。
  std::uint8_t refine_repeats = 4;    // 正/反方向各自的滑行重复次数，至少 2。
  // R/L 滑动均值窗口，取约 1 ms 内的 PWM 采样数。
  unsigned electrical_motion_window_samples = 20;
};

// 快环样本。标定运行期间每拍都须提供有效相电流、原始编码器计数和位置估计，关输出期间也一样。
struct CalibrationInput {
  float dt_s = 0.0f;  // 与上次电流采样的时间间隔，须有限且为正。
  float phase_a_a = 0.0f;
  float phase_b_a = 0.0f;
  // 两次电流采样之间的平均 α 轴电压；跨 PWM 生效点时按时长加权。R/L 测量阶段必须有效。
  float applied_alpha_v = 0.0f;
  bool applied_voltage_valid = false;
  std::uint16_t encoder_raw = 0;  // 原始计数，范围 [0, PositionEstimatorConfig::counts_per_turn)。
  PositionEstimate position{};
  // 按本拍电流采样时刻的电角度换算的实测 Iq；齿槽标定从开始到关桥处理表项前须为有限值。
  float iq_a = 0.0f;
  bool current_valid = false;
  bool encoder_valid = false;
};

// 本拍动作。kVoltage 使用 alpha_v/beta_v；kPosition 使用拆分后的多圈位置、
// 速度参考及齿槽学习中的实时前馈，避免大圈数下浮点丢失单圈小数。
struct CalibrationAction {
  CalibrationDrive drive = CalibrationDrive::kOff;
  float alpha_v = 0.0f;  // αβ 电压，V。
  float beta_v = 0.0f;
  std::int64_t position_whole_turns = 0;  // 估算器多圈坐标的整数圈。
  float position_fractional_turns = 0.0f;  // 单圈内位置，[0, 1)。
  float velocity_turns_s = 0.0f;           // 齿槽扫转的目标机械速度，turn/s。
  float cogging_iq_a = 0.0f;  // 齿槽学习阶段注入的实时前馈电流，A。
};

// 单项标定的结果；只读取本次标定类型对应的字段。
struct CalibrationResult {
  float phase_resistance_ohm = 0.0f;
  float phase_inductance_h = 0.0f;
  std::int8_t direction = 0;  // 原始计数增大方向相对机械正方向，±1。
  float electrical_offset_rad = 0.0f;  // 加到定向后电角度的换相偏置，范围 [-π, π)。
  std::array<std::int16_t, PositionEstimatorConfig::correction_size>
      encoder_table{};
  float encoder_scale_turns = 0.0f;  // 表项 32767 对应的机械角修正量，turns。
  CoggingTable cogging_table{};
  float cogging_scale_a = 0.0f;  // 表项 32767 对应的 Iq 补偿电流，A。
};

// 一个完整测量平台的时间加权均值；valid 表示该档完成过采样。
struct ResistancePoint {
  float mean_alpha_a = 0.0f;
  float mean_beta_a = 0.0f;
  float mean_alpha_v = 0.0f;
  bool valid = false;
};

// 低/高档最近一次完整平台。仅 R 标定写入；其他标定与取消不清除，新 R 标定开始时清零。
struct ResistanceDiagnostics {
  ResistancePoint low;
  ResistancePoint high;
};

// R/L 从基准采样到退出的运动诊断，包含触发位移门限的样本。
struct alignas(4) CalibrationMotionDiagnostics {
  std::uint32_t samples = 0;
  std::uint16_t first_raw = 0;
  std::uint16_t last_raw = 0;
  // 相对首拍的展开编码器计数，正向沿原始计数增大方向。
  std::int32_t delta_counts = 0;
  std::int32_t min_delta_counts = 0;
  std::int32_t max_delta_counts = 0;
  float last_velocity_turns_s = 0.0f;
  float peak_abs_velocity_turns_s = 0.0f;
  std::uint32_t position_span_counts = 0;  // 滤波后角位置的峰峰范围，向下取整。
  // 达到位移门限即中止，零表示本轮不是 R/L。
  std::uint32_t position_limit_counts = 0;
};
static_assert(sizeof(CalibrationMotionDiagnostics) % 4 == 0);

// 按预先换算的 A/表项码值系数插值；调用方须保证校正后的位置已归一到 [0, 1)。
#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
inline float CoggingCurrentFromCounts(const std::int16_t* table,
                                      float amps_per_count,
                                      float normalized_turns) {
  // 节点位于 i/256，索引截断得到左节点，末节点与首节点跨零相邻。
  const float index = normalized_turns * kCoggingTableSize;
  const auto left = static_cast<unsigned int>(index);
  const auto right = (left + 1) % kCoggingTableSize;
  const float fraction = index - static_cast<float>(left);
  return amps_per_count *
         (table[left] * (1.0f - fraction) + table[right] * fraction);
}

#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
inline float CoggingCurrentFromCounts(const CoggingTable& table,
                                      float amps_per_count,
                                      float normalized_turns) {
  return CoggingCurrentFromCounts(table.data(), amps_per_count,
                                  normalized_turns);
}

// 按校正后的单圈位置插值齿槽表，返回 Iq 补偿电流（A）。
// 调用方须传入与标定同坐标系且已归一到 [0, 1) 的位置。表项 32767 对应
// scale_a，比例为零时返回 0。
float CoggingCurrent(const CoggingTable& table, float scale_a, float fractional_turns);

// 由快环推进的标定状态机。标定用的激励、采样和结果复核方法见 docs/calibration.md。
class Calibration {
 public:
  // 检查标定参数。通过时返回 nullptr，失败时返回静态原因字符串。
  static const char* SettingsBlocker(CalibrationKind kind, const CalibrationSettings& settings);
  // 启动标定并保存参数，首个驱动动作由 Step 返回。
  // 调用方先确认功率级可安全使能并检查母线余量。R/L 须锁轴，编码器扫转须
  // 允许轴低负载自由旋转，齿槽标定与编码器高阶精修须已验证换相和闭环且停用齿槽前馈。
  // 运行中拒绝重启并保留原状态，配置无效时进入 kFailed/kSettings。
  // kEncoderRefine 可传入当前启用的 256 项编码器表作基准，调用方须确保指针在
  // 整轮精修结束（含 kRefineApply）或失败/取消前保持有效。
  // 两种情况均返回 false。
  bool Start(CalibrationKind kind, const CalibrationSettings& settings,
             const std::int16_t* initial_encoder_table = nullptr,
             float initial_encoder_scale_turns = 0.0f,
             bool settings_validated = false);
  // 推进标定并返回本拍动作。运行中须每拍调用，包括上一拍要求关桥时；调用方须执行返回的动作。
  // sincos 须为有效函数；目标板扫转复用
  // CORDIC，非有限返回值使本轮失败并请求关桥。
  // 编码器扫转采集时，相邻原始角度的位移须小于 1/256 机械圈，否则以 kMotion
  // 失败。 超时、过流、样本无效或测量失败时进入 kFailed 并返回
  // kOff，正常完成或空闲时也返回 kOff。
  CalibrationAction Step(const CalibrationInput& input,
                         SinCosFunction sincos = SoftwareSinCos);
  // 在齿槽标定外环节拍（约 1 kHz，PWM 提交之后）更新空间迭代学习表。
  // 按相邻外环节拍的真实正向位移加权，并在堵转、反转或超调倍速区间冻结更新；
  // 非粗调/精调阶段、或输入非有限/步长非正时直接忽略。
  void StepCoggingLearning(float fractional_turns,
                           float measured_velocity_turns_s, float outer_iq_a,
                           float dt_s);
  // 取消正在运行的标定，置 kFailed/kCancelled。调用方负责关桥；其他状态不变。
  void Cancel();
  CalibrationState state() const { return state_; }
  CalibrationFailure failure() const { return failure_; }
  CalibrationKind kind() const { return kind_; }
  // 返回阶段进度，完成时为 1。搜寻电阻平台时可能回退，失败时不保证落在 [0, 1]，仅供显示。
  float progress() const;
  // 返回本轮完成的结果，其他状态返回 nullptr。对象持有结果，须在重新启动前复制以便保留。
  const CalibrationResult* result() const { return state_ == CalibrationState::kComplete ? &result_ : nullptr; }
  // 返回对象内部的诊断窗口，失败后仍可取得最后完成的平台。需要保留快照时须复制。
  const ResistanceDiagnostics& resistance_diagnostics() const { return resistance_diagnostics_; }
  // 返回本轮 R/L 的运动摘要。完成或失败后保留，成功启动下一轮时清空。
  const CalibrationMotionDiagnostics& motion_diagnostics() const {
    return motion_diagnostics_;
  }

 private:
  // 共用阶段。编码器和齿槽扫描结束后，关输出，经谐波滤波（编码器）、合并、
  // 归约与量化分拍生成结果表。
  enum class Stage {
    kBegin,
    kClear,
    kSettle,
    kMeasure,
    kRampUp,
    kCoarse,
    kFine,
    kForwardScale,
    kForwardPack,
    kSweep,
    kReverseSettle,
    kReverseSweep,
    kInterPassProject,
    kRefineRamp,
    kRefineHold,
    kRefineCoast,
    kRefineWaitStop,
    kRefineApply,
    kCombine,
    kHarmonicProject,
    kHarmonicReconstruct,
    kReduce,
    kQuantize
  };

  // 记录失败原因并返回关输出；State 转入 kFailed。
  CalibrationAction Fail(CalibrationFailure failure);
  bool ObserveElectricalMotion(const CalibrationInput& input);
  CalibrationAction StepResistance(const CalibrationInput& input, float beta_a);
  CalibrationAction StepInductance(const CalibrationInput& input);
  CalibrationAction StepEncoder(const CalibrationInput& input,
                                float current_squared, SinCosFunction sincos);
  float ActiveSweepVoltage() const;
  CalibrationAction FallbackToHighPass();
  CalibrationAction StepEncoderRefine(const CalibrationInput& input);
  float InitEncoderTableAt(unsigned bin) const;
  float InitEncoderWidthAt(unsigned bin) const;
  bool StepFinalizeRefineCoast();
  CalibrationAction StepRefineApply(SinCosFunction sincos);
  void StartRefineRamp(const PositionEstimate& position);
  CalibrationAction StepCogging(const CalibrationInput& input);
  // 每拍处理一个表项；kCombine 合并正反向，kHarmonicProject/Reconstruct
  // 提取并重构低阶编码器谐波，kReduce 找满幅比例，kQuantize 归一化并量化。
  CalibrationAction StepTable(SinCosFunction sincos);
  // 重置当前阶段的计时与累加器；传入当前阶段即重新开始该点的采集。
  void ChangeStage(Stage stage);
  CalibrationAction Voltage(float alpha_v, float beta_v = 0.0f) const;
  CalibrationAction SweepVoltage(SinCosFunction sincos);
  float InterpolateWorkingTable(float fractional_turns) const;
  void AdvanceCoggingTarget(float delta_turns);
  CalibrationAction CoggingAction(float velocity_turns_s,
                                  bool inject_feedforward,
                                  float fractional_turns) const;

  CalibrationSettings settings_{};
  CalibrationResult result_{};
  ResistanceDiagnostics resistance_diagnostics_{};
  CalibrationMotionDiagnostics motion_diagnostics_{};
  static constexpr unsigned kMaxElectricalMotionWindowSamples = 40;
  // R/L 运动窗与精修滑行块 scratch 生命周期互斥，复用同一段 160 B RAM。
  struct RefineChunkScratch {
    float g_tt[6];
    float cv[3];
    float low_harm[10];  // [0]=DC，[1..8]=1×..4× cos/sin，[9]=e_high 积分累加器
  };
  static_assert(sizeof(RefineChunkScratch) <=
                    sizeof(std::int32_t) * kMaxElectricalMotionWindowSamples,
                "RefineChunkScratch must fit inside motion_window_");
  struct EncoderDualSweepScratch {
    float high_cos[4];
    float high_sin[4];
    float high_mean;
    float high_current_a;
    float low_current_a;
    float current_sum_a_s;
    float current_time_s;
  };
  static_assert(sizeof(EncoderDualSweepScratch) <=
                    sizeof(std::int32_t) * kMaxElectricalMotionWindowSamples,
                "EncoderDualSweepScratch must fit inside motion_window_");
  union {
    std::array<std::int32_t, kMaxElectricalMotionWindowSamples>
        motion_window_{};
    RefineChunkScratch refine_scratch_;
    EncoderDualSweepScratch encoder_sweep_scratch_;
  };
  unsigned motion_next_ = 0;
  std::int32_t motion_sum_ = 0;
  std::int32_t motion_min_sum_ = 0;
  std::int32_t motion_max_sum_ = 0;
  CalibrationState state_ = CalibrationState::kIdle;
  CalibrationFailure failure_ = CalibrationFailure::kNone;
  CalibrationKind kind_ = CalibrationKind::kNone;
  Stage stage_ = Stage::kBegin;
  float elapsed_s_ = 0.0f;
  // 上次时间累加的浮点舍入误差，逐拍扣除以让长时齿槽标定仍按快环 dt 推进。
  float elapsed_roundoff_s_ = 0.0f;
  float stage_s_ = 0.0f;
  float measurement_s_ = 0.0f;
  // 各阶段复用的累加器：R 为 Iα/Iβ/Vα 的时间加权和，L 为拟合项，齿槽为 Iq 的时间加权和。
  float sum_ = 0.0f;
  float sum_square_ = 0.0f;
  float other_sum_ = 0.0f;
  float sum_beta_ = 0.0f;
  float first_current_a_ = 0.0f;
  float first_voltage_v_ = 0.0f;
  float resistance_voltage_v_ = 0.0f;
  // 自适应搜寻的电压区间；上界为零表示尚未测得高于目标的电流。
  float resistance_lower_voltage_v_ = 0.0f;
  float resistance_upper_voltage_v_ = 0.0f;
  float previous_current_a_ = 0.0f;
  float minimum_current_a_ = 0.0f;
  float maximum_current_a_ = 0.0f;
  // true 表示 R 已进入高档平台，或 L 当前施加全幅电压。
  bool high_voltage_ = false;
  bool capturing_encoder_ = false;
  std::int64_t position_origin_turns_ = 0;
  bool cogging_reverse_ = false;
  float cogging_velocity_ref_ = 0.0f;
  float cogging_forward_scale_ = 0.0f;
  float cogging_target_frac_ = 0.0f;
  float cogging_target_roundoff_ = 0.0f;
  std::int64_t cogging_travel_origin_whole_ = 0;
  float cogging_travel_origin_frac_ = 0.0f;
  float cogging_last_frac_ = 0.0f;
  bool cogging_last_frac_valid_ = false;
  float cogging_fine_turns_ = 0.0f;
  float sweep_turns_ = 0.0f;
  float previous_sweep_turns_ = 0.0f;
  float sweep_raw_start_turns_ = 0.0f;
  int next_encoder_grid_ = 0;
  float raw_turns_ = 0.0f;
  std::uint16_t previous_raw_ = 0;
  std::int8_t direction_ = 0;
  std::uint16_t point_ = 0;
  std::uint16_t captured_ = 0;
  float table_mean_ = 0.0f;
  float table_scale_ = 0.0f;
  static constexpr unsigned kMaxEncoderHarmonics = 4;
  std::array<float, kMaxEncoderHarmonics> encoder_harmonic_cos_{};
  std::array<float, kMaxEncoderHarmonics> encoder_harmonic_sin_{};
  // 非参数 256 点编码器自由滑行精修：直接按原始码过 64 码格边测 dt_b，
  // 保留低阶 1–4× 并积分 ≥ 5× 非参数残差，复用
  // table_/cogging_table/encoder_table。
  const std::int16_t* refine_initial_table_ = nullptr;
  float refine_initial_scale_turns_ = 0.0f;
  float refine_dt_total_s_ = 0.0f;
  float refine_t_acc_s_ = 0.0f;
  float refine_t_roundoff_s_ = 0.0f;
  float refine_prev_cross_t_ = -1.0f;
  std::int32_t refine_unwrapped_raw_ = 0;
  std::int32_t refine_next_edge_ = 0;
  std::uint16_t refine_prev_dir_raw_ = 0;
  std::uint16_t refine_dt_start_bin_ = 0;
  std::uint16_t refine_dt_count_ = 0;
  std::uint8_t refine_rep_ = 0;
  std::uint8_t refine_valid_reps_[2]{};
  std::uint8_t refine_substage_ = 0;
  bool refine_reverse_ = false;
  bool refine_raw_init_ = false;
  bool refine_coast_done_ = false;
  bool encoder_second_pass_ = false;
  std::array<float, PositionEstimatorConfig::correction_size> table_{};
};

}  // namespace phasechord
