/** @file config.hpp
 *  @brief 定义轴配置、配置记录格式与持久化接口。
 */

#pragma once

#include <cstddef>
#include <cstdint>

namespace phasechord {

// 单轴可持久化参数。默认值供上电初始化，进入闭环或带电校准前须配置相应参数。
// 字段顺序与记录格式见 docs/config-format.md。
struct AxisConfig {
  // 外环结构编号存入配置记录。
  static constexpr std::uint32_t kOuterLoopCombined = 0;
  static constexpr std::uint32_t kOuterLoopCascade = 1;
  // 编码器误差表与齿槽表都是单圈 256 个节点，节点 i 位于 i / kTableSize 圈处。
  static constexpr std::size_t kTableSize = 256;
  // 3.3 V 参考、12 bit ADC、5 mΩ 采样电阻、INA240 增益 20 下的标称电流分辨率 A/count。
  static constexpr float kNominalCurrentGain = 3.3f / (4096.0f * .005f * 20.0f);

  // 中心对齐 PWM 与快环频率 Hz；只接受 20000、30000、40000。
  std::uint32_t pwm_hz = 20000;
  // 互补输出死区 ns；上限由 TIM1 DTG 编码范围决定（约 5929 ns）。
  std::uint32_t deadtime_ns = 200;
  // 距 PWM 谷底的提交保护余量，ns；配置下限为 500。
  std::uint32_t deadline_margin_ns = 2000;
  // ADC 触发点占 ARR 的比例，范围 0.5–0.99。
  float sample_fraction = .9f;
  // 为电流采样保留窗口的最小占空比，配置范围 [0.0001, 0.4999]。
  float min_duty = .15f;
  // 编码器 PLL 带宽 Hz；0 表示每个测量值直接跟随且速度保持为零。
  float pll_filter_hz = 400.0f;
  // 角度时间戳回推的延迟 µs，用于补偿采样链路时延。
  float angle_delay_us = 0.0f;
  // 极对数；0 表示未填写，换相与反电势前馈不可用，机械位置和速度仍有效。
  std::uint32_t pole_pairs = 0;
  // 旋转正方向，只取 +1 或 -1。
  std::int32_t direction = 1;
  // 换相电角度偏置 rad，范围 ±2π；由换相标定或手工测量后写入。
  float electrical_offset_rad = 0.0f;
  // 相电阻 Ω；0 表示未标定，电阻压降前馈关闭且无法启动闭环运行。
  float phase_resistance_ohm = 0.0f;
  // 相电感 H；0 表示未标定，电感前馈关闭且无法启动闭环运行。
  float phase_inductance_h = 0.0f;
  // 电流环目标带宽 Hz，用于由相电阻、相电感计算 PI 增益。
  float current_bandwidth_hz = 200.0f;
  // 以 dq 电流为口径的力矩常数 N·m/A；0 表示未标定，位置模式不可用。
  float torque_constant_nm_per_a = 0.0f;
  // 目标电流上限 A；须为正才能启动电流或位置模式。
  float current_limit_a = 0.0f;
  // 过流阈值 A，闭环与校准要求大于 current_limit_a。
  // 软件用 A/B 重构 C 相后检查三相绝对峰值，硬件比较器仅检查 A/B 相 ADC 码上升侧。
  float trip_current_a = 0.0f;
  // 台架实测的母线电压 V；0 表示未填写，所有闭环启动都会被拒绝。
  float bus_voltage_v = 0.0f;
  // 位置 PID 增益，单位分别为 N·m/turn、N·m/(turn·s)、N·m/(turn/s)。
  float position_kp = 0.0f;
  float position_ki = 0.0f;
  float position_kd = 0.0f;
  // 位置积分力矩上限 N·m；0 表示不累积积分。
  float position_integral_limit_nm = 0.0f;
  // 位置模式力矩上限 N·m；须为正才能启动位置模式。
  float torque_limit_nm = 0.0f;
  // 硬超速阈值 turn/s；0 关闭硬超速检查，但位置模式仍要求为正。
  float velocity_limit_turns_s = 0.0f;
  // 停机时目标电流的下降速率 A/s，配置值须为正。
  float stop_ramp_a_s = 1.0f;
  // 远程命令超时 ms，范围 1–10000；仅对 CAN 等远程命令生效。
  std::uint32_t command_timeout_ms = 500;
  // 换相参数有效位；修改方向、极对数或电角度偏置会将其清零。
  std::uint32_t commutation_calibrated = 0;
  // 三相零电流 ADC 码值，初值取 12 bit 中点；有效位为 0 时该相电流被判为无效。
  float current_offset_counts[3] = {2048.0f, 2048.0f, 2048.0f};
  // 三相电流增益 A/count，可为负且绝对值不得低于 1e-5；与零偏共同决定该相电流。
  float current_gain_a_per_count[3] = {kNominalCurrentGain, kNominalCurrentGain,
                                      kNominalCurrentGain};
  // bit 0/1/2 分别表示 A/B/C 相零偏有效；现场零偏校验通过后由校零流程置位。
  std::uint32_t current_zero_valid_mask = 0;
  // 校准激励：电压幅值 V、电流上限 A（还受 current_limit_a 限制）、机械扫转速度 turn/s、稳定时间 s。
  float calibration_voltage_v = 0.0f;
  float calibration_current_a = 0.0f;
  float calibration_speed_turns_s = .1f;
  float calibration_settle_s = .2f;
  // 死区补偿幅值 V 与补偿达到半幅时的相电流绝对值 A；幅值为 0 关闭补偿。
  float deadtime_comp_v = 0.0f;
  float deadtime_blend_a = .1f;
  // 编码器周期误差表与齿槽补偿表的使能位，取 0 或 1。
  std::uint32_t encoder_correction_enabled = 0;
  std::uint32_t cogging_enabled = 0;
  // 两张表的满幅比例：编码器表对应条目 127 的 turns，齿槽表对应条目 32767 的 A。
  float encoder_correction_scale_turns = 0.0f;
  float cogging_scale_a = 0.0f;
  // 编码器误差表，条目按 scale / 127 还原为 turns。
  std::int8_t encoder_correction[kTableSize]{};
  // 齿槽补偿表，条目按 scale / 32767 还原为 Iq 补偿电流 A。
  std::int16_t cogging[kTableSize]{};
  // CAN 节点地址，范围 1–127。
  std::uint32_t can_node_id = 1;
  // 三相共用的电流 ADC 有效闭区间 counts；零偏须落在此区间内才视为有效。
  std::uint32_t adc_min_counts = 1;
  std::uint32_t adc_max_counts = 4094;
  // 电阻标定：正交电流比上限，为 0 时关闭该判据；第二档目标电流 A，为 0 时改用固定电压。
  float calibration_resistance_max_beta_ratio = 0;
  float calibration_resistance_target_a = 0;
  // 移动限速（turn/s）仅用于 move。两项均为正时规划位移，加速度单独为正时也对
  // velocity 生效。
  float trajectory_velocity_turns_s = 0;
  float trajectory_accel_turns_s2 = 0;  // 参考速度的加减速度（turn/s²）。
  // 跟随误差门限：位置 turn、速度 turn/s、持续时间 ms；时间为 0 时全部关闭。
  float following_position_turns = 0;
  float following_velocity_turns_s = 0;
  std::uint32_t following_timeout_ms = 0;
  // 已建立参考的轴坐标软限位 turn；两端都为 0 时关闭行程约束，非零区间必须 min < max。
  float soft_min_turns = 0;
  float soft_max_turns = 0;
  // 软速度阈值 turn/s；从该阈值到硬超速值线性收紧同向 Iq 上限，0 关闭。
  float soft_velocity_turns_s = 0;
  // 电流模式 Iq 指令变化率 A/s；0 表示直接阶跃。
  float iq_slew_a_s = 0;
  // dq 电压前馈开关，取 0 或 1；反电势前馈还要求有效的 Kt 与极对数。
  std::uint32_t resistance_feedforward_enabled = 0;
  std::uint32_t inductance_feedforward_enabled = 0;
  std::uint32_t back_emf_feedforward_enabled = 0;
  // 折算到电机轴的惯量 kg·m²、正反向摩擦力矩幅值 N·m 与摩擦过零速度 turn/s。
  float inertia_kg_m2 = 0;
  float friction_positive_nm = 0;
  float friction_negative_nm = 0;
  float friction_blend_turns_s = 0.01f;
  // 外环结构及串联增益。增益为零时需先配置再启动对应闭环。
  std::uint32_t outer_loop_mode = kOuterLoopCascade;
  float cascade_position_kp = 0;  // 位置误差到速度修正的增益，单位 s⁻¹。
  float velocity_kp = 0;          // 速度比例增益，单位 N·m/(turn/s)。
  float velocity_ki = 0;          // 速度积分增益，单位 N·m/turn。
  // 串联速度积分上限 N·m；0 表示沿用力矩上限，正值时与力矩上限取小。
  float velocity_integral_limit_nm = 0;
  // CAN 模式开关：0=经典 CAN 2.0（1 Mbit/s），1=ISO CAN FD+BRS（1M/5M，默认）。
  std::uint32_t can_fd = 1;
};

// 校验字段范围及跨字段约束（ADC 区间、软限位、前馈依赖、PWM 时序）。
// 加载、保存和应用参数前都须通过此检查；true 只表示各约束彼此一致，
// 某个动作能否启动仍由轴状态机按运行条件判断。
bool ConfigValid(const AxisConfig& config);
// 按以 NUL 结尾的键名读取标量并转为 float。未知键返回 false，保留 value 原值。
bool ConfigGet(const AxisConfig& config, const char* key, float& value);
// 按以 NUL 结尾的键名写入标量。改动换相参数会清除换相有效位和齿槽使能位，方向改变还会关闭编码器校正。
// 改动某相零偏会清除该相有效位。字段更新后须校验整份配置，再应用到轴控制器和板层。
// 未知键、越界值、整数项收到小数或直接写入零偏有效位时返回 false，保留原配置。
bool ConfigSet(AxisConfig& config, const char* key, float value);

// 当前 Flash 和传输记录的格式版本。
constexpr std::uint32_t kConfigVersion = 5;
// v5 记录的完整字节数为 20 字节头部、70 个标量和两张 256 点表。
constexpr std::size_t kConfigRecordSize =
    20 + 4 * 70 + 3 * AxisConfig::kTableSize;
// 编码当前版本记录（头部、负载与 CRC），不写入对齐填充和末尾提交双字。
// record 至少 kConfigRecordSize 字节；sequence 由保存流程递增，跨页比较新旧。
void ConfigEncodeRecord(const AxisConfig& config, std::uint8_t* record, std::uint32_t sequence = 0);
// 解码 v1–v5 记录，旧版缺失的字段取默认值。
// size 须等于头部和负载的总长度。
// 头部、长度或 CRC 无效时返回 false，保留 config。
// 若记录有效但配置超出约束，返回 false 并覆盖 config。
bool ConfigDecodeRecord(const std::uint8_t* record, std::size_t size,
                        AxisConfig& config);

// 参数区页大小与可用页数；两页轮流写入，保留上一份有效记录用于掉电恢复。
constexpr std::size_t kConfigPageSize = 2048;
constexpr unsigned kConfigPageCount = 2;

// Flash 回调表。page 从保留区的第一页按 0 编号，offset 以页首为基准、单位为字节。
// program 写入一个对齐双字，最低有效字节写在最低地址。回调返回 false 表示操作失败。
struct ConfigFlashIo {
  void* context;
  bool (*read)(void*, unsigned page, std::size_t offset, void*, std::size_t length);
  bool (*erase)(void*, unsigned page);
  bool (*program)(void*, unsigned page, std::size_t offset, std::uint64_t value);
};

// 读取两页中序号最新且通过校验的 v1、v2 或 v3 记录，须提供有效的 read 回调。
// 两页都不可用时将 config 设为默认值并返回 false。
bool ConfigLoad(const ConfigFlashIo& io, AxisConfig& config);
// 保存配置并最后写提交双字；已有有效记录时写入另一页，保留该记录。
// 须在前台关桥并暂停采集后调用，且提供有效的 Flash 回调。
// 配置无效或擦写回调失败时返回 false，最后一次写入报错时新记录仍可能有效。
// ConfigLoad 按记录校验结果及序号选出最新有效记录，两页均无有效记录时加载默认值。
bool ConfigSave(const ConfigFlashIo& io, const AxisConfig& config);

}  // namespace phasechord
