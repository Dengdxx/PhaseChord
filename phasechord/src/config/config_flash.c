/** @file config_flash.c
 *  @brief 在 STM32G431 的 Flash 配置页上执行读写和擦除，并处理读故障。
 */

#include "config/config_flash.h"

#include "stm32g4xx_hal.h"

#include <string.h>

enum {
  /* 参数区固定占用第 62、63 页（0x0801F000、0x0801F800），应用链接区止于 124 KiB。 */
  CONFIG_FIRST_PAGE = 62,
  CONFIG_PAGE_COUNT = 2,
};

/* SRAM 读例程用 read_active 标出 Flash 访问窗口；NMI 用 read_failed 报告失败。 */
static volatile bool read_active;
static volatile bool read_failed;

static uint32_t PageAddress(unsigned page)
{
  return FLASH_BASE + (CONFIG_FIRST_PAGE + page) * FLASH_PAGE_SIZE;
}

static void ClearEcc(uint32_t flag)
{
  /* ECCC/ECCD 为写 1 清零；单独保留 ECCIE，避免清状态位时关掉 ECC 中断。 */
  FLASH->ECCR = (FLASH->ECCR & FLASH_ECCR_ECCIE) | flag;
}

bool ConfigFlash_HandleNmi(void)
{
  /* ES0431 §2.2.2：擦写被中断可能使 ECC 地址信息失真。只有发生在本次 SRAM
     读取中的 ECCD 可以归因于配置页；存在时钟安全故障时不能断言来源，交给
     调用方的关桥路径处理。 */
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
  /* 函数在 SRAM 中执行，使这一区间内只有被保护的那次访问会读 Flash；否则取指
     本身也可能触发 ECC 错误，无法判断故障是否来自配置页。保存并恢复 PRIMASK，
     使本函数在已关中断的上下文中也可调用。 */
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
  /* 数据缓存命中不会重新校验 ECC，先关闭以保证逐字读真正访问 Flash；
     读完再复位并重新使能，避免把缓存状态留给后续代码。 */
  const bool cached = (FLASH->ACR & FLASH_ACR_DCEN) != 0;
  if (cached) { __HAL_FLASH_DATA_CACHE_DISABLE(); }

  ClearEcc(FLASH_ECCR_ECCC);
  read_failed = false;
  while (length != 0)
  {
    const uint32_t value = ReadWord(address & ~3u);
    if (read_failed) { break; }
    /* 读下一个字前清除单错锁存，避免错误标志跨字累积。 */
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
    /* 再访问另一行 Flash，把数据缓冲从出错行移开，避免下一次读取继续命中。 */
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
  /* MOE 非零或采集未暂停时拒绝擦写：Flash 操作会长时间阻塞 CPU，
     桥臂输出或快环中断仍活跃时无法维持实时性与采样完整性。 */
  if (page >= CONFIG_PAGE_COUNT || (TIM1->BDTR & TIM_BDTR_MOE) != 0 ||
      (TIM1->CR1 & TIM_CR1_CEN) != 0 || NVIC_GetEnableIRQ(ADC1_2_IRQn) != 0 ||
      HAL_FLASH_Unlock() != HAL_OK) {
    return false;
  }
  /* 清掉上次操作遗留的错误标志，避免本次 HAL 调用被旧状态误判。 */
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
  /* 无论擦除成败都尝试重新上锁。 */
  const HAL_StatusTypeDef locked = HAL_FLASH_Lock();
  return result == HAL_OK && locked == HAL_OK;
}

bool ConfigFlash_Program(void *context, unsigned page, size_t offset, uint64_t value)
{
  (void)context;
  /* 只接受整双字写入，且必须落在页内；调用方负责每个擦除周期只写一次。 */
  if (offset > FLASH_PAGE_SIZE - 8 || (offset & 7u) != 0 || !UnlockForWrite(page))
  {
    return false;
  }
  const HAL_StatusTypeDef result = HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,
                                                   PageAddress(page) + offset, value);
  const HAL_StatusTypeDef locked = HAL_FLASH_Lock();
  return result == HAL_OK && locked == HAL_OK;
}
