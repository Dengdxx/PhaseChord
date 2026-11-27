/** @file fast_loop_fixture.c
 *  @brief 用小型 ARM ELF 复现快环 SRAM、独立热调用和诊断探针的链接形态。
 */

#include <stdbool.h>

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
#else
void Control(void) __asm__("_ZNK10phasechord17PositionEstimator7predictEjj");
#endif
#ifdef OUTLINED_IN_RAM
RAM_CODE
#else
__attribute__((noinline, used))
#endif
void Control(void) { ++fixture_counter; }
#endif

#ifdef INDIRECT
void (*volatile fixture_callback)(void) = Control;
#endif

RAM_CODE bool G431_IO_CommitPwm(unsigned value) {
  fixture_counter = value + 1;
  return true;
}

#ifdef SAMPLE_IN_FLASH
__attribute__((noinline, used))
#else
RAM_CODE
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

RAM_CODE void G431_IO_HandleAdcIrq(void) { G431_IO_OnSample(); }
