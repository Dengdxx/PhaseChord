/** @file crash_record_g431.c
 *  @brief 实现 STM32G431 的跨复位异常现场保存、复位识别与零栈关桥辅助。
 */

#include <stddef.h>

#include "board/crash_record.h"
#include "board/g431_io.h"
#include "stm32g4xx.h"

_Static_assert(sizeof(CrashRecord) == 128u, "CrashRecord 须保持 128 字节");
_Static_assert(RCC_BASE == 0x40021000UL, "汇编跳板依赖 RCC_BASE");
_Static_assert(offsetof(RCC_TypeDef, APB2ENR) == 0x60U,
               "汇编跳板依赖 RCC->APB2ENR 偏移");
_Static_assert(RCC_APB2ENR_TIM1EN == 0x800UL,
               "汇编跳板依赖 RCC_APB2ENR_TIM1EN");
_Static_assert(TIM1_BASE == 0x40012C00UL, "汇编跳板依赖 TIM1_BASE");
_Static_assert(offsetof(TIM_TypeDef, BDTR) == 0x44U,
               "汇编跳板依赖 TIM1->BDTR 偏移");
_Static_assert((TIM_BDTR_MOE | TIM_BDTR_AOE) == 0xC000UL,
               "汇编跳板依赖 MOE|AOE 掩码");
_Static_assert(RCC_CSR_OBLRSTF == (1UL << 25), "OBLRSTF 位偏移不匹配");
_Static_assert(RCC_CSR_PINRSTF == (1UL << 26), "PINRSTF 位偏移不匹配");
_Static_assert(RCC_CSR_BORRSTF == (1UL << 27), "BORRSTF 位偏移不匹配");
_Static_assert(RCC_CSR_SFTRSTF == (1UL << 28), "SFTRSTF 位偏移不匹配");
_Static_assert(RCC_CSR_IWDGRSTF == (1UL << 29), "IWDGRSTF 位偏移不匹配");
_Static_assert(RCC_CSR_WWDGRSTF == (1UL << 30), "WWDGRSTF 位偏移不匹配");
_Static_assert(RCC_CSR_LPWRRSTF == (1UL << 31), "LPWRRSTF 位偏移不匹配");

extern const char* Axis_BuildRevision(void);
extern const char* Axis_BuildType(void);
extern uint8_t _estack[];

/* 保存在 .noinit SRAM，非断电复位期间不被启动代码清零。 */
static CrashRecord saved_crash __attribute__((section(".noinit"), aligned(4)));
static uint32_t boot_reset_flags;
static bool boot_record_valid;

static uint32_t ReadTim1BdtrIfEnabled(void) {
  if ((RCC->APB2ENR & RCC_APB2ENR_TIM1EN) == 0U) {
    return 0U;
  }
  return TIM1->BDTR;
}

static void CaptureFaultRegs(CrashFaultRegs* regs) {
  regs->cfsr = SCB->CFSR;
  regs->hfsr = SCB->HFSR;
  regs->dfsr = SCB->DFSR;
  regs->mmfar = SCB->MMFAR;
  regs->bfar = SCB->BFAR;
  regs->afsr = SCB->AFSR;
  regs->shcsr = SCB->SHCSR;
}

void CrashRecord_TargetBootInit(void) {
  const uint32_t csr = RCC->CSR;
  SET_BIT(RCC->CSR, RCC_CSR_RMVF);
  SET_BIT(SCB->SHCSR, SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk |
                          SCB_SHCSR_USGFAULTENA_Msk);
  CrashRecord_BootInit(&saved_crash, csr, &boot_reset_flags,
                       &boot_record_valid);
}

uint32_t CrashRecord_DisableTim1Raw(void) {
  if ((RCC->APB2ENR & RCC_APB2ENR_TIM1EN) == 0U) {
    return 0U;
  }
  const uint32_t before = TIM1->BDTR;
  CLEAR_BIT(TIM1->BDTR, TIM_BDTR_MOE | TIM_BDTR_AOE);
  __DSB();
  return before;
}

void CrashRecord_OnCpuFault(uint32_t kind, uint32_t sp, uint32_t exc_return,
                            uint32_t bdtr_before) {
  G431_IO_DisableOutputs();
  const uint32_t bdtr_after = ReadTim1BdtrIfEnabled();
  const bool outputs_disabled =
      (bdtr_after & (TIM_BDTR_MOE | TIM_BDTR_AOE)) == 0U;
  CrashFaultRegs regs;
  CaptureFaultRegs(&regs);

  const uint32_t ram_start = 0x20000000U;
  const uint32_t ram_end = (uint32_t)(uintptr_t)_estack;
  const uint32_t* frame = ((sp & 3U) == 0U && sp >= ram_start &&
                           ram_end >= 32U && sp <= ram_end - 32U)
                              ? (const uint32_t*)(uintptr_t)sp
                              : NULL;
  const uint32_t reset_flags =
      boot_reset_flags | CrashRecord_DecodeRccCsr(RCC->CSR);

  CrashRecord_Store(&saved_crash, (CrashKind)kind, frame, sp, exc_return, 0U,
                    &regs, reset_flags, bdtr_before, bdtr_after,
                    outputs_disabled, Axis_BuildRevision(), Axis_BuildType());
  __DSB();
  for (;;) {
  }
}

void CrashRecord_OnSoftwareFault(CrashKind kind, uint32_t caller_lr,
                                 uint32_t bdtr_before) {
  G431_IO_DisableOutputs();
  const uint32_t bdtr_after = ReadTim1BdtrIfEnabled();
  const bool outputs_disabled =
      (bdtr_after & (TIM_BDTR_MOE | TIM_BDTR_AOE)) == 0U;
  CrashFaultRegs regs;
  CaptureFaultRegs(&regs);
  const uint32_t reset_flags =
      boot_reset_flags | CrashRecord_DecodeRccCsr(RCC->CSR);

  CrashRecord_Store(&saved_crash, kind, NULL, __get_MSP(), 0U, caller_lr, &regs,
                    reset_flags, bdtr_before, bdtr_after, outputs_disabled,
                    Axis_BuildRevision(), Axis_BuildType());
  __DSB();
}

void CrashRecord_GetSnapshot(CrashSnapshot* out) {
  if (!out) {
    return;
  }
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  out->boot_reset_flags = boot_reset_flags;
  out->ram_preserved = CrashRecord_ResetPreservesRam(boot_reset_flags);
  out->valid = boot_record_valid;
  if (boot_record_valid) {
    out->record = saved_crash;
  } else {
    CrashRecord_Clear(&out->record);
  }
  __set_PRIMASK(primask);
}

void CrashRecord_ClearSaved(void) {
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  CrashRecord_Clear(&saved_crash);
  boot_record_valid = false;
  __set_PRIMASK(primask);
}
