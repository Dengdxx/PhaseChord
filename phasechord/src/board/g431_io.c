/** @file g431_io.c
 *  @brief 驱动 STM32G431 的电流和编码器采样、PWM 更新与硬件保护。
 */

#include "g431_io.h"

#include <math.h>

#include "adc.h"
#include "control_profile.h"
#include "critical.h"
#include "encoder_spi.h"
#include "measurement.h"
#include "pwm_timing.h"

enum {
  /* 关桥时 C 相约每毫秒调度一次；后续采样检查到旧值已满 2 ms 时使其失效。 */
  PHASE_C_MAX_AGE_TICKS = 2 * (G431_TIM2_HZ / 1000),
  /* 128 个 C 相样本约需 128 ms；0.5 s 给无效样本后的整批重采留余量。 */
  ZERO_TIMEOUT_TICKS = G431_TIM2_HZ / 2,
  /* 更换 DAC/COMP 阈值后等 25 µs，再恢复 break 路由。 */
  BREAK_SETTLE_TICKS = 25 * (G431_TIM2_HZ / 1000000),
  /* 停止或重建载波后，为在途 ADC 转换预留 2 µs。 */
  ADC_DRAIN_TICKS = 2 * (G431_TIM2_HZ / 1000000),
};

/* 两组状态位均写 1 清除。 */
#define ADC_INJECTED_FLAGS (ADC_ISR_JEOC | ADC_ISR_JEOS | ADC_ISR_JQOVF)
#define ADC_REGULAR_FLAGS (ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR)
#define BREAK_FLAGS (TIM_SR_BIF | TIM_SR_SBIF | TIM_SR_B2IF)
#define PWM_CHANNELS (TIM_CCER_CC1E | TIM_CCER_CC1NE | TIM_CCER_CC2E | \
                      TIM_CCER_CC2NE | TIM_CCER_CC3E | TIM_CCER_CC3NE)

typedef enum {
  PWM_OFF,   /* MOE/AOE 已清，六路输出为低。 */
  PWM_ARMED, /* 已受理开桥请求，等下一拍采样后写入中性值。 */
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
  PWM_WAIT_PEAK, /* 首拍中性值已提交，等峰顶更新确认锁存。 */
#endif
  PWM_WAIT_BOTTOM, /* 等谷底安全置 MOE。 */
  PWM_ON,          /* 输出使能，每拍在截止点前提交三相占空比。 */
} PwmState;

typedef enum {
  WAIT_ADC,     /* 已排入本拍截止点，等待注入采样。 */
  WAIT_SPI,     /* A/B 采样就绪，等待编码器事务。 */
  WAIT_COMMIT,  /* 数据齐备，等待 OnSample 下发占空比。 */
  COMMITTED,    /* 本拍已写 CCR；下一拍由截止中断推进。 */
} CycleStage;

/* 采样由 ADC ISR 发布，前台通过采样序号检查拷贝是否与中断重叠。
   故障和开桥状态可由保护及编码器中断更新，在拷贝末尾补读。 */
static G431_Snapshot snapshot;
static G431_PwmTiming timing;  /* 启动时设定；此后只在暂停时替换。 */
static G431_CurrentAdcRange current_adc_range = {
  G431_CURRENT_ADC_MIN_COUNTS, G431_CURRENT_ADC_MAX_COUNTS,
};
static uint32_t zero_sum[G431_PHASE_COUNT];  /* ADC ISR 累加；前台开始新一轮采集时在控制锁内清零。 */
static uint32_t zero_start_tick;
static uint32_t last_irq_tick;      /* 最近一次处理注入结果的 ISR 入口附近计数，供 Poll 检测停摆。 */
static uint32_t last_capture_tick;  /* 上一次 CC1 捕获值，用于折算经过的 PWM 周期数。 */
static uint32_t regular_start_tick; /* C 相常规转换的启动计数。 */
#if PHASECHORD_ENCODER_ASYNC
static bool
    encoder_pipeline; /* 上一拍已进入预取模式，缺帧时禁止以同步结果补替。 */
/* 关桥时下一拍预取可能先于本拍开桥请求失败；受理开桥时在同一临界区复核。 */
static volatile G431_Fault prefetch_fault;
#endif
static uint32_t phase_c_divider;    /* 关桥时按此拍数间隔调度 C 相诊断，约 1 kHz。 */
static uint32_t arm_bottom_tick;    /* 预装中性值后预期置 MOE 的谷底计数。 */
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
static volatile bool
    arm_neutral_ready; /* 峰顶之后的中性拍已提交，且快环钩子已返回。 */
#endif
static uint32_t fault_sample_cycle; /* 锁存时的采样拍号，不一定等于故障关联的预期拍号。 */
static volatile uint32_t deadline_capture; /* 截止状态机预期的捕获时刻，由截止中断逐拍递推。 */
static volatile uint32_t deadline_cycle;
static volatile CycleStage stage;   /* 本拍采集/提交阶段，跨中断共享。 */
static volatile PwmState pwm_state;
/* 从受理开桥到实际关桥，编码器保护按这次开桥的模式判定。 */
static volatile bool pwm_requires_encoder;
static volatile G431_Fault first_fault; /* 首个故障；只在空值时写入，保留现场。 */
static volatile G431_FaultInjection injection; /* 前台写入、ADC ISR 消费的一次性请求。 */
static bool break_configuring;      /* 比较器重配期间阻止开桥和重复配置。 */
static bool break_configured;
static uint16_t break_a;
static uint16_t break_b;
static bool started;
static bool paused;
static bool have_capture;      /* 有 CC1 捕获即可作为间隔基准，即使该次发生 overcapture。 */
static bool regular_pending;   /* C 相常规转换已启动，结果尚未读取。 */
static bool
    latest_adc_usable; /* 最近一拍 A/B
                          同步且在线性窗内；开桥前另查零偏和样本年龄。 */
static bool
    latest_usable; /* 最近一拍 A/B 与编码器均有效；闭环和标定开桥前检查。 */
static bool discard_injected = true; /* 启动、恢复或 Poll 检出停摆后丢弃首轮注入。 */

/* 清 AOE 防止后续更新事件自动开桥；保留 break 标志和已锁存的故障。 */
static void StopOutputs(void)
{
  CLEAR_BIT(TIM1->BDTR, TIM_BDTR_MOE | TIM_BDTR_AOE);
  CLEAR_BIT(TIM1->DIER, TIM_DIER_UIE);
  CLEAR_BIT(TIM2->DIER, TIM_DIER_CC2IE);
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
  CLEAR_BIT(TIM2->DIER, TIM_DIER_CC3IE);
  TIM2->SR = ~TIM_SR_CC3IF;
#endif
  pwm_state = PWM_OFF;
  snapshot.pwm_armed = false;
  snapshot.pwm_enabled = false;
  injection = 0;
}

/* 用 PRIMASK 把清 MOE 和取消开桥放在一起，防止更新中断在两者之间重新置 MOE。 */
PHASECHORD_COLD_FLASH void G431_IO_DisableOutputs(void) {
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  StopOutputs();
  __set_PRIMASK(primask);
}

/* 调用方须已用 PRIMASK 屏蔽可屏蔽中断，或正在优先级 0 中断内。
   始终先关桥；首次锁存才保存现场和累计超期。 */
static PHASECHORD_COLD_FLASH void LatchFault(G431_Fault fault, uint32_t cycle) {
  StopOutputs();
  if (first_fault == G431_FAULT_NONE)
  {
    first_fault = fault;
    fault_sample_cycle = snapshot.cycle;
    snapshot.fault = fault;
    snapshot.fault_cycle = cycle;
    snapshot.fault_tick = TIM2->CNT;
    snapshot.fault_raw_a = snapshot.phase[G431_PHASE_A].raw;
    snapshot.fault_raw_b = snapshot.phase[G431_PHASE_B].raw;
    snapshot.fault_encoder_raw = snapshot.encoder_raw;
    snapshot.overruns += fault == G431_FAULT_OVERRUN;
  }
}

void EncoderSpi_OnFault(bool transport, uint32_t cycle) {
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  const G431_Fault fault = transport ? G431_FAULT_SPI : G431_FAULT_ENCODER;
#if PHASECHORD_ENCODER_ASYNC
  prefetch_fault = fault;
#endif
  if (pwm_state != PWM_OFF && pwm_requires_encoder) {
    LatchFault(fault, cycle);
  }
  __set_PRIMASK(primask);
}

/* 连写三个 CCR；调用方须保证三笔写完仍在同一锁存边沿之前。 */
static void WriteCompares(uint32_t a, uint32_t b, uint32_t c)
{
  TIM1->CCR1 = a;
  TIM1->CCR2 = b;
  TIM1->CCR3 = c;
}

static void PrepareCarrier(void)
{
  /* CEN=0 时先按边沿对齐配置。UG 在 DIR 向上、CNT=0 时装载 ARR/CCR 和 REP_CNT，
     随后切到中心对齐模式 1。 */
  TIM1->CR1 = TIM_CR1_ARPE | TIM_CR1_URS;
  CLEAR_BIT(TIM1->CR1, TIM_CR1_DIR);
  TIM1->CNT = 0;
  TIM1->ARR = timing.arr;
  /* RM0440 §29.3.5：常规模式由 UG 装载 RCR=1，从谷底更新。峰顶模式先让
     UG 装载 RCR=0，载波启动后才写入最终的 RCR=1。 */
  TIM1->RCR = PHASECHORD_PWM_LATCH_NEXT_PEAK ? 0 : 1;
  TIM1->CCR4 = timing.sample;
  WriteCompares(timing.arr / 2, timing.arr / 2, timing.arr / 2);
  /* 三对 PWM 引脚已由 MX_TIM1_Init 切到 TIM1 复用；OSSI/OSSR 维持关桥时的低电平。 */
  MODIFY_REG(TIM1->BDTR, TIM_BDTR_DTG | TIM_BDTR_MOE | TIM_BDTR_AOE,
             TIM_BDTR_OSSI | TIM_BDTR_OSSR | timing.deadtime_code);
  SET_BIT(TIM1->CCER, PWM_CHANNELS);
  TIM1->EGR = TIM_EGR_UG;
  SET_BIT(TIM1->CR1, TIM_CR1_CMS_0);
  TIM1->SR = ~TIM_SR_UIF;
}

static inline void StartCarrier(void) {
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
  /* 首次溢出时 REP_CNT=0，触发更新并装载 RCR=1；之后每隔两次边沿在峰顶更新。
     CEN 与 RCR 连写期间不能被中断拖过首次溢出。 */
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  SET_BIT(TIM1->CR1, TIM_CR1_CEN);
  TIM1->RCR = 1;
  __set_PRIMASK(primask);
#else
  SET_BIT(TIM1->CR1, TIM_CR1_CEN);
#endif
}

static void UseTiming(const G431_PwmTiming *settings)
{
  timing = *settings;
  /* C 相诊断按约 1 ms 一组调度，除数由当前 PWM 周期四舍五入得到。 */
  const uint32_t ticks_per_ms = G431_TIM2_HZ / 1000;
  phase_c_divider = (ticks_per_ms + timing.period / 2) / timing.period;
  snapshot.pwm_period_ticks = timing.period;
  snapshot.pwm_hz = (float)G431_TIM2_HZ / (float)timing.period;
  snapshot.pwm_dt = (float)timing.period / (float)G431_TIM2_HZ;
  /* 换时基后旧余量统计失去意义，清零避免误判。 */
  snapshot.deadline_margin_ticks = 0;
  snapshot.min_deadline_margin_ticks = 0;
  snapshot.max_isr_cycles = 0;
}

bool G431_IO_Start(void)
{
  if (started)
  {
    return true;
  }
  G431_IO_DisableOutputs();

  /* 标称初值；死区和采样窗口的实板验证步骤见 docs/hardware-validation.md。 */
  const G431_PwmConfig defaults = {
    .pwm_hz = G431_SAMPLE_HZ,
    .deadtime_ns = 200,
    .deadline_margin_ns = 2000,
    .sample_fraction = 0.9f,
    .min_duty = 0.15f,
  };
  G431_PwmTiming settings;
  if (!G431_PwmMakeTiming(&defaults, &settings))
  {
    return false;
  }
  UseTiming(&settings);

  for (unsigned phase = 0; phase < G431_PHASE_COUNT; ++phase)
  {
    snapshot.phase[phase].amps_per_count = G431_DEFAULT_AMPS_PER_COUNT;
  }

  /* 校准要求没有转换在跑；失败时保持未启动状态，避免后续以未校准 ADC 运行。 */
  if (HAL_ADCEx_Calibration_Start(&hadc1, ADC_SINGLE_ENDED) != HAL_OK ||
      HAL_ADCEx_Calibration_Start(&hadc2, ADC_SINGLE_ENDED) != HAL_OK)
  {
    ++snapshot.adc_errors;
    return false;
  }

  /* DWT 周期计数用于统计 ISR 耗时，不含异常入栈。 */
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CYCCNT = 0;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

  PrepareCarrier();
  /* TRGO2 驱动 ADC1；同一 OC4REF 沿经 TRGO/ITR0 进入 TIM2 CC1，作为采样时间戳。 */
  MODIFY_REG(TIM1->CR2, TIM_CR2_MMS, TIM_TRGO_OC4REF);
  CLEAR_BIT(TIM2->SMCR, TIM_SMCR_TS | TIM_SMCR_SMS);
  MODIFY_REG(TIM2->CCMR1, TIM_CCMR1_CC1S, TIM_CCMR1_CC1S);
  SET_BIT(TIM2->CR1, TIM_CR1_CEN);
  SET_BIT(TIM2->CCER, TIM_CCER_CC1E);
  TIM2->SR = 0;
  EncoderSpi_Init();

  /* 从机先开始监听；只有主机 ADC1 触发 JEOS 中断，避免双注入模式下重复进入。 */
  if (HAL_ADCEx_InjectedStart(&hadc2) != HAL_OK ||
      HAL_ADCEx_InjectedStart_IT(&hadc1) != HAL_OK)
  {
    ++snapshot.adc_errors;
    return false;
  }

  last_irq_tick = TIM2->CNT;
  started = true;
  SET_BIT(TIM1->DIER, TIM_DIER_BIE);
  /* 直接用寄存器启动：HAL_TIM_PWM_Start 会在高级定时器上置 MOE。 */
  StartCarrier();
  return true;
}

/* 以自由运行的 TIM2 计数短暂等待。用于阈值稳定、转换排空和超期注入。 */
static void WaitTicks(uint32_t start, uint32_t ticks)
{
  while (TIM2->CNT - start < ticks)
  {
  }
}

/* 直接读比较器输出：break 可能已关桥而输入仍保持有效，清故障前需据此判断原因是否消失。 */
static bool BreakInputActive(void)
{
  return break_configured && ((COMP1->CSR | COMP3->CSR) & COMP_CSR_VALUE) != 0;
}

/* 模式与高频接口设置在 DAC 通道关闭时写入；比较器由调用方保持关闭。 */
static void ConfigureThresholdDac(DAC_TypeDef *dac, uint16_t counts)
{
  CLEAR_BIT(dac->CR, DAC_CR_EN1 | DAC_CR_TEN1);
  /* MODE1=011：仅内部、无缓冲；HFSEL=10 适配 170 MHz。 */
  MODIFY_REG(dac->MCR, DAC_MCR_MODE1 | DAC_MCR_HFSEL,
             DAC_MCR_MODE1_1 | DAC_MCR_MODE1_0 | DAC_MCR_HFSEL_1);
  dac->DHR12R1 = counts;
  SET_BIT(dac->CR, DAC_CR_EN1);
}

bool G431_IO_ConfigureBreak(uint16_t phase_a_counts, uint16_t phase_b_counts)
{
  if (phase_a_counts == 0 || phase_a_counts >= 4095 ||
      phase_b_counts == 0 || phase_b_counts >= 4095)
  {
    return false;
  }

  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  if (!started || pwm_state != PWM_OFF || break_configuring)
  {
    __set_PRIMASK(primask);
    return false;
  }
  /* 阈值未变时保持现有配置，重复应用配置不会短暂失去 break 保护。 */
  if (break_configured && break_a == phase_a_counts && break_b == phase_b_counts)
  {
    __set_PRIMASK(primask);
    return true;
  }

  /* 暂停旧的 break 路由；DAC 配置和稳定等待不占用 PRIMASK 临界区。 */
  break_configuring = true;
  CLEAR_BIT(TIM1->DIER, TIM_DIER_BIE);
  CLEAR_BIT(TIM1->BDTR, TIM_BDTR_BKE);
  CLEAR_BIT(COMP1->CSR, COMP_CSR_EN);
  CLEAR_BIT(COMP3->CSR, COMP_CSR_EN);
  __set_PRIMASK(primask);

  /* RM0440 表 199/200：PA1/COMP1 用 DAC3_CH1，PA0/COMP3 独立用 DAC1_CH1；
     两路非反相输出都路由到 TIM1 BKIN。 */
  __HAL_RCC_DAC3_CLK_ENABLE();
  __HAL_RCC_DAC1_CLK_ENABLE();
  ConfigureThresholdDac(DAC3, phase_a_counts);
  ConfigureThresholdDac(DAC1, phase_b_counts);
  COMP1->CSR = COMP_CSR_INMSEL_2 | COMP_CSR_EN;
  COMP3->CSR = COMP_CSR_INMSEL_2 | COMP_CSR_INMSEL_0 | COMP_CSR_EN;
  WaitTicks(TIM2->CNT, BREAK_SETTLE_TICKS);

  /* 等待期间 break_configuring 为真，OutputBlocker 会拒绝开桥；这里重新进入短临界区完成路由。 */
  __disable_irq();
  break_a = phase_a_counts;
  break_b = phase_b_counts;
  break_configured = true;
  MODIFY_REG(TIM1->AF1, TIM1_AF1_BKINE | TIM1_AF1_BKCMP1P | TIM1_AF1_BKCMP3P,
             TIM1_AF1_BKCMP1E | TIM1_AF1_BKCMP3E);
  TIM1->SR = ~BREAK_FLAGS;
  SET_BIT(TIM1->BDTR, TIM_BDTR_BKP | TIM_BDTR_BKE);
  if (BreakInputActive())
  {
    LatchFault(G431_FAULT_BREAK, snapshot.cycle);
  }
  else if (first_fault != G431_FAULT_BREAK)
  {
    /* break 配置若遇到已锁存的 BREAK，留待显式清故障后再恢复 BIE。 */
    SET_BIT(TIM1->DIER, TIM_DIER_BIE);
  }
  break_configuring = false;
  __set_PRIMASK(primask);
  return true;
}

/* 调用方须已用 PRIMASK 屏蔽可屏蔽中断；控制锁挡不住优先级 0 的故障和开桥状态更新。 */
static const char* OutputBlocker(bool require_encoder) {
  if (first_fault != G431_FAULT_NONE) { return "board_fault"; }
  if (!started || paused) { return "board_not_running"; }
  if (pwm_state != PWM_OFF) { return "outputs_active"; }
  if (!break_configured || break_configuring) { return "break_not_configured"; }
  if ((TIM1->SR & BREAK_FLAGS) != 0 || BreakInputActive()) { return "break_active"; }
  if (snapshot.zero_active) { return "zero_in_progress"; }
  const bool sample_ok = require_encoder ? latest_usable : latest_adc_usable;
  if (!snapshot.reconstructed_c_valid || !sample_ok) {
    return "board_sample";
  }
  return NULL;
}

const char* G431_IO_OutputBlockerFor(bool require_encoder) {
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  const char* blocker = OutputBlocker(require_encoder);
  __set_PRIMASK(primask);
  return blocker;
}

const char* G431_IO_OutputBlocker(void) {
  return G431_IO_OutputBlockerFor(true);
}

PHASECHORD_COLD_FLASH bool G431_IO_EnableOutputs(void) {
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  /* 本拍样本已过去太久就不再用它开桥；等下一拍新鲜样本再请求。 */
  const bool require_encoder = G431_IO_RequireEncoder();
  bool ready = OutputBlocker(require_encoder) == NULL &&
               TIM2->CNT - snapshot.current_tick < timing.period;
#if PHASECHORD_ENCODER_ASYNC
  if (ready && require_encoder && prefetch_fault != G431_FAULT_NONE) {
    LatchFault(prefetch_fault, snapshot.cycle + 1);
    ready = false;
  }
#endif
  if (ready)
  {
    /* 当前拍已经采样完毕，首个完整控制周期从下一拍开始。 */
    deadline_capture = snapshot.current_tick + timing.period;
    deadline_cycle = snapshot.cycle + 1;
    stage = WAIT_ADC;
    pwm_requires_encoder = require_encoder;
    pwm_state = PWM_ARMED;
    snapshot.pwm_armed = true;
    TIM2->CCR2 = deadline_capture + timing.cutoff_offset;
    TIM2->SR = ~TIM_SR_CC2IF;
    SET_BIT(TIM2->DIER, TIM_DIER_CC2IE);
  }
  __set_PRIMASK(primask);
  return ready;
}

/* 把 0..1 占空比换成比较值；四舍五入后夹到 [duty_min, ARR-duty_min]，保留采样窗与死区余量。 */
static uint32_t DutyCompare(float duty, float arr, uint32_t low, uint32_t high)
{
  uint32_t compare = (uint32_t)(duty * arr + 0.5f);
  if (compare < low)
  {
    compare = low;
  }
  else if (compare > high)
  {
    compare = high;
  }
  return compare;
}

#if PHASECHORD_PWM_LATCH_NEXT_PEAK
static inline uint32_t PeakSlack(void) {
  const bool down = (TIM1->CR1 & TIM_CR1_DIR) != 0;
  return G431_PwmPeakSlack(&timing, TIM1->CNT, down);
}
#endif

/* TIM2 截止点和 TIM1 锁存边沿均须留足三次 CCR 写入，避免跨边沿而分拍生效；
   内联进提交临界区以消除每拍 Flash 远跳并缩短关中断窗口。 */
#if defined(__clang__) || defined(__GNUC__)
static inline __attribute__((always_inline)) bool CommitWindowOpen(void)
#else
static inline bool CommitWindowOpen(void)
#endif
{
  return G431_TickBefore(TIM2->CNT + G431_PWM_WRITE_GUARD_TICKS, TIM2->CCR2) &&
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
         PeakSlack() > timing.edge_guard + G431_PWM_WRITE_GUARD_TICKS;
#else
         (TIM1->CR1 & TIM_CR1_DIR) != 0 &&
         TIM1->CNT > timing.edge_guard + G431_PWM_WRITE_GUARD_TICKS;
#endif
}

/* 提交与采样中断同在原生 CCM SRAM 执行，消除取指等待并与 DMA 隔离总线。 */
PHASECHORD_FAST_LOOP_FUNC bool G431_IO_CommitPwm(uint32_t cycle, float a,
                                                 float b, float c) {
  if (!(a >= 0.0f && a <= 1.0f && b >= 0.0f && b <= 1.0f && c >= 0.0f && c <= 1.0f))
  {
    return false;
  }
  /* 浮点换算放在临界区外，缩短 PRIMASK 区间。 */
  const uint32_t arr = timing.arr;
  const uint32_t low = timing.duty_min;
  const uint32_t high = arr - low;
  const float scale = (float)arr;
  const uint32_t compare_a = DutyCompare(a, scale, low, high);
  const uint32_t compare_b = DutyCompare(b, scale, low, high);
  const uint32_t compare_c = DutyCompare(c, scale, low, high);

  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  bool committed = false;
  if (pwm_state == PWM_ON && stage == WAIT_COMMIT && cycle == deadline_cycle &&
      cycle == snapshot.cycle && G431_CaptureMatches(snapshot.current_tick, deadline_capture))
  {
    /* 硬件 break 可在 PRIMASK 屏蔽中断时直接清 MOE，写 CCR 前仍须检查。 */
    if ((TIM1->BDTR & TIM_BDTR_MOE) == 0 || (TIM1->SR & BREAK_FLAGS) != 0)
    {
      LatchFault(G431_FAULT_BREAK, cycle);
    }
    else if (!CommitWindowOpen())
    {
      LatchFault(G431_FAULT_OVERRUN, cycle);
    }
    else
    {
      /* 写入保护量按三次连续寄存器写入留出，不在三次写入之间插入其他操作。 */
      WriteCompares(compare_a, compare_b, compare_c);
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
      const uint32_t slack = PeakSlack();
#else
      const uint32_t slack = TIM1->CNT;
#endif
      stage = COMMITTED;
      CONTROL_PROFILE_MARK(CONTROL_PROFILE_PWM_COMMITTED);
      snapshot.deadline_margin_ticks = slack;
      if (snapshot.min_deadline_margin_ticks == 0 || slack < snapshot.min_deadline_margin_ticks)
      {
        snapshot.min_deadline_margin_ticks = slack;
      }
      committed = true;
    }
  }
  __set_PRIMASK(primask);
  return committed;
}

PHASECHORD_FAST_LOOP_FUNC void G431_IO_HandleDeadlineIrq(void) {
  if ((TIM2->SR & TIM_SR_CC2IF) == 0 || (TIM2->DIER & TIM_DIER_CC2IE) == 0) {
    return;
  }
  TIM2->SR = ~TIM_SR_CC2IF;
  const uint32_t cutoff = TIM2->CCR2;
  if (TIM2->CNT - cutoff >= timing.period - G431_PWM_WRITE_GUARD_TICKS ||
      (pwm_state == PWM_WAIT_BOTTOM && stage != COMMITTED))
  {
    /* 中断迟到，或已进入开桥等待却仍未完成中性值提交。 */
    LatchFault(G431_FAULT_OVERRUN, deadline_cycle);
  }
  else if (stage != COMMITTED)
  {
    /* 截止时按卡住的阶段区分采样、SPI 和提交故障。 */
    const G431_Fault fault = stage == WAIT_ADC ? G431_FAULT_ADC :
                             stage == WAIT_SPI ? G431_FAULT_SPI : G431_FAULT_OVERRUN;
    LatchFault(fault, deadline_cycle);
  }
  else
  {
    /* 用自由运行的 TIM2 独立排好下一拍截止点，不依赖下一次 TIM1 触发或 ADC/SPI 完成。 */
    deadline_capture += timing.period;
    ++deadline_cycle;
    stage = WAIT_ADC;
    TIM2->CCR2 = cutoff + timing.period;
  }
}

/* 调用方已确认中性比较值锁存及谷底相位，且在优先级 0 或已屏蔽中断。 */
static inline void EnableMainOutput(void) {
  if ((TIM1->SR & BREAK_FLAGS) != 0 || BreakInputActive()) {
    LatchFault(G431_FAULT_BREAK, deadline_cycle);
    return;
  }
  SET_BIT(TIM1->BDTR, TIM_BDTR_MOE);
  /* 置位后立即回读：break 输入可能恰好在写 MOE 的同一拍生效。 */
  if ((TIM1->SR & BREAK_FLAGS) != 0 || (TIM1->BDTR & TIM_BDTR_MOE) == 0) {
    LatchFault(G431_FAULT_BREAK, deadline_cycle);
    return;
  }
  pwm_state = PWM_ON;
  snapshot.pwm_enabled = true;
  snapshot.pwm_armed = false;
}

#if PHASECHORD_PWM_LATCH_NEXT_PEAK
PHASECHORD_COLD_FLASH void G431_IO_HandleArmCompareIrq(void) {
  if ((TIM2->SR & TIM_SR_CC3IF) == 0 || (TIM2->DIER & TIM_DIER_CC3IE) == 0) {
    return;
  }
  CLEAR_BIT(TIM2->DIER, TIM_DIER_CC3IE);
  TIM2->SR = ~TIM_SR_CC3IF;
  const uint32_t now = TIM2->CNT;
  /* CC3 比期望谷底晚一份同步余量，避开相位边界。上一峰顶已锁存中性值，
     且谷底前一拍的 ADC/SPI 已复核；这拍的独立截止点可以已经推进。 */
  if (pwm_state != PWM_WAIT_BOTTOM || !arm_neutral_ready ||
      !snapshot.current_tick_valid ||
      !G431_CaptureMatches(snapshot.current_tick,
                           arm_bottom_tick - timing.sample) ||
      now - arm_bottom_tick > timing.arr / 4 ||
      (TIM1->CR1 & TIM_CR1_DIR) != 0 || TIM1->CNT > timing.arr / 4) {
    LatchFault(G431_FAULT_OVERRUN, deadline_cycle);
    return;
  }
  EnableMainOutput();
}
#endif

void G431_IO_HandleUpdateIrq(void)
{
  if ((TIM1->SR & TIM_SR_UIF) == 0 || (TIM1->DIER & TIM_DIER_UIE) == 0)
  {
    return;
  }

  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  /* UIE 只在开桥时临时打开；进入即关闭，运行期不再走这条路径。 */
  CLEAR_BIT(TIM1->DIER, TIM_DIER_UIE);
  TIM1->SR = ~TIM_SR_UIF;
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
  if (pwm_state == PWM_WAIT_PEAK) {
    const uint32_t now = TIM2->CNT;
    const uint32_t peak = arm_bottom_tick - timing.arr;
    if ((TIM1->CR1 & TIM_CR1_DIR) == 0 ||
        (peak - now > G431_PWM_SYNC_GUARD_TICKS &&
         now - peak > timing.arr / 4)) {
      LatchFault(G431_FAULT_OVERRUN, deadline_cycle);
    } else {
      /* 不在峰顶置 MOE，下一次 ADC 孔径可能紧跟在峰顶之后。 */
      pwm_state = PWM_WAIT_BOTTOM;
    }
  }
#else
  if (pwm_state == PWM_WAIT_BOTTOM)
  {
    /* 确认 UIF 对应刚结束的下计数与预装载传输，而不是更早或更晚的一次更新。 */
    const uint32_t now = TIM2->CNT;
    const uint32_t remaining = arm_bottom_tick - now;
    if (stage != WAIT_ADC || (TIM1->CR1 & TIM_CR1_DIR) != 0 ||
        (remaining > G431_PWM_SYNC_GUARD_TICKS &&
         now - arm_bottom_tick > timing.arr / 4))
    {
      LatchFault(G431_FAULT_OVERRUN, deadline_cycle);
    }
    else
    {
      EnableMainOutput();
    }
  }
#endif
  __set_PRIMASK(primask);
}

void G431_IO_HandleBreakIrq(void)
{
  if ((TIM1->SR & BREAK_FLAGS) != 0)
  {
    /* 比较器持续越限时 BIF 可能保持置位；屏蔽 BIE 防止重复进入。 */
    CLEAR_BIT(TIM1->DIER, TIM_DIER_BIE);
    LatchFault(G431_FAULT_BREAK, pwm_state == PWM_OFF ? snapshot.cycle : deadline_cycle);
  }
}

G431_Fault G431_IO_GetFault(void)
{
  return first_fault;
}

bool G431_IO_ClearFault(void)
{
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  /* 编码器和 SPI 故障须待编码器恢复才允许清除；其余故障无编码器开环也可在新鲜
   * A/B 下恢复。 */
  const bool sample_ok =
      (first_fault == G431_FAULT_ENCODER || first_fault == G431_FAULT_SPI)
          ? latest_usable
          : latest_adc_usable;
  /* 除状态条件外，还要求故障后已有新的采样拍，防止同一现场被反复清除又立即触发。 */
  bool cleared =
      started && pwm_state == PWM_OFF && !snapshot.zero_active &&
      !break_configuring && (TIM1->BDTR & TIM_BDTR_MOE) == 0 &&
      !BreakInputActive() && sample_ok &&
      TIM2->CNT - snapshot.current_tick < timing.period &&
      (first_fault == G431_FAULT_NONE || snapshot.cycle != fault_sample_cycle);
  if (cleared)
  {
    /* 清标志后回读，拒绝清除重新置位的 break 故障。 */
    TIM1->SR = ~BREAK_FLAGS;
    cleared = (TIM1->SR & BREAK_FLAGS) == 0;
  }
  if (cleared)
  {
    first_fault = G431_FAULT_NONE;
    snapshot.fault = G431_FAULT_NONE;
    SET_BIT(TIM1->DIER, TIM_DIER_BIE);
  }
  __set_PRIMASK(primask);
  return cleared;
}

bool G431_IO_InjectFault(G431_FaultInjection requested)
{
  if (requested < G431_INJECT_MISSING_ADC || requested > G431_INJECT_BREAK)
  {
    return false;
  }
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  /* 非 break 请求只占一个待处理槽，不覆盖尚未消费的请求。 */
  const bool allowed = pwm_state == PWM_ON && injection == 0;
  if (allowed)
  {
    if (requested == G431_INJECT_BREAK)
    {
      /* BG 与比较器事件走同一条硬件关桥路径。 */
      TIM1->EGR = TIM_EGR_BG;
    }
    else
    {
      injection = requested;
    }
  }
  __set_PRIMASK(primask);
  return allowed;
}

/* SPI 错误或采集失效时保留历史单圈计数，仅撤销本次读数的有效性与状态位。 */
static void InvalidateEncoder(void)
{
  snapshot.encoder_spi_ok = false;
  snapshot.encoder_parity_ok = false;
  snapshot.encoder_no_magnet = false;
  snapshot.encoder_valid = false;
  snapshot.encoder_prefetched = false;
}

/* 编码器结果只随 ADC 快照发布，保证前台仍可用采样序号检查一致性。 */
static void ReadEncoder(bool prefetch) {
  EncoderSpi_Frame frame;
  bool prefetched = false;
#if PHASECHORD_ENCODER_ASYNC
  if (encoder_pipeline) {
    if (!snapshot.current_tick_valid ||
        !EncoderSpi_Take(snapshot.cycle, snapshot.current_tick, timing.period,
                         &frame)) {
      EncoderSpi_Cancel();
      InvalidateEncoder();
      return;
    }
    prefetched = true;
    if (!prefetch && frame.valid) {
      /* 先补交上一拍的观测，避免切到同拍读取时估计器跨过两个采样间隔。 */
      if (G431_IO_OnEncoderObservation(frame.raw, frame.tick, true)) {
        EncoderSpi_ReadSynchronous(snapshot.cycle, &frame);
        prefetched = false;
      } else {
        frame.valid = false;
      }
    }
  } else
#else
  (void)prefetch;
#endif
  {
    EncoderSpi_ReadSynchronous(snapshot.cycle, &frame);
  }

  snapshot.encoder_tick = frame.tick;
  if (frame.spi_ok) {
    snapshot.encoder_raw = frame.raw;
  }
  snapshot.encoder_spi_ok = frame.spi_ok;
  snapshot.encoder_parity_ok = frame.parity_ok;
  snapshot.encoder_no_magnet = frame.no_magnet;
  snapshot.encoder_valid = frame.valid;
  snapshot.encoder_prefetched = prefetched;
}

/* 低频 C 相与 A/B 不同步，不能替代由同拍 A/B 重建的电流。 */
static void UpdateReconstructedCurrent(void)
{
  const G431_PhaseSample *a = &snapshot.phase[G431_PHASE_A];
  const G431_PhaseSample *b = &snapshot.phase[G431_PHASE_B];
  snapshot.reconstructed_c_valid = a->current_valid && b->current_valid;
  snapshot.reconstructed_c_amps = snapshot.reconstructed_c_valid ? -a->amps - b->amps : 0.0f;
}

/* 发布一相原始码并重算电流。调用方按采集时序和 ADC 状态判定 raw_valid，换算时再查线性窗。 */
static void PublishPhase(unsigned phase, uint16_t raw, bool valid)
{
  G431_PhaseSample *reading = &snapshot.phase[phase];
  reading->raw = raw;
  reading->raw_valid = valid;
  /* 零偏采集按各相的触发时刻判断是否超时，而非按结果的读取时刻。 */
  const uint32_t sample_tick = phase == G431_PHASE_C ? regular_start_tick : snapshot.current_tick;
  if (snapshot.zero_active && sample_tick - zero_start_tick < ZERO_TIMEOUT_TICKS)
  {
    G431_AccumulateZero(reading, &zero_sum[phase], current_adc_range);
  }
  G431_UpdatePhaseCurrent(reading, current_adc_range);
}

/* 无待取结果时检查旧值是否过期；已启动转换却未读到 EOC 或遇到 OVR 时发布无效值。 */
static PHASECHORD_COLD_FLASH void ReadPhaseC(uint32_t adc_flags) {
  if (!regular_pending)
  {
    G431_PhaseSample *phase_c = &snapshot.phase[G431_PHASE_C];
    if (phase_c->raw_valid &&
        last_irq_tick - snapshot.phase_c_tick >= PHASE_C_MAX_AGE_TICKS)
    {
      phase_c->raw_valid = false;
      G431_UpdatePhaseCurrent(phase_c, current_adc_range);
    }
    return;
  }

  const bool valid = (adc_flags & (ADC_ISR_EOC | ADC_ISR_OVR)) == ADC_ISR_EOC;
  const uint16_t raw = (uint16_t)ADC1->DR;
  ADC1->ISR = ADC_REGULAR_FLAGS;
  snapshot.phase_c_tick = regular_start_tick;
  PublishPhase(G431_PHASE_C, raw, valid);
  snapshot.adc_errors += !valid;
  regular_pending = false;
}

static PHASECHORD_COLD_FLASH void StartPhaseC(void) {
  /* ES0431 §2.5.10：常规转换须避开下次注入触发；只在关桥且距本拍触发未满半周期时调度。 */
  if (pwm_state == PWM_OFF && snapshot.cycle % phase_c_divider == 0 && snapshot.current_tick_valid &&
      TIM2->CNT - snapshot.current_tick < timing.period / 2 &&
      (ADC1->CR & ADC_CR_ADSTART) == 0)
  {
    ADC1->ISR = ADC_REGULAR_FLAGS;
    regular_start_tick = TIM2->CNT;
    LL_ADC_REG_StartConversion(ADC1);
    regular_pending = true;
  }
}

static uint32_t ReadTriggerTick(void)
{
  const uint32_t flags = TIM2->SR;
  const uint32_t tick = TIM2->CCR1;  /* 读 CCR1 会清 CC1IF，必须先读 SR。 */
  TIM2->SR = ~TIM_SR_CC1OF;

  const bool captured = (flags & TIM_SR_CC1IF) != 0;
  snapshot.current_tick = tick;
  snapshot.pwm_tick = G431_PwmMidpoint(&timing, tick);
  snapshot.current_tick_valid = captured && (flags & TIM_SR_CC1OF) == 0;
  uint32_t periods = 1;
  uint32_t elapsed = timing.period;
  if (captured)
  {
    if (have_capture)
    {
      /* 用相邻捕获差四舍五入到实际经过的 PWM 周期数：错过触发时 cycle 仍与时间一致。 */
      elapsed = tick - last_capture_tick;
      if (elapsed != timing.period) {
        periods = elapsed / timing.period +
                  (elapsed % timing.period >= timing.period / 2);
      }
    }
    last_capture_tick = tick;
  }
  have_capture = captured;
  snapshot.timing_errors += !snapshot.current_tick_valid || periods != 1;
  snapshot.cycle += periods != 0 ? periods : 1;
  return elapsed;
}

/* 由 ADC ISR 在发布 A/B 后调用：推进到待确认编码器，或锁存 ADC 故障。
   输出关闭时只更新数据，不参与截止状态机。 */
static void AdcReady(bool pair_valid)
{
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  if (pwm_state != PWM_OFF)
  {
    if (!pair_valid || stage != WAIT_ADC || snapshot.cycle != deadline_cycle ||
        !G431_CaptureMatches(snapshot.current_tick, deadline_capture))
    {
      LatchFault(G431_FAULT_ADC, deadline_cycle);
    }
    else
    {
      stage = WAIT_SPI;
    }
  }
  __set_PRIMASK(primask);
}

/* 开桥等待期间的中性预装载仅执行一次至两拍，留在 Flash 以减小快环热区体积。
   调用方须已在 PRIMASK 临界区内且确认处于开桥等待阶段。 */
static PHASECHORD_COLD_FLASH bool PreloadArmNeutral(void) {
  bool trailing_neutral = false;
  if (CommitWindowOpen()) {
    const uint32_t neutral = timing.arr / 2;
    WriteCompares(neutral, neutral, neutral);
    stage = COMMITTED;
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
    if (pwm_state == PWM_ARMED) {
      arm_bottom_tick = G431_PwmMidpoint(&timing, snapshot.current_tick);
      arm_neutral_ready = false;
      pwm_state = PWM_WAIT_PEAK;
      TIM2->CCR3 = arm_bottom_tick + G431_PWM_SYNC_GUARD_TICKS;
      TIM2->SR = ~TIM_SR_CC3IF;
      SET_BIT(TIM2->DIER, TIM_DIER_CC3IE);
      TIM1->SR = ~TIM_SR_UIF;
      SET_BIT(TIM1->DIER, TIM_DIER_UIE);
    } else {
      trailing_neutral = true;
    }
#else
    arm_bottom_tick = snapshot.current_tick + timing.sample;
    pwm_state = PWM_WAIT_BOTTOM;
    TIM1->SR = ~TIM_SR_UIF;
    SET_BIT(TIM1->DIER, TIM_DIER_UIE);
#endif
  } else {
    LatchFault(G431_FAULT_OVERRUN, deadline_cycle);
  }
  return trailing_neutral;
}

/* 编码器完成后推进状态机：开桥等待期间预装中性值，运行期进入 WAIT_COMMIT。
   预装同样受提交窗口约束，写不完就按 OVERRUN 关桥。 */
static bool EncoderReady(void) {
  bool trailing_neutral = false;
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  if (pwm_state != PWM_OFF && stage == WAIT_SPI)
  {
    if (!snapshot.encoder_valid && pwm_requires_encoder) {
      /* SPI 事务成功但角度无效，和 SPI 事务本身失败分开报告。 */
      const G431_Fault fault = snapshot.encoder_spi_ok ? G431_FAULT_ENCODER : G431_FAULT_SPI;
      LatchFault(fault, deadline_cycle);
    }
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
    else if (pwm_state != PWM_ON)
#else
    else if (pwm_state == PWM_ARMED)
#endif
    {
      trailing_neutral = PreloadArmNeutral();
    } else {
      stage = WAIT_COMMIT;
    }
  }
  __set_PRIMASK(primask);
  return trailing_neutral;
}

/* 发布电流和本拍编码器结果，在进入快环前启动下一拍预取。
   优先级 0 可随时关桥；阶段转换在短 PRIMASK 区内复查状态。保留独立原生 CCM
   入口， 避免链接优化将采样路径内联回 Flash。 */
PHASECHORD_FAST_LOOP_FUNC bool G431_IO_HandleAdcIrq(void) {
  const uint32_t start_cycles = DWT->CYCCNT;
  const uint32_t flags_a = ADC1->ISR;
  /* 非 JEOS 来源交回 HAL；已暂停时也不能推进状态机。 */
  if (!started || paused || (flags_a & ADC_ISR_JEOS) == 0)
  {
    return false;
  }

  const uint32_t flags_b = ADC2->ISR;
  /* 先保存两路注入状态和结果，再清标志；后面用保存的 JEOS/JQOVF 判定有效性。 */
  const uint16_t raw_a = (uint16_t)ADC1->JDR1;
  const uint16_t raw_b = (uint16_t)ADC2->JDR1;
  ADC1->ISR = ADC_INJECTED_FLAGS;
  ADC2->ISR = ADC_INJECTED_FLAGS;

  const G431_FaultInjection request = injection;
  injection = 0;
  if (request == G431_INJECT_MISSING_ADC)
  {
    /* 不发布结果、不推进阶段；截止点已排好，由 TIM2 中断检出 ADC 超时。 */
    return true;
  }

  last_irq_tick = TIM2->CNT;
  snapshot.running = true;

  const uint32_t elapsed = ReadTriggerTick();
  CONTROL_PROFILE_BEGIN(snapshot.cycle, start_cycles);
  const bool adc_ok = (flags_b & ADC_ISR_JEOS) != 0 &&
                      ((flags_a | flags_b) & ADC_ISR_JQOVF) == 0;
  snapshot.adc_errors += !adc_ok;
  /* ES0431 2.5.9：丢弃校准后的首轮注入；恢复采集时同样丢弃首轮，间隔超过 1 ms 的结果也不用。 */
  const bool pair_valid = adc_ok && snapshot.current_tick_valid &&
                          !discard_injected && elapsed <= G431_TIM2_HZ / 1000;
  /* 状态机比发布更严格：还要求周期吻合且两相都在线性窗内。 */
  const bool fresh_pair = pair_valid && G431_CaptureMatches(elapsed, timing.period) &&
                          G431_CurrentAdcInRange(raw_a, current_adc_range) &&
                          G431_CurrentAdcInRange(raw_b, current_adc_range);
  discard_injected = false;

  PublishPhase(G431_PHASE_A, raw_a, pair_valid);
  PublishPhase(G431_PHASE_B, raw_b, pair_valid);
  AdcReady(fresh_pair);
  /* 稳态 PWM_ON 且旧 C 相过期后无需跳转 Flash 读 C
   * 相；关桥时才调度低频常规采样。 */
  if (regular_pending || snapshot.phase[G431_PHASE_C].raw_valid) {
    ReadPhaseC(flags_a);
  }
  if (pwm_state == PWM_OFF) {
    StartPhaseC();
  }
  /* 三相零偏进度不同，A/B/C 都完成后才结束采集。 */
  if (snapshot.zero_active && snapshot.phase[G431_PHASE_A].zero_valid &&
      snapshot.phase[G431_PHASE_B].zero_valid &&
      snapshot.phase[G431_PHASE_C].zero_valid)
  {
    snapshot.zero_active = false;
  }
  UpdateReconstructedCurrent();
  latest_adc_usable = fresh_pair;

  if (request == G431_INJECT_MISSING_SPI)
  {
    /* 模拟本拍缺帧。即使预取已完成，也丢弃结果并由独立截止中断确认 SPI 故障。
     */
#if PHASECHORD_ENCODER_ASYNC
    EncoderSpi_Cancel();
#endif
    InvalidateEncoder();
    latest_usable = false;
    CONTROL_PROFILE_FINISH();
    return true;
  }

#if PHASECHORD_ENCODER_ASYNC
  const bool prefetch = !G431_IO_EncoderNeedsSync();
#else
  const bool prefetch = false;
#endif
  ReadEncoder(prefetch);
  /* 连续性要求：两次触发相隔 3 拍或更久，即使编码器应答正常也不使用角度。 */
  snapshot.encoder_valid = snapshot.encoder_valid && elapsed < 3 * timing.period;
  latest_usable = fresh_pair && snapshot.encoder_valid;
  /* 当前包已结束，下一包尚未启动，此时能取得属于同一时刻的累计计数。 */
  EncoderSpi_Counters encoder_counters;
  EncoderSpi_GetCounters(&encoder_counters);
  snapshot.spi_errors = encoder_counters.spi_errors;
  snapshot.parity_errors = encoder_counters.parity_errors;
  snapshot.magnet_errors = encoder_counters.magnet_errors;
  CONTROL_PROFILE_MARK(CONTROL_PROFILE_SPI_READY);
  const bool trailing_neutral = EncoderReady();

#if PHASECHORD_ENCODER_ASYNC
  /* 上一包已消费或取消，本拍样本及保护检查已完成。下一包从此处与轴计算并行。 */
  encoder_pipeline = prefetch;
  prefetch_fault = G431_FAULT_NONE;
  if (prefetch && snapshot.current_tick_valid) {
    (void)EncoderSpi_Request(snapshot.cycle + 1,
                             snapshot.current_tick + timing.period);
  }
#endif
  if (request == G431_INJECT_OVERRUN)
  {
    /* 拖到本拍锁存边沿，使独立的优先级 0 截止中断抢占并锁存 OVERRUN。 */
    WaitTicks(snapshot.current_tick, timing.latch_offset);
  }

  G431_IO_OnSample(&snapshot);
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
  /* CC3 不能让当前中性拍的钩子看见 MOE 已开，否则它会尝试重复提交。 */
  if (trailing_neutral) {
    arm_neutral_ready = true;
  }
#else
  (void)trailing_neutral;
#endif
  CONTROL_PROFILE_FINISH();
  snapshot.isr_cycles = DWT->CYCCNT - start_cycles;
  if (snapshot.isr_cycles > snapshot.max_isr_cycles)
  {
    snapshot.max_isr_cycles = snapshot.isr_cycles;
  }
  /* 另记触发到 ISR 末尾已跨一拍的情况；它与 CCR 是否按时提交是两个判据。 */
  if (snapshot.current_tick_valid && TIM2->CNT - snapshot.current_tick >= timing.period)
  {
    ++snapshot.timing_errors;
  }
  return true;
}

__weak void G431_IO_OnSample(const G431_Snapshot *sample)
{
  (void)sample;
}

__weak bool G431_IO_EncoderNeedsSync(void) { return false; }

__weak bool G431_IO_RequireEncoder(void) { return true; }

__weak bool G431_IO_OnEncoderObservation(uint16_t raw, uint32_t encoder_tick,
                                         bool valid) {
  (void)raw;
  (void)encoder_tick;
  return valid;
}

/* 把快环视为停摆：清除运行与捕获有效位、编码器和三相电流，但保留零偏与标定参数。 */
static void InvalidateMeasurements(void)
{
#if PHASECHORD_ENCODER_ASYNC
  EncoderSpi_Cancel();
  encoder_pipeline = false;
#endif
  snapshot.running = false;
  snapshot.current_tick_valid = false;
  InvalidateEncoder();
  latest_adc_usable = false;
  latest_usable = false;
  for (unsigned phase = 0; phase < G431_PHASE_COUNT; ++phase)
  {
    snapshot.phase[phase].raw_valid = false;
    G431_UpdatePhaseCurrent(&snapshot.phase[phase], current_adc_range);
  }
  UpdateReconstructedCurrent();
}

bool G431_IO_Pause(void)
{
  const uint32_t previous = G431_ControlLock();
  const bool allowed = started && pwm_state == PWM_OFF && !snapshot.zero_active;
  const bool stopping = allowed && !paused;
  if (stopping)
  {
    paused = true;
    HAL_NVIC_DisableIRQ(ADC1_2_IRQn);
    CLEAR_BIT(TIM1->CR1, TIM_CR1_CEN);
    CLEAR_BIT(TIM2->DIER, TIM_DIER_CC2IE);
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
    CLEAR_BIT(TIM2->DIER, TIM_DIER_CC3IE);
    TIM2->SR = ~TIM_SR_CC3IF;
#endif
    InvalidateMeasurements();
  }
  G431_ControlUnlock(previous);
  if (stopping)
  {
    /* 解锁后等一个已进入的转换结束，避免其完成标志留在恢复后的首拍。 */
    WaitTicks(TIM2->CNT, ADC_DRAIN_TICKS);
  }
  return allowed;
}

bool G431_IO_Resume(void)
{
  if (!started || !paused)
  {
    return false;
  }
#if PHASECHORD_ENCODER_ASYNC
  EncoderSpi_Cancel();
#endif
  PrepareCarrier();
  /* 计数停止期间软件更新可能已改变 OC4REF；先让由此产生的转换结束再清标志。 */
  WaitTicks(TIM2->CNT, ADC_DRAIN_TICKS);
  ADC1->ISR = ADC_INJECTED_FLAGS | ADC_REGULAR_FLAGS;
  ADC2->ISR = ADC_INJECTED_FLAGS;
#if PHASECHORD_PWM_LATCH_NEXT_PEAK
  TIM2->SR = ~(TIM_SR_CC1IF | TIM_SR_CC1OF | TIM_SR_CC2IF | TIM_SR_CC3IF);
#else
  TIM2->SR = ~(TIM_SR_CC1IF | TIM_SR_CC1OF | TIM_SR_CC2IF);
#endif
  HAL_NVIC_ClearPendingIRQ(ADC1_2_IRQn);
  last_irq_tick = TIM2->CNT;
  discard_injected = true;
  have_capture = false;
  regular_pending = false;
  paused = false;
  HAL_NVIC_EnableIRQ(ADC1_2_IRQn);
  StartCarrier();
  return true;
}

bool G431_IO_ConfigurePwm(const G431_PwmConfig *config)
{
  G431_PwmTiming settings;
  if (!G431_PwmMakeTiming(config, &settings))
  {
    return false;
  }

  /* 调用方可能连续应用多项配置；若本来已暂停就保持暂停，由它最后统一 Resume。 */
  const bool was_paused = paused;
  if (!G431_IO_Pause())
  {
    return false;
  }
  UseTiming(&settings);
  return was_paused || G431_IO_Resume();
}

G431_PwmLatchMode G431_IO_GetPwmLatchMode(void) {
  return G431_PwmBuildLatchMode();
}

uint32_t G431_IO_GetPwmLatchOffsetTicks(void) { return timing.latch_offset; }

uint32_t G431_IO_GetPwmCutoffOffsetTicks(void) { return timing.cutoff_offset; }

G431_PollStatus G431_IO_Poll(void) {
  const uint32_t now = TIM2->CNT;
  /* 只有持续三个周期未处理注入结果才作废测量，运行中的提交截止由 TIM2 独立检查。 */
  if (started && !paused && snapshot.running &&
      now - last_irq_tick >= 3 * timing.period) {
    InvalidateMeasurements();
    have_capture = false;
    discard_injected = true;
    ++snapshot.timing_errors;
  }
  if (started && !paused && snapshot.zero_active &&
      now - zero_start_tick >= ZERO_TIMEOUT_TICKS) {
    snapshot.zero_active = false;
  }
  /* 正常轮询只读这些标量，避免复制完整板层和轴快照时推迟 ADC 中断。 */
  return (G431_PollStatus){
      .fault = G431_IO_GetFault(),
      .stale = !snapshot.running || !snapshot.current_tick_valid ||
               now - snapshot.current_tick >= 3U * timing.period,
      .zero_active = snapshot.zero_active,
  };
}

uint32_t G431_IO_SampleCycle(void)
{
  const volatile uint32_t *cycle = &snapshot.cycle;
  return *cycle;
}

void G431_IO_GetSnapshot(G431_Snapshot *sample)
{
  _Static_assert(sizeof(*sample) % sizeof(uint32_t) == 0 &&
                 _Alignof(G431_Snapshot) >= _Alignof(uint32_t), "snapshot requires aligned word copies");
  uint32_t cycle;
  do
  {
    cycle = G431_IO_SampleCycle();
    G431_CopyAligned(sample, &snapshot, sizeof(*sample));

    /* 优先级 0 可在同一拍内更新故障和开桥状态，在短临界区内一起补读。 */
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    sample->overruns = snapshot.overruns;
    sample->fault = snapshot.fault;
    sample->fault_cycle = snapshot.fault_cycle;
    sample->fault_tick = snapshot.fault_tick;
    sample->fault_raw_a = snapshot.fault_raw_a;
    sample->fault_raw_b = snapshot.fault_raw_b;
    sample->fault_encoder_raw = snapshot.fault_encoder_raw;
    sample->pwm_armed = snapshot.pwm_armed;
    /* MOE 是输出的真实状态，直接读寄存器，不依赖软件记账。 */
    sample->pwm_enabled = (TIM1->BDTR & TIM_BDTR_MOE) != 0;
    __set_PRIMASK(primask);
  } while (cycle != G431_IO_SampleCycle());
}

void G431_IO_GetStreamSnapshot(G431_StreamSnapshot* sample) {
  const volatile G431_Snapshot* current = &snapshot;
  uint32_t cycle;
  do {
    cycle = G431_IO_SampleCycle();
    sample->current_tick = current->current_tick;
    sample->pwm_period_ticks = current->pwm_period_ticks;
    sample->current_tick_valid = current->current_tick_valid;
    sample->encoder_valid = current->encoder_valid;
    sample->running = current->running;

    /* 优先级 0 可在同一拍内关桥；故障和真实输出状态仍须一起补读。 */
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    sample->fault = snapshot.fault;
    sample->pwm_enabled = (TIM1->BDTR & TIM_BDTR_MOE) != 0;
    __set_PRIMASK(primask);
  } while (cycle != G431_IO_SampleCycle());
}

void G431_IO_GetRequestSnapshot(G431_RequestSnapshot* sample) {
  _Static_assert(sizeof(*sample) == 20,
                 "request snapshot must remain 20 bytes");
  const volatile G431_Snapshot* current = &snapshot;
  sample->current_tick = current->current_tick;
  sample->pwm_period_ticks = current->pwm_period_ticks;
  sample->current_tick_valid = current->current_tick_valid;
  sample->encoder_valid = current->encoder_valid;
  sample->current_a_valid = current->phase[0].current_valid;
  sample->current_b_valid = current->phase[1].current_valid;
  sample->running = current->running;
  sample->zero_active = current->zero_active;

  /* 控制锁固定采样拍，优先级 0 的故障和输出状态仍须一起补读。 */
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  sample->fault = snapshot.fault;
  sample->pwm_armed = snapshot.pwm_armed;
  sample->pwm_enabled = (TIM1->BDTR & TIM_BDTR_MOE) != 0;
  __set_PRIMASK(primask);
}

bool G431_IO_RequestZero(void)
{
  const uint32_t previous = G431_ControlLock();
  const bool allowed = snapshot.running && !snapshot.zero_active && pwm_state == PWM_OFF;
  if (allowed)
  {
    zero_start_tick = TIM2->CNT;
    /* 重新开始采集：三相累加器、旧零偏和进度一起清零，之后由 ADC ISR 逐点累计。 */
    for (unsigned phase = 0; phase < G431_PHASE_COUNT; ++phase)
    {
      zero_sum[phase] = 0;
      snapshot.phase[phase].zero_valid = false;
      snapshot.phase[phase].zero_samples = 0;
      snapshot.phase[phase].offset_counts = 0.0f;
      G431_UpdatePhaseCurrent(&snapshot.phase[phase], current_adc_range);
    }
    UpdateReconstructedCurrent();
    snapshot.zero_active = true;
  }
  G431_ControlUnlock(previous);
  return allowed;
}

void G431_IO_ZeroCancel(void)
{
  const uint32_t previous = G431_ControlLock();
  snapshot.zero_active = false;
  G431_ControlUnlock(previous);
}

bool G431_IO_SetCurrentAdcRange(uint16_t min_counts, uint16_t max_counts)
{
  if (min_counts < G431_CURRENT_ADC_MIN_COUNTS || max_counts > G431_CURRENT_ADC_MAX_COUNTS ||
      min_counts >= max_counts)
  {
    return false;
  }

  const uint32_t previous = G431_ControlLock();
  const bool allowed = pwm_state == PWM_OFF && !snapshot.zero_active;
  if (allowed)
  {
    current_adc_range = (G431_CurrentAdcRange){min_counts, max_counts};
    for (unsigned phase = 0; phase < G431_PHASE_COUNT; ++phase)
    {
      G431_UpdatePhaseCurrent(&snapshot.phase[phase], current_adc_range);
    }
    UpdateReconstructedCurrent();
    /* 收紧线性窗后，旧样本也须满足新窗才能用于开桥或清故障。 */
    const bool in_range =
        G431_CurrentAdcInRange(snapshot.phase[G431_PHASE_A].raw,
                               current_adc_range) &&
        G431_CurrentAdcInRange(snapshot.phase[G431_PHASE_B].raw,
                               current_adc_range);
    latest_adc_usable = latest_adc_usable && in_range;
    latest_usable = latest_usable && in_range;
  }
  G431_ControlUnlock(previous);
  return allowed;
}

bool G431_IO_SetCurrentGain(unsigned phase, float amps_per_count)
{
  if (phase >= G431_PHASE_COUNT)
  {
    return false;
  }
  const uint32_t previous = G431_ControlLock();
  const bool updated = pwm_state == PWM_OFF &&
                       G431_UpdatePhaseGain(&snapshot.phase[phase], amps_per_count, current_adc_range);
  UpdateReconstructedCurrent();
  G431_ControlUnlock(previous);
  return updated;
}

bool G431_IO_CalibrateCurrentGain(unsigned phase, float known_amps, uint16_t raw)
{
  if (phase >= G431_PHASE_COUNT)
  {
    return false;
  }
  const uint32_t previous = G431_ControlLock();
  const bool updated = pwm_state == PWM_OFF && !snapshot.zero_active &&
                       G431_CalibratePhaseGain(&snapshot.phase[phase], known_amps, raw, current_adc_range);
  UpdateReconstructedCurrent();
  G431_ControlUnlock(previous);
  return updated;
}

bool G431_IO_SetCurrentCalibration(unsigned phase, float offset_counts, float gain, bool valid)
{
  if (phase >= G431_PHASE_COUNT || !(offset_counts >= 0.0f && offset_counts <= 4095.0f) ||
      (valid && !(offset_counts > 0.0f && offset_counts < 4095.0f)) || !isfinite(gain) || gain == 0.0f)
  {
    return false;
  }

  const uint32_t previous = G431_ControlLock();
  const bool allowed = pwm_state == PWM_OFF && !snapshot.zero_active;
  if (allowed)
  {
    G431_PhaseSample *sample = &snapshot.phase[phase];
    sample->offset_counts = offset_counts;
    sample->amps_per_count = gain;
    /* valid 的零偏视为已完成 128 点采集，使样本计数与 zero_valid 一致。 */
    sample->zero_samples = valid ? G431_ZERO_SAMPLES : 0;
    sample->zero_valid = valid;
    G431_UpdatePhaseCurrent(sample, current_adc_range);
    UpdateReconstructedCurrent();
  }
  G431_ControlUnlock(previous);
  return allowed;
}
