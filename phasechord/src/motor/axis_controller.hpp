/** @file axis_controller.hpp
 *  @brief 定义轴控制器的请求、状态与板层输出动作。
 */

#pragma once

#include <atomic>

#include "board/g431_io.h"
#include "config/config.hpp"
#include "motor/calibration.hpp"
#include "motor/reference_curve.hpp"
#include "motor/servo.hpp"

#ifndef PHASECHORD_DEFER_POSITION_OUTER
#define PHASECHORD_DEFER_POSITION_OUTER 1
#endif
#ifndef PHASECHORD_AUDIO
#define PHASECHORD_AUDIO 1
#endif
#if PHASECHORD_AUDIO
#include "motor/audio_stream.hpp"
#include "motor/tone.hpp"
#endif

namespace phasechord {
#if PHASECHORD_AUDIO
struct ToneMelody;
#endif

// 轴运行状态。kIdle 保持关桥，kPwmTest 直接输出占空比，kCurrent、kPosition
// 及 kImpedance 为闭环， kOpenLoop
// 输出开环旋转电压矢量（保留过流与远程看门狗保护，可无编码器运行）。 闭环收到
// stop 后进入 kStopping，将 Iq 目标按斜率降至零附近再回 kIdle。 校准或开环收到
// stop 直接关桥回 kIdle，故障进 kFault；kClear 成功后回 kIdle 并保持关桥。
// kTone 是空闲时发声：以 Iq = 0 的电流环开桥，
// 音播完或收到 stop 后关桥回 kIdle。
// 数值经 CAN 反馈上线，新状态只能追加在末尾。
enum class AxisState {
  kIdle,
  kPwmTest,
  kCurrent,
  kPosition,
  kCalibration,
  kStopping,
  kFault,
  kOpenLoop,
  kImpedance = 8,
  kTone = 9
};
// 首个故障码保留到 kClear 成功。kSample 包括采样失效与 A/B 电流换算无效；
// kControl 包括控制计算失败，以及未被板层归类的开桥或 PWM 提交失败。
enum class AxisFault {
  kNone, kBoard, kSample, kEncoder, kOvercurrent, kOverspeed, kCommandTimeout,
  kControl, kCalibration, kEmergencyStop, kFollowingError
};
// 轴请求类型。kCurrentTarget
// 仅用于电流模式；kMove、kVelocity 仅用于位置模式；
// kFeedforwardTorque 用于位置模式，也可在空闲时预置，由随后的 kStartPosition
// 沿用；停机、故障、重新配置或启动其他模式会清除预置值。
// kStartOpenLoop、kOpenLoopTarget 用于开环旋转电压矢量模式。
// 阻抗启动须先建立机械参考；kImpedanceTarget 使用该参考坐标中的绝对电机轴 SI
// 目标。 kSetPositionReference
// 仅在空闲且关桥时接受，调用方应提供独立确认的当前机械坐标。
// 启用软行程后，闭环启动前须建立机械参考，且不接受 PWM 测试、校准或开环启动。
// kTone 在电流模式、位置模式或 kTone 状态下叠加一个通道的定时长单音；
// 空闲时收到则先按电流模式的启动条件开桥，进入 kTone 状态。
// kToneStop 让全部通道提前释放。
// 两者都不刷新远程命令时限，提示音不能充当心跳。
enum class AxisRequestKind {
  kStartCurrent,
  kStartPosition,
  kCurrentTarget,
  kMove,
  kVelocity,
  kStop,
  kEmergencyStop,
  kClear,
  kHeartbeat,
  kPwmTest,
  kCalibrate,
  kSetPositionReference,
  kFeedforwardTorque,
  kStartOpenLoop,
  kOpenLoopTarget,
  kTone,
  kToneStop,
  kStartImpedance,
  kImpedanceTarget,
  kReferenceCurve,
  kReferenceFeedforward,
  kReferenceStop,
  kAudioStart,
  kAudioStop
};

/** 外环参考曲线启动请求：包含曲线配置、是否启用前馈及可选锁外预计算结果。 */
struct ReferenceCurveRequest {
  ReferenceCurveConfig config{};
  bool feedforward = true;
  // 非空且 valid 时由轴锁内直接应用，跳过重复校验与浮点除法。
  const ReferenceCurveGenerator::Prepared* prepared = nullptr;
};

/** 电机轴阻抗目标，位置/速度单位为 rad、rad/s，增益单位为
 * N·m/rad、N·m·s/rad，前馈为 N·m。 前台须持有控制锁，以一次 Request
 * 完整替换五字段；零增益和零前馈合法。
 */
struct ImpedanceTarget {
  float position_rad = 0.0f;
  float velocity_rad_s = 0.0f;
  float stiffness_nm_per_rad = 0.0f;
  float damping_nm_s_per_rad = 0.0f;
  float feedforward_torque_nm = 0.0f;
};

#if PHASECHORD_AUDIO
/** 锁外预检并预计算好的单音启动参数，供控制锁内 O(1) 核对后直接启用。 */
struct PreparedTone {
  ToneGenerator::Prepared tone{};
  float elec_speed_hz = 0.0f;
  bool idle_exclusive = false;
  bool valid = false;
};
#endif

struct AxisRequest {
  AxisRequestKind kind;
  // Iq、速度、力矩和开环相电压的单位分别为 A、机械圈/s、N·m 和
  // V，超出相应上限时拒绝请求；kOpenLoopTarget 电压有符号，限幅为
  // [-available, +available]。 move 为相对实测位置的位移，reference
  // 为当前位置的机械坐标，两者范围均为 [-1000, 1000] 圈。
  float value = 0.0f;
  float elec_hz = 0.0f;                // kOpenLoopTarget 的有符号电频率（Hz）。
  float duty[3] = {0.5f, 0.5f, 0.5f};  // PWM 测试的 A/B/C 占空比，范围 [min_duty, 1 - min_duty]。
  uint32_t duration_ms = 0;  // PWM 测试或单音时长，允许 1 至 10000 ms。
  // kTone 的通道号、频率（Hz）和 q 轴电压幅值（V）。
  // 通道号须小于 ToneGenerator::kChannels，
  // 频率须在 100 Hz 至四分之一 pwm_hz 之间，幅值须为正。
  // 各通道与音频流之和按轴状态共享同一预算：空闲独占时取可用相压 75% 与
  // 0.75 * min(current_limit_a, trip_current_a)，闭环叠加时取 25% 相压与
  // 过流余量的一半。
  unsigned tone_channel = 0;
  float tone_hz = 0.0f, tone_v = 0.0f;
#if PHASECHORD_AUDIO
  const PreparedTone* prepared_tone = nullptr;
#endif
  float audio_sample_hz = 0.0f;  // kAudioStart 的输入音频流采样率（Hz）。
  bool audio_d_axis = false;     // kAudioStart 是否沿 d 轴注入音频。
  // 旧模式远程启动须置 true；阻抗启动忽略此值，始终启用命令时限。
  // Configure 已保证时限为 1..10000 ms；阻抗仅接受合法五字段帧续期。
  bool remote = false;
  CalibrationKind calibration = CalibrationKind::kNone;  // kCalibrate 的目标校准。
  // 可选的锁外预计算校准参数指针；非空时跳过锁内除法构建。
  const CalibrationSettings* prepared_calibration = nullptr;
  // 仅 kImpedanceTarget 读取，完整五字段一次生效。
  ImpedanceTarget impedance{};
  // kReferenceCurve 与 kReferenceFeedforward 使用。
  ReferenceCurveRequest ref_curve{};
};
// Step 返回的板层动作，至多一项置位：enable 请求预装中性占空比、在谷底使能 MOE；
// disable 请求立即关桥；commit 请求在截止前提交本拍的三相占空比。全为 false 时保持现状。
struct AxisOutput {
  bool enable = false;
  bool disable = false;
  bool commit = false;
  bool advance_position_outer = false;  // 本拍提交成功后推进位置或阻抗外环。
  float duty_a = 0.5f, duty_b = 0.5f, duty_c = 0.5f;  // commit 时的 A/B/C 占空比。
};
struct AxisStatus {
  AxisState state = AxisState::kIdle;
  AxisFault fault = AxisFault::kNone;  // 锁存的首个故障。
  PositionEstimate
      position{};  // 机械多圈位置（圈）和速度（圈/s），读取前检查 valid。
  ServoCurrentOutput current{};  // 电流环输出与限幅标志；开环驱动只更新占空比。
  uint32_t continuity_losses = 0;  // 位置估计从有效转为无效的累计次数。
  uint32_t fault_cycle = 0, fault_tick = 0;  // 首次 Trip 所用快照的 PWM 周期号与 TIM2 采样计数。
  float fault_ia = 0.0f, fault_ib = 0.0f;  // 同一快照的 A/B 相电流（A）。
  uint16_t fault_encoder = 0;              // 故障现场的原始编码器读数。
  float calibration_progress =
      0.0f;  // 最近一拍的显示进度，搜寻电阻平台时可回退。
  CalibrationFailure calibration_failure = CalibrationFailure::kNone;
  bool position_reference_valid = false;  // 机械参考已建立，且位置连续性未丢失、控制器未重配。
  bool tone_active = false;               // 任一音频通道正在发声或释放。
  bool audio_active = false;              // 实时音频流正在预缓冲、播放或释放。
  float referenced_position_turns = 0.0f;  // 参考坐标系中的机械位置（圈）；无效时为 0。
  float reference_velocity_turns_s = 0.0f;  // 规划或阻抗目标机械速度（圈/s）。
  float reference_acceleration_turns_s2 = 0.0f;  // 规划机械加速度（圈/s²）。
  // 位置/阻抗模式的外环节拍更新跟随误差：实测减参考。
  // 后置外环使用提交前已发布的参考。
  float following_position_error_turns = 0.0f;    // 机械圈。
  float following_velocity_error_turns_s = 0.0f;  // 机械圈/s。
};
// 单轴控制逻辑，不直接访问硬件。调用方须串行化访问；固件前台用 G431_AxisLock
// 与 ADC ISR 中的 Step 互斥，重配估计器时由板层暂停采集。
class AxisController {
 public:
  // 重建估计器、齿槽表和伺服，作废旧位置及机械参考。仅空闲时可调用；
  // 状态或配置不合法时拒绝重配；估计器无法装载时控制器不可启动。两种情况均返回
  // false。
  bool Configure(const AxisConfig& config);
  // 只更新惯量、摩擦和粘滞前馈，下次启动时生效；保留位置估计和机械参考。
  // config 须已通过 ConfigValid，其余字段忽略。空闲时 Step
  // 不读取这些参数，因此固件前台无需持锁或暂停采集。非空闲时返回
  // false，不改状态。
  bool UpdateMechanics(const AxisConfig& config);
  // 应用一条命令。sample 应为最新一拍快照；若采样已超期，调用方须标记
  // running=false。value 始终须有限。
  // 调用方负责执行急停或立即关桥类请求的关桥动作。拒绝时返回 false；
  // 仅部分拒绝路径会向 blocker 写入静态原因字符串。
  bool Request(const AxisRequest& request, const G431_Snapshot& sample,
               const char** blocker = nullptr);
  /** 查询电流、位置、阻抗、单音、校准或 PWM
   * 的控制器前置条件，不检查板层开桥条件。 sample 要求同 Request；PWM
   * 查询不检查具体 duty、duration_ms 或 value；
   * 单音查询只检查状态和空闲发声的开桥前提，不检查通道、频率、幅值和时长。
   * 无阻塞返回 nullptr；否则返回静态原因字符串，不支持的请求返回
   * unknown_action。
   * 只读查询不代表台架准入或实板安全批准，调用方仍须检查板层及实际请求参数。 */
  const char* ReadyBlocker(const AxisRequest& request,
                           const G431_Snapshot& sample) const;
  // 补交一次编码器观测并更新机械位置，不推进控制或校准。
  // 调用方须串行化访问并按实际观测顺序传入首帧 CS 的 TIM2
  // 计数；此处补偿配置的传感器延迟。
  // 无效观测或估计器拒绝更新时清除位置及机械参考并返回
  // false，由调用方处理本拍故障。
  bool ObserveEncoder(uint16_t raw, uint32_t encoder_tick, bool valid);
#if PHASECHORD_AUDIO
  /** 锁外音符预检所需的只读状态快照（控制锁内拷贝，无浮点开方）。 */
  struct TonePreflightSnapshot {
    float amplitude_v[ToneGenerator::kChannels]{};
    float frequency_hz[ToneGenerator::kChannels]{};
    float audio_v = 0.0f;
    float audio_min_hz = 150.0f;
    float elec_speed_hz = 0.0f;
    bool idle_exclusive = false;
    bool state_allows_overlay = false;
  };
  /** 实时音频流状态只读快照，供前台水位上报与 audio status 查询使用。 */
  struct AudioStatusSnapshot {
    std::uint16_t buffered_samples = 0;
    std::uint16_t capacity_samples = AudioStreamPlayer::kCapacity;
    std::uint16_t last_seq = 0;
    std::uint16_t rx_packets = 0;
    std::uint16_t underruns = 0;
    std::uint16_t drops = 0;
    AudioStreamPlayer::State state = AudioStreamPlayer::State::kIdle;
    bool active = false;
    bool d_axis = false;
    bool thermal_limited = false;
    bool voltage_limited = false;
    float thermal_scale = 1.0f;
  };
  bool audio_active() const { return audio_.active(); }
  bool PushAudioSamples(const std::int16_t* data, std::size_t count,
                        std::uint16_t seq, bool eof = false) {
    return audio_.PushSamples(data, count, seq, eof);
  }
  void RecordAudioDrop() { audio_.RecordDrop(); }
  AudioStatusSnapshot AudioSnapshot() const;
  /** 估计 q 轴正弦电压注入引起的电流纹波幅值（A）：amplitude_v / |R +
   * j2πf_eff·L|。 当电机带速旋转时，q 轴音频调制到相绕组会产生 |f_tone -
   * f_elec| 下边带， 故按 f_eff = max(0, frequency_hz - |elec_speed_hz|)
   * 取保守上界。 这是开环 RL
   * 模型的估计；须已装载相电阻或相电感为正的配置，frequency_hz 须为正。 */
  float ToneRippleA(float frequency_hz, float amplitude_v,
                    float elec_speed_hz = 0.0f) const;
  /** 返回当前有效速度对应的电角频率绝对值（Hz）；位置无效时返回 0。
   * 前台须在控制锁内调用，配置仅在空闲态修改。 */
  float CurrentElecFrequencyHz() const;
  /** 复制音频预检所需的通道状态与电角频率快照；调用方须持有控制锁。 */
  TonePreflightSnapshot ToneSnapshot() const;
  /** 在控制锁外基于已捕获快照校验单音预算并预计算步进参数；
   *  通过时写入 out 并返回 nullptr，失败时置 out.valid = false 并返回原因。 */
  const char* PrepareTone(const AxisRequest& request,
                          const TonePreflightSnapshot& snapshot,
                          PreparedTone& out) const;
  /** 使用已捕获的状态快照校验整段提示音的参数，可在控制锁外执行，避免耗时开方阻塞快环；
   * 通过时返回 nullptr，否则返回首个阻塞原因。 */
  const char* ToneMelodyBlocker(const ToneMelody& melody, float volts,
                                const TonePreflightSnapshot& snapshot) const;
  /** 使用当前通道与速度状态校验整段提示音（调用方须保证期间控制器状态稳定）。
   */
  const char* ToneMelodyBlocker(const ToneMelody& melody, float volts) const;
#endif
  // 在控制锁外基于当前配置与 PWM 周期预计算标定参数并做参数校验；
  // 通过时写入 settings 并返回 nullptr，失败时返回首个静态原因字符串。
  const char* PrepareCalibration(CalibrationKind kind, float pwm_dt,
                                 CalibrationSettings& settings) const;
  // 推进一拍控制。固件在 ADC ISR 中用本拍快照调用；sincos 须为有效的函数指针。
  // 调用方须执行返回的板层动作。控制失败时锁存故障并返回关桥动作；板层开桥或提交失败时，
  // 调用方须调用 Trip 并立即关桥。需要推进外环时，提交成功后再调用
  // AdvanceAfterPwmCommit。
  AxisOutput Step(const G431_Snapshot& sample, SinCosFunction sincos = SoftwareSinCos);
  // 异步外环调度动作：kIdle 无需后续处理，kScheduled 需触发低优先级 PendSV，
  // kFault 表示已锁存故障，调用方须立即关桥。
  enum class OuterDispatch { kIdle, kScheduled, kFault };

  // PendSV 阶段产出的无锁外环结果；仅在持有 G431_AxisLock 的串行上下文中提交。
  struct OuterLoopResult {
    std::uint32_t epoch = 0;
    bool valid = false;
    bool update_following_telemetry = false;
    bool update_reference = false;
    bool update_ref_curve = false;
    float following_position_error_turns = 0.0f;
    float following_velocity_error_turns_s = 0.0f;
    std::int64_t target_whole = 0;
    float target_fraction = 0.0f;
    float target_roundoff = 0.0f;
    float reference_velocity_turns_s = 0.0f;
    float reference_acceleration_turns_s2 = 0.0f;
    ReferenceCurveGenerator::State ref_curve_state{};
    float ref_curve_ff_scale = 1.0f;
    ServoOuterResult servo{};
    // 提交失败时用于 Trip 的最小采样现场。
    std::uint32_t sample_cycle = 0;
    std::uint32_t sample_tick = 0;
    float sample_ia = 0.0f;
    float sample_ib = 0.0f;
    std::uint16_t sample_encoder = 0;
  };

  // 成功提交且要求后置外环时，用本拍快照调用一次。
  // 常规非 1 kHz 拍在 CCM 内直接累加相位并返回 kIdle；1 kHz
  // 到拍时快照输入并返回 kScheduled，由调用方触发 PendSV 调用
  // ComputeScheduledOuter 与
  // CommitScheduledOuter。齿槽校准和逐拍无整形速度参考保持同步推进。
  // board_fault 为提交后读回的板层故障；返回 kFault 时调用方须立即关桥。
  OuterDispatch ScheduleOuterAfterPwmCommit(const G431_Snapshot& sample,
                                            G431_Fault board_fault);
  // 在可被 ADC 抢占的 PendSV 上下文中执行纯计算；返回 false
  // 表示无有效待办任务。 本函数不修改控制器成员，输出通过 CommitScheduledOuter
  // 原子发布。
  bool ComputeScheduledOuter(OuterLoopResult& out) const;
  // 在 G431_AxisLock 保护下提交 ComputeScheduledOuter 的结果；若期间发生故障、
  // 停机或目标变更导致 epoch 失效则丢弃结果并返回 true；若伺服拒绝结果则锁存
  // kControl 故障并返回 false，调用方须立即关桥。
  bool CommitScheduledOuter(const OuterLoopResult& result);
  // 同步推进一拍后置外环（内部串联三阶段调度接口），供主机测试和同步调用方复用。
  bool AdvanceAfterPwmCommit(const G431_Snapshot& sample,
                             G431_Fault board_fault);
  // 在执行本拍输出动作后更新校准显示进度，避免统计占用 PWM 提交窗口。
  void UpdateCalibrationProgress();
  // 只读判断当前快照是否满足轴控制器清障前置条件。
  // ignore_board_fault 为真时跳过 sample.fault 检查，供 Dispatch
  // 在清除板层故障前预检。
  bool CanClear(const G431_Snapshot& sample,
                bool ignore_board_fault = false) const;
  // 首次进入 kFault 时记录故障码及采样现场，取消校准并重置驱动。
  // fault 须为非 kNone，sample 用于记录现场；调用方负责关桥。
  void Trip(AxisFault fault, const G431_Snapshot& sample);
  // 作废位置估计及机械参考。用于采集中断或主动暂停时；运行中会锁存采样故障，调用方须关桥。
  void InvalidateSample(const G431_Snapshot& sample);
  // 在空闲时把待处理的校准结果写入 config，成功后仅可取一次。
  // 换相或编码器校准可能停用依赖旧坐标的补偿。须重新应用配置才会生效；返回 false 时保留 config。
  bool ConsumeCalibration(AxisConfig& config);
  // 返回轴状态的内部引用。固件前台须持有控制锁拷贝，不要解锁后继续读取该引用。
  const AxisStatus& status() const { return status_; }
  // 位置模式当前的外部力矩前馈设定（N·m），下一次外环计算起计入 Iq 目标。
  // 只由前台 Request 或停机、故障路径改写；对齐的单字读取，前台无需持锁。
  float feedforward_torque_nm() const { return feedforward_torque_nm_; }
  // 返回最近一次电阻校准的诊断窗口。前台的读取约束同 status()。
  const ResistanceDiagnostics& resistance_diagnostics() const { return calibration_.resistance_diagnostics(); }
  // 返回最近一次电气标定测量窗口的运动诊断；读取约束同 status()。
  const CalibrationMotionDiagnostics& calibration_motion_diagnostics() const {
    return calibration_.motion_diagnostics();
  }
  bool idle() const { return status_.state == AxisState::kIdle; }
  bool calibration_pending() const {
    return calibration_pending_;
  }  // 结果已出但尚未写回配置。
  // 电压式校准读取同拍原始编码器计数，须切到同步读取；
  // 闭环齿槽校准和编码器高阶自由滑行精修走
  // PositionEstimator，保持异步预取即可。
  bool calibration_needs_sync_encoder() const {
    return status_.state == AxisState::kCalibration &&
           calibration_.kind() != CalibrationKind::kCogging &&
           calibration_.kind() != CalibrationKind::kEncoderRefine;
  }

 private:
  friend struct AxisControllerTestAccess;
  // 多圈位置。整圈与分数圈分开保存，并累计 float 加法的舍入，
  // 避免慢速时增量被吞掉。
  struct Position {
    int64_t whole = 0;
    float fraction = 0.0f;
    float roundoff = 0.0f;
    void Advance(float turns);
    float Difference(const Position& other) const;
  };
  const char* StartStateBlocker() const;
  const char* StartSampleBlocker(const G431_Snapshot& sample,
                                 bool require_encoder) const;
  // PWM 测试单独保留配置、样本新鲜度和板层故障的检查顺序。
  const char* BaseStartBlocker(const G431_Snapshot& sample,
                               bool open_loop) const;
  // 非空返回首个前置条件失败原因；commutation、position 各自附加相应的参数检查。
  const char* DriveBlocker(const G431_Snapshot& sample, bool commutation, bool position) const;
  const char* CascadePositionBlocker() const;
  const char* OpenLoopBlocker(const G431_Snapshot& sample) const;
  const char* PwmBlocker(const G431_Snapshot& sample) const;
#if PHASECHORD_AUDIO
  const char* AudioBudgetBlocker(float extra_v, float extra_ripple_a,
                                 const TonePreflightSnapshot& snap) const;
  const char* ToneStateBlocker(const G431_Snapshot& sample) const;
  const char* ToneParameterBlocker(const AxisRequest& request,
                                   const TonePreflightSnapshot& snapshot) const;
  const char* ToneParameterBlocker(const AxisRequest& request) const;
  const char* AudioParameterBlocker(const AxisRequest& request) const;
  bool StartTone(const AxisRequest& request, const G431_Snapshot& sample,
                 const char** blocker);
  bool StartAudio(const AxisRequest& request, const G431_Snapshot& sample,
                  const char** blocker);
#endif
  const char* CalibrationFastBlocker(CalibrationKind kind,
                                     const G431_Snapshot& sample) const;
  const char* CalibrationBlocker(CalibrationKind kind,
                                 const G431_Snapshot& sample,
                                 CalibrationSettings& settings) const;
  bool StartCalibration(CalibrationKind kind, const G431_Snapshot& sample,
                        const CalibrationSettings* prepared,
                        const char** blocker);
  bool ApplyReferenceCurve(const AxisRequest& request,
                           const ReferenceCurveGenerator::Prepared& prepared,
                           const char** blocker);
  Position MeasuredPosition() const;
  bool SoftTravelEnabled() const;
  bool TrajectoryEnabled() const;
  float TrajectoryDecel() const;
  bool PositionFilterEnabled() const;
  bool ShapedReferenceActive() const {
    return TrajectoryEnabled() || PositionFilterEnabled() ||
           ref_curve_.active();
  }
  bool PerTickReferenceActive(bool position, bool shaped) const {
    return position && !shaped && !tracking_move_ && velocity_target_ != 0.0f &&
           (!direct_velocity_ || SoftTravelEnabled());
  }
  // 供 PendSV 无锁外环计算使用的只读输入快照，由 ADC 到拍时写入。
  struct OuterLoopJob {
    AxisState state = AxisState::kIdle;
    bool update_following_telemetry = false;
    bool update_reference = false;
    bool shaped_reference = false;
    bool direct_velocity = false;
    bool tracking_move = false;
    bool ref_curve_active = false;
    bool ref_curve_feedforward = true;
    float outer_dt = 0.0f;
    float velocity_target = 0.0f;
    float feedforward_torque_nm = 0.0f;
    float ref_curve_ff_scale = 1.0f;
    float previous_reference_velocity = 0.0f;
    float previous_reference_acceleration = 0.0f;
    float measured_velocity_turns_s = 0.0f;
    float referenced_position_turns = 0.0f;
    float position_reference_value = 0.0f;
    Position measured_position{};
    Position target{};
    Position goal{};
    Position position_reference{};
    Position ref_curve_origin{};
    ImpedanceTarget impedance_target{};
    ReferenceCurveConfig ref_curve_config{};
    ReferenceCurveGenerator::Derived ref_curve_derived{};
    ReferenceCurveGenerator::State ref_curve_state{};
    ServoOuterSnapshot servo{};
    std::uint32_t sample_cycle = 0;
    std::uint32_t sample_tick = 0;
    float sample_ia = 0.0f;
    float sample_ib = 0.0f;
    std::uint16_t sample_encoder = 0;
  };
  struct ReferenceStepOutput {
    Position target{};
    float velocity_turns_s = 0.0f;
    float acceleration_turns_s2 = 0.0f;
    ReferenceCurveGenerator::State ref_curve_state{};
  };
  bool HasActiveOuterJob() const {
    return outer_job_pending_.load(std::memory_order_relaxed) &&
           outer_job_epoch_.load(std::memory_order_relaxed) ==
               outer_epoch_.load(std::memory_order_relaxed);
  }
  void InvalidateOuterJob() {
    outer_epoch_.store(outer_epoch_.load(std::memory_order_relaxed) + 1U,
                       std::memory_order_relaxed);
  }
  ReferenceStepOutput ComputeReferenceStep(const OuterLoopJob& job) const;
  static float ComputeRefCurveFeedforward(bool enabled, float current_scale,
                                          float dt);
  OuterDispatch ScheduleOuterSlowPath(const G431_Snapshot& sample);
  void UpdateReference(float dt);
  float StepRefCurveFeedforward(float dt);
  void UpdateFollowingTelemetry();
  bool FollowingError(float dt);
  void UpdateCurrentLimits();
  AxisOutput StepOpenLoop(const G431_Snapshot& sample, SinCosFunction sincos,
                          float dt);
  AxisOutput StepCalibration(const G431_Snapshot& sample, SinCosFunction sincos,
                             float measured_iq);
  AxisOutput StepServo(const G431_Snapshot& sample, SinCosFunction sincos,
                       float dt);
  bool StepPositionOuter(const G431_Snapshot& sample, float dt);
  AxisOutput Voltage(float alpha, float beta) const;
  void
  ResetDrive();  // 清伺服、运行指令和单音，保留估计器、机械参考与校准结果。
  // 尽量仅恢复 Iq 限值；仅当齿槽标定改写过伺服配置时才整块恢复 startup_servo_。
  void RestoreStartupServo();
  std::uint32_t angle_delay_ticks_ = 0;  // 采样链路延迟，单位为 TIM2 tick。
  // 快环状态靠近对象起始地址，减少浮点访存的大偏移地址计算。
  AxisStatus status_{};
  Servo servo_{ServoConfig{}};
  PositionEstimator estimator_{};
  float iq_target_ = 0.0f, iq_command_ = 0.0f, velocity_target_ = 0.0f, feedforward_torque_nm_ = 0.0f;
  // target_ 为当前规划位置，goal_ 为定位目的地；position_reference_ 与
  // position_reference_value_ 一起把估计位置换算到 reference 建立的机械坐标。
  Position target_{}, goal_{}, position_reference_{};
  float position_reference_value_ = 0.0f;
  bool tracking_move_ = false;  // 持续跟踪 move 的有限目标；velocity 切回速度推进。
  bool direct_velocity_ = false;  // 串联定速绕过位置环，包括给定零速时。
  float outer_elapsed_ = 0.0f, outer_phase_ = 0.0f;  // 外环实际间隔与调度余量，单位均为秒。
  static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
  static_assert(std::atomic<bool>::is_always_lock_free);
  template <typename T>
  struct SnapshotAtomic {
    std::atomic<T> value{};
    constexpr SnapshotAtomic() = default;
    constexpr explicit SnapshotAtomic(T initial) : value(initial) {}
    SnapshotAtomic(const SnapshotAtomic& other)
        : value(other.value.load(std::memory_order_relaxed)) {}
    SnapshotAtomic& operator=(const SnapshotAtomic& other) {
      value.store(other.value.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
      return *this;
    }
    T load(std::memory_order order) const { return value.load(order); }
    void store(T desired, std::memory_order order) {
      value.store(desired, order);
    }
  };
  SnapshotAtomic<std::uint32_t> outer_epoch_{0};
  SnapshotAtomic<std::uint32_t> outer_job_epoch_{0};
  SnapshotAtomic<bool> outer_job_pending_{false};
  // 连续越限秒数，负值表示未计时。单外环沿用位置计时器记录两种误差的并集。
  float following_position_elapsed_ = -1.0f;
  float following_velocity_elapsed_ = -1.0f;
  float test_duty_[3] = {0.5f, 0.5f, 0.5f};
#if PHASECHORD_AUDIO
  ToneGenerator tone_{};
#endif
  ReferenceCurveGenerator ref_curve_{};
  Position ref_curve_origin_{};
  bool ref_curve_feedforward_ = true;
  float ref_curve_ff_scale_ = 1.0f;
  // PWM 测试的起始与时长、最近一次刷新命令时限的采样时间戳，均用 TIM2 计数。
  uint32_t test_start_tick_ = 0, test_duration_ticks_ = 0, last_command_tick_ = 0;
  // 由前后两组计算占空比推算的 α 轴电压（V），用于校准的采样间隔加权。
  float last_alpha_v_ = 0.0f, previous_alpha_v_ = 0.0f;
  float calibration_cogging_iq_ = 0.0f;  // 齿槽学习阶段本拍注入的前馈电流，A。
  bool remote_ = false, configured_ = false, calibration_pending_ = false,
       calibration_output_off_ = false, servo_config_dirty_ = false;
  AxisConfig config_{};
  Calibration calibration_{};
  float cogging_amps_per_count_ =
      0.0f;  // 配置时计算；直接索引 config_.cogging 避免额外 512 B 副本。
  // 暂停重配时构造完整的禁用态，启动临界区只复制，避免重新校验配置挤占采集窗口。
  Servo startup_servo_{ServoConfig{}};
  ImpedanceTarget impedance_target_{};
  float open_loop_voltage_v_ = 0.0f;    // 开环 q 轴有符号相电压（相峰值 V）。
  float open_loop_elec_hz_ = 0.0f;      // 开环有符号电频率（Hz）。
  float open_loop_angle_rad_ = 0.0f;    // 开环累加电角度（rad），范围 [0, 2π)。
  float open_loop_iq_sum_ = 0.0f;       // 静止开环 2 ms 盒式均值累加和（A）。
  float open_loop_iq_window_s_ = 0.0f;  // 静止开环当前盒式窗累计时长（s）。
  std::uint16_t open_loop_iq_count_ = 0;  // 静止开环当前盒式窗样本数。
  bool open_loop_iq_ready_ = false;       // 静止开环是否已发布完整 2 ms 均值。
#if PHASECHORD_AUDIO
  float audio_min_hz_ = 150.0f;  // 音频流最坏纹波估算频率下限（Hz）。
  // 放置在末尾以保留快环高频访问成员（status_/servo_/estimator_）的低偏移。
  AudioStreamPlayer audio_{};
#endif
  // PendSV 异步外环任务载荷置于末尾，避免增大快环成员的寻址偏移。
  OuterLoopJob outer_job_{};
};
// 返回用于 JSON 状态回报的静态状态名；未知枚举返回 "unknown"。
const char* AxisStateName(AxisState state);
}  // namespace phasechord
