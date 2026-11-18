#include "board/config_flash.h"

#include "stm32g4xx_hal.h"

#include <string.h>

enum {
  CONFIG_FIRST_PAGE = 62,
  CONFIG_PAGE_COUNT = 2,
};

static volatile bool read_active;
static volatile bool read_failed;

static uint32_t PageAddress(unsigned page)
{
  return FLASH_BASE + (CONFIG_FIRST_PAGE + page) * FLASH_PAGE_SIZE;
}

static void ClearEcc(uint32_t flag)
{
  FLASH->ECCR = (FLASH->ECCR & FLASH_ECCR_ECCIE) | flag;
}

bool ConfigFlash_HandleNmi(void)
{
  /* ES0431 §2.2.2: a torn erase/program may corrupt the ECC address metadata. */
  if (!read_active || (FLASH->ECCR & FLASH_ECCR_ECCD) == 0 ||
      (RCC->CIFR & RCC_CIFR_CSSF) != 0)
  {
    return false;
  }
  read_failed = true;
  ClearEcc(FLASH_ECCR_ECCD);
  __DSB();
  return true;
}

static __RAM_FUNC __attribute__((noinline)) uint32_t ReadWord(uint32_t address)
{
  const volatile uint32_t *src = (const volatile uint32_t *)(uintptr_t)address;
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  /* Run from SRAM so the guarded access is the only flash read in this span. */
  read_active = true;
  const uint32_t value = *src;
  __DSB();
  __ISB();
  read_active = false;
  __set_PRIMASK(primask);
  return value;
}

bool ConfigFlash_Read(void *context, unsigned page, size_t offset, void *data, size_t length)
{
  (void)context;
  if (page >= CONFIG_PAGE_COUNT || offset > FLASH_PAGE_SIZE ||
      length > FLASH_PAGE_SIZE - offset)
  {
    return false;
  }
  if (length == 0) { return true; }

  uint32_t address = PageAddress(page) + offset;
  uint8_t *dst = data;
  const bool cached = (FLASH->ACR & FLASH_ACR_DCEN) != 0;
  if (cached) { __HAL_FLASH_DATA_CACHE_DISABLE(); }

  ClearEcc(FLASH_ECCR_ECCC);
  read_failed = false;
  while (length != 0)
  {
    const uint32_t value = ReadWord(address & ~3u);
    if (read_failed) { break; }
    /* Release the ECC latch before reading the next word. */
    if ((FLASH->ECCR & FLASH_ECCR_ECCC) != 0) { ClearEcc(FLASH_ECCR_ECCC); }
    const size_t start = address & 3u;
    const size_t count = length < sizeof(value) - start ? length : sizeof(value) - start;
    memcpy(dst, (const uint8_t *)&value + start, count);
    dst += count;
    address += count;
    length -= count;
  }

  if (read_failed)
  {
    /* Move the flash data buffer off the failing line before a later read. */
    (void)*(const volatile uint32_t *)(uintptr_t)FLASH_BASE;
  }
  if (cached)
  {
    __HAL_FLASH_DATA_CACHE_RESET();
    __HAL_FLASH_DATA_CACHE_ENABLE();
  }
  return !read_failed;
}

static bool UnlockForWrite(unsigned page)
{
  if (page >= CONFIG_PAGE_COUNT || (TIM1->BDTR & TIM_BDTR_MOE) != 0 ||
      HAL_FLASH_Unlock() != HAL_OK)
  {
    return false;
  }
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_SR_ERRORS);
  return true;
}

bool ConfigFlash_Erase(void *context, unsigned page)
{
  (void)context;
  if (!UnlockForWrite(page)) { return false; }

  FLASH_EraseInitTypeDef erase = {
    .TypeErase = FLASH_TYPEERASE_PAGES,
    .Banks = FLASH_BANK_1,
    .Page = CONFIG_FIRST_PAGE + page,
    .NbPages = 1,
  };
  uint32_t page_error;
  const HAL_StatusTypeDef result = HAL_FLASHEx_Erase(&erase, &page_error);
  const HAL_StatusTypeDef locked = HAL_FLASH_Lock();
  return result == HAL_OK && locked == HAL_OK;
}

bool ConfigFlash_Program(void *context, unsigned page, size_t offset, uint64_t value)
{
  (void)context;
  if (offset > FLASH_PAGE_SIZE - 8 || (offset & 7u) != 0 || !UnlockForWrite(page))
  {
    return false;
  }
  const HAL_StatusTypeDef result = HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,
                                                   PageAddress(page) + offset, value);
  const HAL_StatusTypeDef locked = HAL_FLASH_Lock();
  return result == HAL_OK && locked == HAL_OK;
}
