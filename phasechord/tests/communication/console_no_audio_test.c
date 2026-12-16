/** @file console_no_audio_test.c
 *  @brief 验证 PHASECHORD_AUDIO=0 时 console 完全剥离音频符号与 !/@ 旁路。
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "board/control_priorities.h"
#include "communication/console.h"
#include "communication/reply_buffer.h"
#include "communication/stream_wire.h"
#include "usart.h"

#if PHASECHORD_AUDIO != 0
#error "console_no_audio_test 必须在 PHASECHORD_AUDIO=0 下编译"
#endif

enum { RX_RING_CAPACITY = 512U };

USART_TypeDef console_usart1;
DMA_TypeDef console_dma1;
DMA_Channel_TypeDef console_dma_rx, console_dma_tx;
DMAMUX_Channel_TypeDef console_mux_rx, console_mux_tx;
uint32_t console_basepri;
uint32_t console_max_basepri_prio;

static uint32_t irq_priorities[FMAC_IRQn + 1];
static bool irq_enabled[FMAC_IRQn + 1];
static bool irq_pending[FMAC_IRQn + 1];
static unsigned commands;
static unsigned transmissions;
static char executed[80];
static char transmitted[768];
static char pending_stream[STREAM_LINE_SIZE + 1U];
static size_t pending_stream_len;

static uint8_t* DmaBuffer(uint32_t address) {
  const uintptr_t anchor = (uintptr_t)&console_usart1;
  return (uint8_t*)((anchor & ~(uintptr_t)UINT32_MAX) | address);
}

void ConsoleTest_SetBasepriMax(uint32_t mask) {
  if (mask != 0U) {
    assert(mask >= (G431_COMM_IRQ_PRIORITY << (8U - __NVIC_PRIO_BITS)));
    const uint32_t prio = mask >> (8U - __NVIC_PRIO_BITS);
    if (console_max_basepri_prio == 0U || prio < console_max_basepri_prio) {
      console_max_basepri_prio = prio;
    }
    if (console_basepri == 0U || mask < console_basepri) {
      console_basepri = mask;
    }
  }
}

void ConsoleTest_SetBasepri(uint32_t mask) {
  if (mask != 0U) {
    assert(mask >= (G431_COMM_IRQ_PRIORITY << (8U - __NVIC_PRIO_BITS)));
  }
  console_basepri = mask;
}

void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t priority,
                          uint32_t subpriority) {
  (void)subpriority;
  if (irq >= 0 && irq <= FMAC_IRQn) {
    irq_priorities[irq] = priority;
  }
}

void HAL_NVIC_EnableIRQ(IRQn_Type irq) {
  if (irq >= 0 && irq <= FMAC_IRQn) {
    irq_enabled[irq] = true;
  }
}

void HAL_NVIC_DisableIRQ(IRQn_Type irq) {
  if (irq >= 0 && irq <= FMAC_IRQn) {
    irq_enabled[irq] = false;
  }
}

void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq) {
  if (irq >= 0 && irq <= FMAC_IRQn) {
    irq_pending[irq] = false;
  }
}

void Axis_Command(const char* line, char* reply, size_t capacity) {
  assert(strlen(line) < sizeof(executed) && capacity > 4);
  memcpy(executed, line, strlen(line) + 1U);
  memcpy(reply, "OK\r\n", sizeof("OK\r\n"));
  ++commands;
}

size_t Axis_PollStreamFrame(char* frame, size_t capacity) {
  if (!pending_stream_len || capacity <= pending_stream_len) {
    return 0;
  }
  memcpy(frame, pending_stream, pending_stream_len + 1U);
  const size_t n = pending_stream_len;
  pending_stream_len = 0;
  return n;
}

static void feed(const char* text) {
  assert((DMA1_Channel4->CCR & DMA_CCR_EN) != 0U);
  uint8_t* dma_buffer = DmaBuffer(DMA1_Channel4->CMAR);
  uint32_t remaining = DMA1_Channel4->CNDTR;
  uint16_t write_pos = (remaining == 0U || remaining >= RX_RING_CAPACITY)
                           ? 0U
                           : (uint16_t)(RX_RING_CAPACITY - remaining);
  while (*text) {
    dma_buffer[write_pos] = (uint8_t)*text++;
    write_pos = (uint16_t)((write_pos + 1U) % RX_RING_CAPACITY);
    DMA1_Channel4->CNDTR = (uint32_t)(RX_RING_CAPACITY - write_pos);
    if (write_pos == RX_RING_CAPACITY / 2U) {
      DMA1->ISR |= DMA_ISR_HTIF4;
      Console_HandleRxDmaIrq();
    } else if (write_pos == 0U) {
      DMA1->ISR |= DMA_ISR_TCIF4;
      Console_HandleRxDmaIrq();
    }
  }
}

static void complete_tx(void) {
  const uint32_t size = DMA1_Channel5->CNDTR;
  assert(size > 0U && size < sizeof(transmitted));
  memcpy(transmitted, DmaBuffer(DMA1_Channel5->CMAR), size);
  transmitted[size] = '\0';
  DMA1_Channel5->CNDTR = 0U;
  DMA1->ISR |= DMA_ISR_TCIF5;
  ++transmissions;
}

int main(void) {
  Console_Init();
  assert(Console_RxErrors() == 0U);

  /* 正常命令可正常收发。 */
  feed("status\r\n");
  Console_Poll();
  assert(commands == 1U && strcmp(executed, "status") == 0);
  complete_tx();
  Console_Poll();
  assert(transmissions == 1U && strcmp(transmitted, "OK\r\n") == 0 &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* TX 忙期间，以 !
   * 开头的行在无音频构建下不再走音频旁路，而是排队作为普通命令等待 TX 释放。 */
  feed("ping\n!AUDIO_TEST\n");
  Console_Poll();
  assert(commands == 2U && strcmp(executed, "ping") == 0 &&
         (DMA1_Channel5->CCR & DMA_CCR_EN) != 0U);
  Console_Poll();
  assert(commands == 2U);
  complete_tx();
  Console_Poll();
  assert(commands == 3U && strcmp(executed, "!AUDIO_TEST") == 0 &&
         (DMA1_Channel5->CCR & DMA_CCR_EN) != 0U);
  complete_tx();
  Console_Poll();
  assert(transmissions == 3U && ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 精简 $ 遥测流帧仍正常工作，不触发任何音频反馈回调。 */
  StreamSample stream_sample;
  memset(&stream_sample, 0, sizeof(stream_sample));
  stream_sample.seq = 7;
  pending_stream_len = StreamWire_Encode(&stream_sample, pending_stream);
  assert(pending_stream_len == STREAM_LINE_SIZE);
  Console_Poll();
  assert((DMA1_Channel5->CCR & DMA_CCR_EN) != 0U && pending_stream_len == 0U);
  complete_tx();
  assert(transmissions == 4U && strcmp(transmitted, pending_stream) == 0);
  Console_Poll();
  assert(console_max_basepri_prio == G431_COMM_IRQ_PRIORITY);
  return 0;
}
