/** @file fast_loop_fixture.c
 *  @brief 用小型 ARM ELF 复现快环原生 CCM、独立热调用和诊断探针的链接形态。
 */

#include <stdbool.h>

#define CCM_CODE __attribute__((section(".ccmfunc"), noinline, used))
#define RAM_CODE __attribute__((section(".RamFunc"), noinline, used))

volatile unsigned fixture_counter;
#ifdef DIAGNOSTIC
const char fixture_build_type[] = "Release-diagnostic";
#else
const char fixture_build_type[] = "Release";
#endif

#ifdef PROBE
volatile unsigned phasechord_timing_probe;
#endif

#if defined(OUTLINED) || defined(UNREACHABLE_OUTLINED) || defined(INDIRECT)
#if OUTLINED == 2
void Control(void) __asm__(
    "_ZN10phasechord5Servo11StepCurrentERKNS_17ServoCurrentInputEf");
#elif OUTLINED == 3
void Control(void) __asm__(
    "_ZN10phasechord14AxisController4StepERK13G431_Snapshot");
#elif OUTLINED == 4
void Control(void) __asm__("HardwareSinCos");
#elif OUTLINED == 5
void Control(void) __asm__(
    "_ZN10phasechord14AxisController19UpdateCurrentLimitsEv");
#elif OUTLINED == 6
void Control(void) __asm__(
    "_ZN10phasechord24CoggingCurrentFromCountsERKSt5arrayIsLm256EEff");
#elif OUTLINED == 7
void Control(void) __asm__("_ZN10phasechord13ToneGenerator4StepEv");
#elif OUTLINED == 8
void Control(void) __asm__("_ZN10phasechord17PositionEstimator6updateEtjb");
#elif OUTLINED == 9
void Control(void) __asm__("CommitWindowOpen");
#elif OUTLINED == 10
void Control(void) __asm__("_ZN10phasechord17AudioStreamPlayer4StepEv");
#else
void Control(void) __asm__("_ZNK10phasechord17PositionEstimator7predictEjj");
#endif
#ifdef OUTLINED_IN_RAM
CCM_CODE
#else
__attribute__((noinline, used))
#endif
void Control(void) { ++fixture_counter; }
#endif

#ifdef INDIRECT
void (*volatile fixture_callback)(void) = Control;
#endif

CCM_CODE bool G431_IO_CommitPwm(unsigned value) {
  fixture_counter = value + 1;
  return true;
}

#ifdef SAMPLE_IN_FLASH
__attribute__((noinline, used))
#elif defined(SAMPLE_IN_SRAM)
RAM_CODE
#else
CCM_CODE
#endif
void G431_IO_OnSample(void) {
#ifdef OUTLINED
  Control();
#endif
#ifdef INDIRECT
  fixture_callback();
#endif
#ifndef MISSING_EDGE
  (void)G431_IO_CommitPwm(fixture_counter);
#else
  ++fixture_counter;
#endif
}

CCM_CODE void G431_IO_HandleAdcIrq(void) { G431_IO_OnSample(); }

#if defined(ADC_VIA_FLASH) || defined(ADC_VECTOR_BYPASS)
__attribute__((noinline, used)) void FixtureFlashBridge(void) {
  G431_IO_HandleAdcIrq();
}
#endif

#ifdef ADC_IN_FLASH
__attribute__((noinline, used))
#else
CCM_CODE
#endif
void ADC1_2_IRQHandler(void) {
#if defined(MISSING_ADC_EDGE)
  ++fixture_counter;
#elif defined(ADC_VIA_FLASH)
  FixtureFlashBridge();
#else
  G431_IO_HandleAdcIrq();
#endif
}

#ifdef TIM2_DEADLINE_IN_FLASH
__attribute__((noinline, used))
#else
CCM_CODE
#endif
void G431_IO_HandleDeadlineIrq(void) {
  ++fixture_counter;
}

#if defined(TIM2_VIA_FLASH) || defined(TIM2_VECTOR_BYPASS)
__attribute__((noinline, used)) void FixtureTim2FlashBridge(void) {
  G431_IO_HandleDeadlineIrq();
}
#endif

#ifdef TIM2_IN_FLASH
__attribute__((noinline, used))
#else
CCM_CODE
#endif
void TIM2_IRQHandler(void) {
#if defined(MISSING_TIM2_EDGE)
  ++fixture_counter;
#elif defined(TIM2_VIA_FLASH)
  FixtureTim2FlashBridge();
#else
  G431_IO_HandleDeadlineIrq();
#endif
}

#ifdef ENCODER_CHAIN_IN_FLASH
__attribute__((noinline, used))
#else
CCM_CODE
#endif
void EncoderSpi_HandleChainIrq(void) {
  ++fixture_counter;
}

#if defined(ENCODER_VIA_FLASH) || defined(ENCODER_VECTOR_BYPASS)
__attribute__((noinline, used)) void FixtureEncoderFlashBridge(void) {
  EncoderSpi_HandleChainIrq();
}
#endif

#ifdef ENCODER_IN_FLASH
__attribute__((noinline, used))
#else
CCM_CODE
#endif
void DMA2_Channel5_IRQHandler(void) {
#if defined(MISSING_ENCODER_EDGE)
  ++fixture_counter;
#elif defined(ENCODER_VIA_FLASH)
  FixtureEncoderFlashBridge();
#else
  EncoderSpi_HandleChainIrq();
#endif
}

typedef void (*VectorEntry)(void);
enum {
  ADC_VECTOR_INDEX = 16 + 18,
  TIM2_VECTOR_INDEX = 16 + 28,
  ENCODER_VECTOR_INDEX = 16 + 60,
};
__attribute__((used, section(".isr_vector")))
const VectorEntry fixture_vectors[ENCODER_VECTOR_INDEX + 1] = {
#ifdef ADC_VECTOR_BYPASS
    [ADC_VECTOR_INDEX] = FixtureFlashBridge,
#else
    [ADC_VECTOR_INDEX] = ADC1_2_IRQHandler,
#endif
#ifdef TIM2_VECTOR_BYPASS
    [TIM2_VECTOR_INDEX] = FixtureTim2FlashBridge,
#else
    [TIM2_VECTOR_INDEX] = TIM2_IRQHandler,
#endif
#ifdef ENCODER_VECTOR_BYPASS
    [ENCODER_VECTOR_INDEX] = FixtureEncoderFlashBridge,
#else
    [ENCODER_VECTOR_INDEX] = DMA2_Channel5_IRQHandler,
#endif
};
