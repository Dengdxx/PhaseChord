/** @file g431_io.h
 *  @brief 定义板层采样快照、PWM 配置和功率级控制接口。
 */

#ifndef G431_IO_H
#define G431_IO_H

#include <stdbool.h>
#include <stdint.h>

/* 非运行态冷路径显式留在 Flash，避免被 LTO 展开进快环可执行区；
   快环根入口迁入原生 0x10000000 CCM SRAM（.ccmfunc）；主机测试均不设属性。 */
#if defined(__arm__) && (defined(__clang__) || defined(__GNUC__))
#define PHASECHORD_COLD_FLASH __attribute__((noinline))
#define PHASECHORD_FAST_LOOP_FUNC __attribute__((section(".ccmfunc"), noinline))
#else
#define PHASECHORD_COLD_FLASH
#define PHASECHORD_FAST_LOOP_FUNC
#endif

#ifndef PHASECHORD_PWM_LATCH_NEXT_PEAK
#define PHASECHORD_PWM_LATCH_NEXT_PEAK 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum {
  /* 逻辑相序，按 TIM1 CH1/CH2/CH3 排布；功率桥臂的物理顺序为 C/B/A。 */
  G431_PHASE_A,
  G431_PHASE_B,
  G431_PHASE_C,
  G431_PHASE_COUNT,
  /* TIM2 自由计数频率；板层时间戳、超时和截止点都以该 tick 为单位。 */
  G431_TIM2_HZ = 170000000,
  /* 默认 PWM 与快环采样频率，单位 Hz。 */
  G431_SAMPLE_HZ = 20000,
  /* 每相零偏的平均点数；关桥时 C 相约每毫秒取一点。 */
  G431_ZERO_SAMPLES = 128,
  /* 默认线性窗的闭区间端点，只排除 ADC 两端码。 */
  G431_CURRENT_ADC_MIN_COUNTS = 1,
  G431_CURRENT_ADC_MAX_COUNTS = 4094,
};

typedef struct {
  float offset_counts;    /* 零偏（ADC 码）；仅在 zero_valid 为真时可用。 */
  float amps_per_count;   /* 有符号增益 A/count；负值表示电流方向与码值变化方向相反。 */
  float amps;             /* 相电流（A）；current_valid 为假时置 0。 */
  uint16_t raw;           /* 最近一次读取的 ADC 码，即使无效也保留。 */
  uint16_t zero_samples;  /* 当前批次已累计的合格点数；载入有效标定时记满。 */
  /* A/B 原始码共用同步检查，C 相超龄或采集停摆时撤销有效性。线性窗在换算时检查。 */
  bool raw_valid;
  bool zero_valid;        /* 零偏已采满或由调用方载入有效标定。 */
  bool current_valid;     /* 原始值和零偏有效、原始码在线性窗内，且换算结果有限。 */
} G431_PhaseSample;

typedef enum {
  G431_PWM_LATCH_SAME_VALLEY,
  G431_PWM_LATCH_NEXT_PEAK,
} G431_PwmLatchMode;

typedef struct {
  uint32_t pwm_hz;             /* 只接受 20/30/40 kHz；实际周期由整数 ARR 决定。 */
  uint32_t deadtime_ns;        /* 互补桥臂死区请求值，编码时向上取整到 DTG 档位。 */
  uint32_t
      deadline_margin_ns; /* 提交截止点距锁存边沿的保护余量（另计同步容差），至少
                             500 ns。 */
  float sample_fraction;       /* CCR4 / ARR；在下计数期间采样，取值 0.5–0.99。 */
  float min_duty;              /* 占空比限幅下界；上界为 1 - min_duty。 */
} G431_PwmConfig;

typedef enum {
  G431_FAULT_NONE,
  G431_FAULT_ADC,      /* 同步 A/B 采样缺失、无效、越界或与预期拍不符。 */
  G431_FAULT_SPI,      /* 编码器 SPI 事务失败或未在截止点前完成。 */
  G431_FAULT_ENCODER,  /* SPI 读完，但偶校验失败或磁通密度不足。 */
  G431_FAULT_OVERRUN,  /* 提交超期、截止中断迟到或开桥时序不符。 */
  G431_FAULT_BREAK,    /* TIM1 break，例如 COMP1/COMP3 越限或软件 BG。 */
} G431_Fault;

typedef enum {
  /* 代号从 1 起，0 表示没有待处理的注入请求。 */
  G431_INJECT_MISSING_ADC = 1, /* 本轮不发布 ADC 结果，等截止点检出。 */
  G431_INJECT_MISSING_SPI,     /* 本轮不发布编码器结果，等截止点检出。 */
  G431_INJECT_OVERRUN,         /* 在 ADC ISR 内拖过优先级 0 截止点。 */
  G431_INJECT_BREAK,           /* 用 TIM1 BG 模拟比较器 break。 */
} G431_FaultInjection;

typedef struct {
  uint32_t cycle;         /* 采样拍号；若捕获间隔跨过多拍，则按折算的拍数递增。 */
  uint32_t current_tick;  /* A/B 共享触发沿的 TIM2 捕获值；须检查 current_tick_valid。 */
  uint32_t phase_c_tick;  /* C 相常规转换的启动时刻（TIM2 ticks）；须检查该相的有效位。 */
  uint32_t encoder_tick;  /* 第一帧 CS 拉低时的 TIM2 计数，未补偿传感器延迟；须检查 encoder_valid。 */
  uint32_t pwm_tick;      /* 若本拍提交，新占空比生效区间的中点（TIM2 ticks）；须检查 current_tick_valid。 */
  uint32_t pwm_period_ticks;  /* 一个完整 PWM 周期的 TIM2 tick 数。 */
  float pwm_hz;               /* 由整数 ARR 回算的实际 PWM 频率。 */
  float pwm_dt;               /* 一个 PWM 周期的秒数，等于 1/pwm_hz。 */
  G431_PhaseSample phase[G431_PHASE_COUNT];
  float reconstructed_c_amps;  /* 由 A/B 重建的 C 相电流 -(Ia+Ib)，A/B 均有效时才可信。 */
  float vbus_volts;            /* 板层没有母线电压前端，固件不填充，保持 0。 */
  uint32_t adc_errors;    /* 累计：ADC 校准或启动失败、注入转换错误、C 相常规转换无效。 */
  uint32_t timing_errors; /* 累计：捕获无效或间隔异常、触发到 ISR 末尾跨拍、前台检出停摆。 */
  uint32_t spi_errors;    /* 累计：编码器 SPI 事务失败并复位。 */
  uint32_t parity_errors; /* 累计：编码器帧偶校验失败。 */
  uint32_t magnet_errors; /* 累计：偶校验通过且编码器报告磁通密度不足。 */
  uint32_t isr_cycles;    /* 最近一次走到末尾的 ADC ISR 板层处理耗时（DWT 周期），含抢占、不含入栈。 */
  uint32_t max_isr_cycles;  /* 同口径峰值；重配 PWM 时清零。 */
  uint32_t deadline_margin_ticks; /* 最近一次正常提交写完 CCR 后距锁存边沿的
                                     TIM1 ticks。 */
  uint32_t min_deadline_margin_ticks;  /* 同口径最小值；重配 PWM 时两项余量均清零。 */
  uint32_t overruns;      /* 累计：首个锁存故障为 OVERRUN 的次数。 */
  G431_Fault fault;       /* 锁存的首个故障；为 NONE 时，下列现场字段不表示当前故障。 */
  uint32_t fault_cycle;   /* 关联拍号；关桥状态下的 break 记当前采样拍号。 */
  uint32_t fault_tick;    /* 软件锁存时的 TIM2 计数，不是触发或实际关断时刻。 */
  uint16_t fault_raw_a;   /* 锁存时快照中的 A 相原始码，未必有效或与故障同拍。 */
  uint16_t fault_raw_b;   /* 同上，B 相。 */
  uint16_t fault_encoder_raw;  /* 同上，编码器单圈计数。 */
  uint16_t encoder_raw;   /* 最近一次解码的单圈计数（MT6816，14 位），无效时也保留。 */
  bool current_tick_valid; /* 有 CC1 捕获且无 overcapture；不代表相电流有效。 */
  bool reconstructed_c_valid;  /* A/B 电流均有效，reconstructed_c_amps 才可用。 */
  bool vbus_valid;        /* 固件不填充，恒为 false。 */
  /* SPI 成功、偶校验通过、磁通密度充足。检出触发间隔达到 3 拍时作废；同步捕获另查 current_tick_valid。 */
  bool encoder_valid;
  bool encoder_parity_ok; /* 两帧事务成功且拼接后的状态字通过偶校验。 */
  bool encoder_no_magnet; /* 状态字的磁通密度不足标志；仅在偶校验通过时可信。 */
  bool encoder_spi_ok;    /* 两帧 SPI 事务均完成且无错误。 */
  bool zero_active;       /* 零偏采集中；禁止开桥及重配采样窗或零偏。 */
  bool running;     /* 已收到 ADC 注入中断，且尚未暂停或由 Poll 判定停摆。 */
  bool pwm_armed;   /* 已接受开桥请求，等待谷底使能 MOE。 */
  bool pwm_enabled; /* GetSnapshot 时按 TIM1 MOE 现场读取。 */
  bool
      encoder_prefetched; /* 编码器结果由上一拍预取；时间戳仍是首帧实际片选时刻。
                           */
} G431_Snapshot;

/* 推流投影；时刻和周期均为 TIM2 ticks，有效性规则与 G431_Snapshot 相同。 */
typedef struct {
  uint32_t current_tick;
  uint32_t pwm_period_ticks;
  G431_Fault fault;
  bool current_tick_valid;
  bool encoder_valid;
  bool running;
  bool pwm_enabled;
} G431_StreamSnapshot;

/* 请求投影；时间与有效位须和同一控制锁内的轴状态一起使用。 */
typedef struct {
  uint32_t current_tick;
  uint32_t pwm_period_ticks;
  G431_Fault fault;
  bool current_tick_valid;
  bool encoder_valid;
  bool current_a_valid;
  bool current_b_valid;
  bool running;
  bool pwm_armed;
  bool pwm_enabled;
  bool zero_active;
} G431_RequestSnapshot;

typedef struct {
  G431_Fault fault;
  bool stale;
  bool zero_active;
} G431_PollStatus;

/* 启动板层采集，保持六路 PWM 输出为低。
   在 CubeMX 外设初始化完成后从前台调用；已启动时直接返回 true。
   时序无效或 ADC 校准、启动失败时返回 false，采集仍视为未启动。 */
bool G431_IO_Start(void);
/* 维护采集与校零超时，返回当前板层状态。前台须持有控制锁；
   3 个 PWM 周期未处理注入结果时作废测量。需要现场详情时在同一锁内取快照。 */
G431_PollStatus G431_IO_Poll(void);
/* 从前台读取最近一拍的采样序号，用于判断复制多个对象时是否经过了采样中断。 */
uint32_t G431_IO_SampleCycle(void);
/* 从前台复制板层快照。sample 须指向可写、4 字节对齐的 G431_Snapshot。
   测量取自最近一次已处理的采集，故障和开桥状态在拷贝末尾补读；使用测量前须检查相应有效位和时间戳。 */
void G431_IO_GetSnapshot(G431_Snapshot *sample);
/* 从前台读取推流所用的板层字段；sample 须指向可写的 G431_StreamSnapshot。
   采样跨拍时重读，故障和真实 MOE 在末尾的短临界区内补读；与轴状态一起使用时，
   调用方仍须用 G431_IO_SampleCycle 排除两次读取之间的采样中断。 */
void G431_IO_GetStreamSnapshot(G431_StreamSnapshot* sample);
/* 读取前台请求所需的 20 B 板层投影。
   调用方须持有控制锁，并提供可写的 sample；锁须覆盖请求提交和轴状态读取。
   故障和真实 MOE 在短临界区内补读；采样是否有效由对应标志报告。
   采集过期仍须由调用方按 current_tick 与 pwm_period_ticks 判断。 */
void G431_IO_GetRequestSnapshot(G431_RequestSnapshot* sample);
/* 重配载波、采样点与死区。已暂停时保持暂停，否则自动恢复采集。
   从前台调用，config 须非空，且板层已启动、输出关闭、未采集零偏；状态或时序不满足时返回 false。 */
bool G431_IO_ConfigurePwm(const G431_PwmConfig *config);
/* 读取此构建选定的 CCR 锁存边沿。 */
G431_PwmLatchMode G431_IO_GetPwmLatchMode(void);
/* 读取从采样捕获到 CCR 锁存边沿的 TIM2 ticks；采集配置前为 0。 */
uint32_t G431_IO_GetPwmLatchOffsetTicks(void);
/* 读取从采样捕获到独立提交截止点的 TIM2 ticks；采集配置前为 0。 */
uint32_t G431_IO_GetPwmCutoffOffsetTicks(void);
/* 设置 A/B 相模拟电压的向上越限阈值（ADC 码 1–4094），将 COMP1/COMP3 接入 TIM1 break。
   从前台在启动后且输出关闭时调用；码值越界、状态不符或正在重配时返回 false。
   阈值相同则不重配；重配时若发现比较器已越限，会关桥并尝试锁存 BREAK，仍返回 true。 */
bool G431_IO_ConfigureBreak(uint16_t phase_a_counts, uint16_t phase_b_counts);
/* 请求开桥。受理后的下一拍确认 A/B 和编码器有效，再提交中性比较值。确认锁存后，
   在谷底置 MOE；峰顶锁存构建会再验证一拍中性采集。
   从快环钩子调用。要求已配置 break 且无阻塞原因，A/B 电流与编码器有效、样本
   未满一拍。满足条件时返回 true 表示请求已受理，待谷底置 MOE；否则返回 false。
 */
bool G431_IO_EnableOutputs(void);
/* 从前台查询首个开桥阻塞原因（静态字符串）；无阻塞返回 NULL。
   此查询不检查距上次采样的时间，不保证随后请求开桥成功。 */
const char *G431_IO_OutputBlocker(void);
/* 按是否要求编码器有效查询首个开桥阻塞原因；其余约束同 G431_IO_OutputBlocker。
 */
const char* G431_IO_OutputBlockerFor(bool require_encoder);
/* 在本拍提交窗口内写三相 CCR 预装载值，由选定的更新边沿统一锁存。
   从 G431_IO_OnSample 调用，传入本拍 cycle 和 0–1 的归一化占空比；比较值受
   min_duty 限幅。 不在运行或待提交状态、拍号或捕获不符、参数无效时直接返回
   false； 其余情况下发现 break 或窗口已过时，锁存对应故障并返回 false。 */
bool G431_IO_CommitPwm(uint32_t cycle, float a, float b, float c);
/* 立即关桥，取消待处理的开桥及故障注入请求；不改变已锁存的故障。
   可从前台、控制中断或致命异常处理器调用。 */
void G431_IO_DisableOutputs(void);
/* 读取首个锁存的板层故障；未锁存时返回 G431_FAULT_NONE。 */
G431_Fault G431_IO_GetFault(void);
/* 清除板层故障并恢复 break 中断，不自动开桥。
   从前台调用；要求已启动、输出已关、未在采集零偏、未重配 break、比较器未越限，
   且有未满一拍的窗内同步 A/B 原始码；清除 SPI 或编码器故障还须有效编码器读数。
   若有锁存故障，样本须来自故障之后；条件不满足或清标志后 break 仍有效时返回
   false，不清故障码。 */
bool G431_IO_ClearFault(void);
/* 暂停快环采集并作废测量，供重配或写 Flash；TIM2 仍自由计数。
   从前台调用；未启动、输出未关（含等待开桥）或正在采集零偏时返回 false。已暂停时返回 true。 */
bool G431_IO_Pause(void);
/* 从谷底重启快环采集，丢弃首轮注入结果，保持关桥。
   从前台调用；未启动或未暂停时返回 false。 */
bool G431_IO_Resume(void);
/* 请求注入一次故障，验证关桥路径；软件 break 立即触发，其余由 ADC ISR 消费。
   注入类型无效、未进入 PWM 运行状态或仍有待处理请求时返回 false。 */
bool G431_IO_InjectFault(G431_FaultInjection injection);

/* 请求逐相零偏采集；受理时清除旧零偏及有效位。
   从前台调用并确认实际相电流为零；采集未运行、输出未关或已有请求时返回 false。
   各相独立累计 G431_ZERO_SAMPLES 个连续合格点。0.5 s 超时由 Poll 结束，保留
   已完成相的结果；以各相 zero_valid 判断是否采完。 */
bool G431_IO_RequestZero(void);
/* 从前台取消零偏采集；不恢复旧标定，已采满的相仍有效。 */
void G431_IO_ZeroCancel(void);
/* 设置三相共用的 ADC 码线性窗（含端点），并重新判断现有电流的有效性。
   从前台在输出关闭且未采集零偏时调用；不满足 1 ≤ min < max ≤ 4094 或状态不符时返回 false。 */
bool G431_IO_SetCurrentAdcRange(uint16_t min_counts, uint16_t max_counts);
/* 设置指定相的有符号增益（A/count），并重算电流。
   从前台在输出关闭时调用；相号无效、增益非有限或为 0、输出未关时返回 false。 */
bool G431_IO_SetCurrentGain(unsigned phase, float amps_per_count);
/* 用同一已知电流点的 known_amps（A）和 raw（ADC 码）反算指定相增益。
   从前台在输出关闭且未采集零偏时调用；要求零偏有效、raw 在线性窗内且不等于零偏。
   不满足条件或算得的增益非有限、为 0 时返回 false，不改标定。 */
bool G431_IO_CalibrateCurrentGain(unsigned phase, float known_amps, uint16_t raw);
/* 载入指定相的零偏（ADC 码）和有符号增益（A/count），并重算电流；valid 为真
   时将零偏标记为有效，进度记满。从前台在输出关闭且未采集零偏时调用。零偏须在
   [0,4095] 内，valid 为真时排除端点；增益须有限且非零。条件不符时返回 false。 */
bool G431_IO_SetCurrentCalibration(unsigned phase, float offset_counts, float gain, bool valid);

/* 处理双 ADC 注入采样。ADC1_2_IRQHandler 优先级固定为 1（高于异步编码器 2
   和外环 PendSV 3）。返回 true 表示板层已处理；未启动、已暂停或 ADC1 无 JEOS
   时返回 false， 交回 HAL。 */
bool G431_IO_HandleAdcIrq(void);
/* 检查本拍是否按时提交。由 TIM2_IRQHandler 在优先级 0 调用；只处理已使能的 CC2 事件。 */
void G431_IO_HandleDeadlineIrq(void);
/* 锁存 break 并保持关桥，直到显式清故障。由 TIM1_BRK_TIM15_IRQHandler 在优先级 0 调用。 */
void G431_IO_HandleBreakIrq(void);
/* 验证开桥前的 CCR 锁存。由 TIM1_UP_TIM16_IRQHandler 在优先级 0
 * 调用；只处理已使能的更新事件。 */
void G431_IO_HandleUpdateIrq(void);
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
/* 在已验证的中性峰顶锁存之后，确认谷底并置 MOE。由 TIM2_IRQHandler 在优先级 0
 * 调用。 */
void G431_IO_HandleArmCompareIrq(void);
#endif

/* 在 ADC ISR 内调用的快环钩子，默认弱实现为空；样本可能无效。
   sample
   为借用的板层快照，不得在返回后保留；保护和异步编码器错误仍可关桥并更新故障。
   实现须检查测量有效位，且在本拍截止前完成所需的 PWM 提交。 */
void G431_IO_OnSample(const G431_Snapshot *sample);

/* 在 ADC ISR 内查询本拍是否需要同拍编码器测量。默认允许使用上一拍的预取结果。
 */
bool G431_IO_EncoderNeedsSync(void);
/* 开桥时查询本次输出是否要求编码器有效，板层沿用该条件直至关桥。
   默认返回 true；仅允许无编码器开环状态返回 false。 */
bool G431_IO_RequireEncoder(void);
/* 切换至同拍采集时，先向估计器补交尚未消费的预取结果，不推进伺服或校准。
   调用方提供实际首帧片选时刻和有效位；返回 false
   时本拍位置无效，禁止开桥或提交。 */
bool G431_IO_OnEncoderObservation(uint16_t raw, uint32_t encoder_tick,
                                  bool valid);

#ifdef __cplusplus
}
#endif

#endif
