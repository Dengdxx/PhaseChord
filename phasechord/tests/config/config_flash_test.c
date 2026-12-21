/** @file config_flash_test.c
 *  @brief 验证 ConfigFlash 擦写安全门禁、锁配对、读取边界及 NMI 归因判断。
 */

#include "config/config_flash.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "stm32g4xx_hal.h"

FLASH_TypeDef stub_flash;
TIM_TypeDef stub_tim1;
RCC_TypeDef stub_rcc;

static uint32_t primask;
static uint32_t adc_irq_enabled;
static unsigned unlock_calls;
static unsigned lock_calls;
static unsigned erase_calls;
static unsigned program_calls;
static unsigned clear_flag_calls;
static uint32_t last_cleared_flags;
static uint32_t last_erase_page;
static uint32_t last_erase_bank;
static uint32_t last_erase_count;
static uint32_t last_program_addr;
static uint64_t last_program_value;
static HAL_StatusTypeDef next_unlock_status = HAL_OK;
static HAL_StatusTypeDef next_erase_status = HAL_OK;
static HAL_StatusTypeDef next_program_status = HAL_OK;
static HAL_StatusTypeDef next_lock_status = HAL_OK;

uint32_t __get_PRIMASK(void) { return primask; }
void __set_PRIMASK(uint32_t mask) { primask = mask; }
void __disable_irq(void) { primask = 1U; }
void __DSB(void) {}
void __ISB(void) {}

void __HAL_FLASH_DATA_CACHE_DISABLE(void) { FLASH->ACR &= ~FLASH_ACR_DCEN; }
void __HAL_FLASH_DATA_CACHE_RESET(void) {}
void __HAL_FLASH_DATA_CACHE_ENABLE(void) { FLASH->ACR |= FLASH_ACR_DCEN; }

void __HAL_FLASH_CLEAR_FLAG(uint32_t flags) {
  ++clear_flag_calls;
  last_cleared_flags = flags;
}

uint32_t NVIC_GetEnableIRQ(IRQn_Type irq) {
  return irq == ADC1_2_IRQn ? adc_irq_enabled : 0U;
}

HAL_StatusTypeDef HAL_FLASH_Unlock(void) {
  ++unlock_calls;
  return next_unlock_status;
}

HAL_StatusTypeDef HAL_FLASH_Lock(void) {
  ++lock_calls;
  return next_lock_status;
}

HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef* erase,
                                    uint32_t* page_error) {
  ++erase_calls;
  last_erase_bank = erase->Banks;
  last_erase_page = erase->Page;
  last_erase_count = erase->NbPages;
  if (page_error) {
    *page_error = 0xFFFFFFFFU;
  }
  return next_erase_status;
}

HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type_program, uint32_t address,
                                    uint64_t data) {
  assert(type_program == FLASH_TYPEPROGRAM_DOUBLEWORD);
  ++program_calls;
  last_program_addr = address;
  last_program_value = data;
  return next_program_status;
}

static void ResetStubs(void) {
  memset(&stub_flash, 0, sizeof(stub_flash));
  memset(&stub_tim1, 0, sizeof(stub_tim1));
  memset(&stub_rcc, 0, sizeof(stub_rcc));
  primask = 0U;
  adc_irq_enabled = 0U;
  unlock_calls = 0U;
  lock_calls = 0U;
  erase_calls = 0U;
  program_calls = 0U;
  clear_flag_calls = 0U;
  last_cleared_flags = 0U;
  last_erase_page = 0U;
  last_erase_bank = 0U;
  last_erase_count = 0U;
  last_program_addr = 0U;
  last_program_value = 0U;
  next_unlock_status = HAL_OK;
  next_erase_status = HAL_OK;
  next_program_status = HAL_OK;
  next_lock_status = HAL_OK;
}

static void TestWriteGuards(void) {
  /* MOE 非零、TIM1 仍在运行或 ADC 快环中断未屏蔽时，必须直接拒绝且不解锁。 */
  ResetStubs();
  TIM1->BDTR = TIM_BDTR_MOE;
  assert(!ConfigFlash_Erase(NULL, 0U));
  assert(!ConfigFlash_Program(NULL, 0U, 0U, 0x1122334455667788ULL));
  assert(unlock_calls == 0U && erase_calls == 0U && program_calls == 0U);

  ResetStubs();
  TIM1->CR1 = TIM_CR1_CEN;
  assert(!ConfigFlash_Erase(NULL, 0U));
  assert(!ConfigFlash_Program(NULL, 0U, 0U, 0x1122334455667788ULL));
  assert(unlock_calls == 0U && erase_calls == 0U && program_calls == 0U);

  ResetStubs();
  adc_irq_enabled = 1U;
  assert(!ConfigFlash_Erase(NULL, 0U));
  assert(!ConfigFlash_Program(NULL, 0U, 0U, 0x1122334455667788ULL));
  assert(unlock_calls == 0U && erase_calls == 0U && program_calls == 0U);

  /* 页号越界、偏移未按 8 字节对齐或越界时直接拒绝。 */
  ResetStubs();
  assert(!ConfigFlash_Erase(NULL, 2U));
  assert(!ConfigFlash_Program(NULL, 2U, 0U, 1ULL));
  assert(!ConfigFlash_Program(NULL, 0U, 4U, 1ULL));
  assert(!ConfigFlash_Program(NULL, 0U, FLASH_PAGE_SIZE - 4U, 1ULL));
  assert(unlock_calls == 0U && erase_calls == 0U && program_calls == 0U);
}

static void TestEraseAndProgramSuccessAndFailureLock(void) {
  ResetStubs();
  assert(ConfigFlash_Erase(NULL, 1U));
  assert(unlock_calls == 1U && lock_calls == 1U && erase_calls == 1U);
  assert(clear_flag_calls == 1U && last_cleared_flags == FLASH_FLAG_SR_ERRORS);
  assert(last_erase_bank == FLASH_BANK_1 && last_erase_page == 63U &&
         last_erase_count == 1U);

  const uint64_t word = 0x0123456789ABCDEFULL;
  assert(ConfigFlash_Program(NULL, 0U, 16U, word));
  assert(unlock_calls == 2U && lock_calls == 2U && program_calls == 1U);
  assert(last_program_addr == FLASH_BASE + 62U * FLASH_PAGE_SIZE + 16U);
  assert(last_program_value == word);

  /* HAL 擦除或编程失败时必须返回 false，且仍须重新上锁。 */
  ResetStubs();
  next_erase_status = HAL_ERROR;
  assert(!ConfigFlash_Erase(NULL, 0U));
  assert(unlock_calls == 1U && lock_calls == 1U && erase_calls == 1U);

  ResetStubs();
  next_program_status = HAL_ERROR;
  assert(!ConfigFlash_Program(NULL, 0U, 0U, word));
  assert(unlock_calls == 1U && lock_calls == 1U && program_calls == 1U);
}

static void TestReadBoundsAndNmiGuards(void) {
  ResetStubs();
  uint8_t buf[16] = {0};
  assert(!ConfigFlash_Read(NULL, 2U, 0U, buf, 4U));
  assert(!ConfigFlash_Read(NULL, 0U, FLASH_PAGE_SIZE + 1U, buf, 0U));
  assert(!ConfigFlash_Read(NULL, 0U, FLASH_PAGE_SIZE, buf, 1U));
  assert(ConfigFlash_Read(NULL, 0U, FLASH_PAGE_SIZE, buf, 0U));

  /* 不在 SRAM 读取窗口内、无 ECCD 或存在 CSS 时钟故障时，均不得归因于配置页。
   */
  FLASH->ECCR = FLASH_ECCR_ECCD | FLASH_ECCR_ECCIE;
  assert(!ConfigFlash_HandleNmi());
  assert((FLASH->ECCR & FLASH_ECCR_ECCD) != 0U);

  FLASH->ECCR = FLASH_ECCR_ECCIE;
  assert(!ConfigFlash_HandleNmi());

  FLASH->ECCR = FLASH_ECCR_ECCD | FLASH_ECCR_ECCIE;
  RCC->CIFR = RCC_CIFR_CSSF;
  assert(!ConfigFlash_HandleNmi());
}

int main(void) {
  TestWriteGuards();
  TestEraseAndProgramSuccessAndFailureLock();
  TestReadBoundsAndNmiGuards();
  return 0;
}
