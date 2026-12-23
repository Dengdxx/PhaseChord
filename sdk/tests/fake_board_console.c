/** @file fake_board_console.c
 *  @brief 代替 USART1 和它的收发 DMA 通道，让固件 console.c 经文件描述符通信。
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

#include "communication/console.h"
#include "fake_board.h"
#include "usart.h"

enum {
  RX_RING_CAPACITY = 512u,
  /* 每个 50 us 控制周期收 5 字节，约合 921600 baud。 */
  BYTES_PER_STEP = 5
};

USART_TypeDef console_usart1;
DMA_TypeDef console_dma1;
DMA_Channel_TypeDef console_dma_rx, console_dma_tx;
DMAMUX_Channel_TypeDef console_mux_rx, console_mux_tx;
uint32_t console_basepri;
uint32_t console_max_basepri_prio;

void ConsoleTest_SetBasepri(uint32_t mask) { console_basepri = mask; }
void ConsoleTest_SetBasepriMax(uint32_t mask) { console_basepri = mask; }
void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t priority,
                          uint32_t subpriority) {
  (void)irq;
  (void)priority;
  (void)subpriority;
}
void HAL_NVIC_EnableIRQ(IRQn_Type irq) { (void)irq; }
void HAL_NVIC_DisableIRQ(IRQn_Type irq) { (void)irq; }
void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq) { (void)irq; }

/* DMA 寄存器只保存地址低 32 位，缓冲与寄存器替身处在同一映像内。 */
static uint8_t* DmaBuffer(uint32_t address) {
  const uintptr_t anchor = (uintptr_t)&console_usart1;
  return (uint8_t*)((anchor & ~(uintptr_t)UINT32_MAX) | address);
}

static void Receive(int fd) {
  uint8_t bytes[BYTES_PER_STEP];
  const ssize_t size = read(fd, bytes, sizeof(bytes));
  for (ssize_t i = 0; i < size; ++i) {
    const uint32_t write =
        (RX_RING_CAPACITY - DMA1_Channel4->CNDTR) % RX_RING_CAPACITY;
    const uint32_t next = (write + 1u) % RX_RING_CAPACITY;
    DmaBuffer(DMA1_Channel4->CMAR)[write] = bytes[i];
    DMA1_Channel4->CNDTR = RX_RING_CAPACITY - next;
    if (next == RX_RING_CAPACITY / 2u) {
      DMA1->ISR |= DMA_ISR_HTIF4;
      Console_HandleRxDmaIrq();
    } else if (next == 0u) {
      DMA1->ISR |= DMA_ISR_TCIF4;
      Console_HandleRxDmaIrq();
    }
  }
}

/* 发送瞬间完成，不模拟线速。 */
static void Transmit(int fd) {
  if (!(DMA1_Channel5->CCR & DMA_CCR_EN) || DMA1_Channel5->CNDTR == 0u) {
    return;
  }
  const uint8_t* data = DmaBuffer(DMA1_Channel5->CMAR);
  size_t left = DMA1_Channel5->CNDTR;
  while (left > 0) {
    const ssize_t written = write(fd, data, left);
    if (written > 0) {
      data += written;
      left -= (size_t)written;
    } else if (errno != EAGAIN && errno != EINTR) {
      break;
    }
  }
  DMA1_Channel5->CNDTR = 0u;
  DMA1->ISR |= DMA_ISR_TCIF5;
}

void FakeBoard_PumpSerial(int fd) {
  Receive(fd);
  Transmit(fd);
}
