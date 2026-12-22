/** @file console_test.c
 *  @brief USART1 直接寄存器与 DMA1 通道 4/5 驱动、旁路音频帧及空闲推流测试。
 */

#include "communication/console.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "board/control_priorities.h"
#include "communication/audio_stream_wire.h"
#include "communication/reply_buffer.h"
#include "communication/stream_wire.h"
#include "usart.h"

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
static unsigned audio_frames;
static unsigned transmissions;
static unsigned interrupt_after;
static char executed[80];
static char last_audio_frame[128];
static char transmitted[768];
static char pending_stream[STREAM_TORQUE_LINE_SIZE + 1U];
static size_t pending_stream_len;
static char pending_audio_fb[AUDIO_FEEDBACK_LINE_SIZE + 1U];
static size_t pending_audio_fb_len;

static uint8_t* DmaBuffer(uint32_t address) {
  /* DMA 寄存器仅保存低 32 位；测试缓冲与替身外设同处当前映像地址高段。 */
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
  /* 在 SnapshotRx 解锁时按计数注入异步 UART 错误，覆盖消费期异常打断。 */
  if (mask == 0U && interrupt_after != 0U && --interrupt_after == 0U) {
    USART1->ISR |= USART_ISR_FE;
    Console_HandleUartIrq();
  }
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

void Axis_AudioFrame(const char* line, size_t length) {
  assert(length < sizeof(last_audio_frame));
  memcpy(last_audio_frame, line, length);
  last_audio_frame[length] = '\0';
  ++audio_frames;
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

size_t Axis_PollAudioFeedbackFrame(char* frame, size_t capacity) {
  if (!pending_audio_fb_len || capacity <= pending_audio_fb_len) {
    return 0;
  }
  memcpy(frame, pending_audio_fb, pending_audio_fb_len + 1U);
  const size_t n = pending_audio_fb_len;
  pending_audio_fb_len = 0;
  return n;
}

static void feed_mode(const char* text, bool raise_irq) {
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
      if (raise_irq) {
        Console_HandleRxDmaIrq();
      }
    } else if (write_pos == 0U) {
      DMA1->ISR |= DMA_ISR_TCIF4;
      if (raise_irq) {
        Console_HandleRxDmaIrq();
      }
    }
  }
}

static void feed(const char* text) { feed_mode(text, true); }

static void complete_tx(void) {
  const uint32_t size = DMA1_Channel5->CNDTR;
  assert(size > 0U && size < sizeof(transmitted));
  assert((DMA1_Channel5->CCR & (DMA_CCR_DIR | DMA_CCR_MINC | DMA_CCR_EN)) ==
         (DMA_CCR_DIR | DMA_CCR_MINC | DMA_CCR_EN));
  assert((DMA1_Channel5->CCR & (DMA_CCR_TCIE | DMA_CCR_HTIE | DMA_CCR_TEIE)) ==
         0U);
  assert(!irq_enabled[DMA1_Channel5_IRQn]);
  assert((USART1->CR3 & USART_CR3_DMAT) != 0U);
  memcpy(transmitted, DmaBuffer(DMA1_Channel5->CMAR), size);
  transmitted[size] = '\0';
  DMA1_Channel5->CNDTR = 0U;
  DMA1->ISR |= DMA_ISR_TCIF5;
  ++transmissions;
}

static void expect_rx_dma_active(void) {
  assert(DMA1_Channel4->CPAR == (uint32_t)(uintptr_t)&USART1->RDR);
  assert((DMA1_Channel4->CCR & (DMA_CCR_MINC | DMA_CCR_CIRC | DMA_CCR_HTIE |
                                DMA_CCR_TCIE | DMA_CCR_TEIE | DMA_CCR_EN)) ==
         (DMA_CCR_MINC | DMA_CCR_CIRC | DMA_CCR_HTIE | DMA_CCR_TCIE |
          DMA_CCR_TEIE | DMA_CCR_EN));
  assert((DMA1_Channel4->CCR & DMA_CCR_PL) == 0U);
  assert((USART1->CR3 & (USART_CR3_DMAR | USART_CR3_EIE)) ==
         (USART_CR3_DMAR | USART_CR3_EIE));
}

int main(void) {
  /* 预置 Ch1 标志及脏寄存器状态，验证初始化和全过程绝不误清编码器通道。 */
  DMA1->ISR = DMA_ISR_TCIF1;
  USART1->CR1 = USART_CR1_IDLEIE | USART_CR1_RXNEIE_RXFNEIE | USART_CR1_TCIE;
  irq_pending[DMA1_Channel5_IRQn] = true;
  irq_pending[USART1_IRQn] = true;
  irq_pending[DMA1_Channel4_IRQn] = true;

  Console_Init();
  assert(USART1->BRR == 184U);
  assert(USART1->PRESC == 0U);
  assert(USART1->CR1 ==
         (USART_CR1_FIFOEN | USART_CR1_TE | USART_CR1_RE | USART_CR1_UE));
  assert(USART1->CR3 == (USART_CR3_DMAR | USART_CR3_EIE));
  assert((USART1->CR3 & USART_CR3_DMAT) == 0U);
  assert(DMAMUX1_Channel3->CCR == DMA_REQUEST_USART1_RX);
  assert(DMAMUX1_Channel4->CCR == DMA_REQUEST_USART1_TX);
  assert(DMA1_Channel4->CNDTR == RX_RING_CAPACITY);
  assert(DMA1_Channel5->CPAR == (uint32_t)(uintptr_t)&USART1->TDR);
  assert(DMA1_Channel5->CCR == 0U);
  assert(!irq_enabled[DMA1_Channel5_IRQn] && !irq_pending[DMA1_Channel5_IRQn]);
  assert(irq_enabled[USART1_IRQn] &&
         irq_priorities[USART1_IRQn] == G431_COMM_IRQ_PRIORITY &&
         !irq_pending[USART1_IRQn]);
  assert(irq_enabled[DMA1_Channel4_IRQn] &&
         irq_priorities[DMA1_Channel4_IRQn] == G431_COMM_IRQ_PRIORITY &&
         !irq_pending[DMA1_Channel4_IRQn]);
  expect_rx_dma_active();
  assert((DMA1->ISR & DMA_ISR_TCIF1) != 0U);

  Console_Poll();
  assert(commands == 0U && audio_frames == 0U && transmissions == 0U);
  feed("status\r\n");
  Console_Poll();
  assert(commands == 1U && strcmp(executed, "status") == 0);
  complete_tx();
  Console_Poll();
  assert((DMA1_Channel5->CCR & DMA_CCR_EN) == 0U &&
         (USART1->CR3 & USART_CR3_DMAT) == 0U &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 错误在前台消费命令期间到达（SnapshotRx 解锁瞬间注入）：拦截不执行。 */
  feed("set gain_a 0.0081\n");
  interrupt_after = 1U;
  Console_Poll();
  assert(commands == 1U && Console_RxErrors() == 1U);
  feed("\n");
  Console_Poll();
  assert(commands == 1U && ReplyBuffer_Owner() == REPLY_OWNER_CONSOLE);
  complete_tx();
  assert(strstr(transmitted, "\"ok\":false") != NULL);
  Console_Poll();
  feed("status\n");
  Console_Poll();
  assert(commands == 2U && strcmp(executed, "status") == 0);
  complete_tx();
  Console_Poll();

  /* UART 帧错误与溢出错误触发 USART1_IRQn 后，仅清标志不停止循环 RX DMA。 */
  feed("part");
  USART1->ISR |= USART_ISR_FE | USART_ISR_ORE;
  Console_HandleUartIrq();
  assert((USART1->ISR & (USART_ISR_FE | USART_ISR_ORE)) == 0U);
  expect_rx_dma_active();
  assert(Console_RxErrors() == 2U);
  Console_Poll();
  assert(commands == 2U);
  feed("ignored\n");
  Console_Poll();
  assert(commands == 2U);
  complete_tx();
  assert(strstr(transmitted, "\"ok\":false") != NULL);
  Console_Poll();
  feed("status\n");
  Console_Poll();
  assert(commands == 3U && strcmp(executed, "status") == 0);
  complete_tx();
  Console_Poll();

  /* DMA 接收环（512B）跨圈覆盖后，截断的命令不得被当作有效命令行执行。 */
  for (unsigned i = 0; i < 600U; ++i) {
    feed("x");
  }
  feed("zero\n");
  Console_Poll();
  assert(commands == 3U && Console_RxErrors() == 3U);
  feed("\n");
  Console_Poll();
  assert(commands == 3U);
  complete_tx();
  assert(strstr(transmitted, "\"ok\":false") != NULL);
  Console_Poll();
  feed("stop\n");
  Console_Poll();
  assert(commands == 4U && strcmp(executed, "stop") == 0);
  complete_tx();
  Console_Poll();

  /* 单独挂起 HTIF4（无 ISR）：对齐到半环前喂入跨越 256 边界并核对 SnapshotRx
   * 吸收。 */
  while (((RX_RING_CAPACITY - DMA1_Channel4->CNDTR) % RX_RING_CAPACITY) <
         200U) {
    feed("\n");
  }
  Console_Poll();
  feed_mode("info\n", false);
  while (((RX_RING_CAPACITY - DMA1_Channel4->CNDTR) % RX_RING_CAPACITY) <=
         260U) {
    feed_mode("\n", false);
  }
  assert((DMA1->ISR & DMA_ISR_HTIF4) != 0U);
  Console_Poll();
  assert((DMA1->ISR & DMA_ISR_HTIF4) == 0U);
  assert(commands == 5U);
  assert(strcmp(executed, "info") == 0);
  assert(Console_RxErrors() == 3U);
  complete_tx();
  Console_Poll();

  /* 同批跨越 HTIF4 与 TCIF4（且不触发 ISR），验证两者同时置位时不断包不误报。
   */
  while (((RX_RING_CAPACITY - DMA1_Channel4->CNDTR) % RX_RING_CAPACITY) !=
         200U) {
    feed("\n");
  }
  Console_Poll();
  const unsigned audio_before_wrap = audio_frames;
  for (int i = 0; i < 3; ++i) {
    char af[100];
    af[0] = '!';
    memset(af + 1, 'A', 96);
    af[97] = '\n';
    af[98] = '\0';
    feed_mode(af, false);
  }
  for (int i = 0; i < 21; ++i) {
    feed_mode("\n", false);
  }
  feed_mode("ping\n", false);
  assert((DMA1->ISR & (DMA_ISR_HTIF4 | DMA_ISR_TCIF4)) ==
         (DMA_ISR_HTIF4 | DMA_ISR_TCIF4));
  Console_Poll();
  assert((DMA1->ISR & (DMA_ISR_HTIF4 | DMA_ISR_TCIF4)) == 0U);
  assert(audio_frames == audio_before_wrap + 3U && commands == 6U &&
         strcmp(executed, "ping") == 0 && Console_RxErrors() == 3U);
  audio_frames = audio_before_wrap;
  complete_tx();
  Console_Poll();

  /* DMA Ch4 传输错误（TEIF4）导致通道关闭时，前台轮询自动重挂循环 RX DMA。 */
  CLEAR_BIT(DMA1_Channel4->CCR, DMA_CCR_EN);
  DMA1->ISR |= DMA_ISR_TEIF4;
  Console_HandleRxDmaIrq();
  assert((DMA1->ISR & DMA_ISR_TEIF4) == 0U && Console_RxErrors() == 4U);
  Console_Poll();
  expect_rx_dma_active();
  assert(DMA1_Channel4->CNDTR == RX_RING_CAPACITY);
  feed("\n");
  Console_Poll();
  assert(commands == 6U);
  complete_tx();
  assert(strstr(transmitted, "\"ok\":false") != NULL);
  Console_Poll();
  feed("info\n");
  Console_Poll();
  assert(commands == 7U && strcmp(executed, "info") == 0);
  complete_tx();
  Console_Poll();

  /* DMA Ch5 发送传输错误（TEIF5）由前台 PollTxDma 计错并释放 ReplyBuffer。 */
  feed("status\n");
  Console_Poll();
  assert(commands == 8U && ReplyBuffer_Owner() == REPLY_OWNER_CONSOLE &&
         (DMA1_Channel5->CCR & DMA_CCR_EN) != 0U);
  DMA1->ISR |= DMA_ISR_TEIF5;
  Console_Poll();
  assert((DMA1_Channel5->CCR & DMA_CCR_EN) == 0U &&
         (USART1->CR3 & USART_CR3_DMAT) == 0U &&
         (DMA1->ISR & DMA_ISR_TEIF5) == 0U &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE && Console_RxErrors() == 5U);

  /* 防御性校验 TxDmaIrq 可清理意外挂起的 Ch5 标志且不影响 Ch1。 */
  DMA1->ISR |= DMA_ISR_HTIF5 | DMA_ISR_TCIF5;
  Console_HandleTxDmaIrq();
  assert((DMA1->ISR & (DMA_ISR_HTIF5 | DMA_ISR_TCIF5)) == 0U);

  /* 超过 LINE_CAPACITY 的行整行丢弃并回一条错误。 */
  for (unsigned i = 0; i < 140U; ++i) {
    feed("a");
  }
  feed("\n");
  Console_Poll();
  assert(commands == 8U);
  complete_tx();
  assert(strstr(transmitted, "\"ok\":false") != NULL);
  Console_Poll();

  /* 回复期间先保留积压命令，全部回复发完后不再启动 DMA。 */
  const unsigned before = transmissions;
  feed("status\nstop\n");
  Console_Poll();
  assert(commands == 9U && strcmp(executed, "status") == 0);
  Console_Poll();
  assert(commands == 9U);
  complete_tx();
  assert(transmissions == before + 1U);
  Console_Poll();
  assert(commands == 10U && strcmp(executed, "stop") == 0);
  complete_tx();
  assert(transmissions == before + 2U);
  Console_Poll();
  Console_Poll();
  assert(commands == 10U && transmissions == before + 2U &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* TX 忙期间，! 开头的音频流数据帧仍可旁路直通，不占 ReplyBuffer。 */
  feed("status\n!AUDIO_TEST_FRAME\n");
  Console_Poll();
  assert(commands == 11U && (DMA1_Channel5->CCR & DMA_CCR_EN) != 0U);
  Console_Poll();
  assert(audio_frames == audio_before_wrap + 1U &&
         strcmp(last_audio_frame, "!AUDIO_TEST_FRAME") == 0);
  complete_tx();
  assert(transmissions == before + 3U);
  Console_Poll();

  /* CAN 占用共用回复缓冲时暂缓消费新串口行，释放后立刻补发执行。 */
  assert(ReplyBuffer_Acquire(REPLY_OWNER_CAN) != NULL);
  feed("info\n");
  Console_Poll();
  assert(commands == 11U && ReplyBuffer_Owner() == REPLY_OWNER_CAN);
  Console_Poll();
  assert(commands == 11U);
  ReplyBuffer_Release(REPLY_OWNER_CAN);
  Console_Poll();
  assert(commands == 12U && strcmp(executed, "info") == 0 &&
         ReplyBuffer_Owner() == REPLY_OWNER_CONSOLE);
  complete_tx();
  assert(transmissions == before + 4U);
  Console_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 未开启或无待发推流帧时，空闲轮询不触发 DMA。 */
  const unsigned before_stream = transmissions;
  Console_Poll();
  assert((DMA1_Channel5->CCR & DMA_CCR_EN) == 0U &&
         transmissions == before_stream &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 空闲且同时存在 $ 遥测与 @ 音频反馈时优先发 $，TX 忙时 @ 也不得抢占。 */
  StreamSample stream_sample;
  memset(&stream_sample, 0, sizeof(stream_sample));
  stream_sample.seq = 42;
  stream_sample.has_torque_ff = 1U; /* 最长的推流行须能装入发送缓冲。 */
  pending_stream_len = StreamWire_Encode(&stream_sample, pending_stream);
  assert(pending_stream_len == STREAM_TORQUE_LINE_SIZE);
  AudioFeedback fb;
  memset(&fb, 0, sizeof(fb));
  fb.buffered_samples = 256;
  fb.capacity_samples = 512;
  pending_audio_fb_len = AudioFeedback_Encode(&fb, pending_audio_fb);
  assert(pending_audio_fb_len == AUDIO_FEEDBACK_LINE_SIZE);
  Console_Poll();
  assert((DMA1_Channel5->CCR & DMA_CCR_EN) != 0U && pending_stream_len == 0U &&
         pending_audio_fb_len == AUDIO_FEEDBACK_LINE_SIZE &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE);
  Console_Poll();
  assert(pending_audio_fb_len == AUDIO_FEEDBACK_LINE_SIZE);
  complete_tx();
  assert(transmissions == before_stream + 1U &&
         strcmp(transmitted, pending_stream) == 0);
  Console_Poll();
  assert((DMA1_Channel5->CCR & DMA_CCR_EN) != 0U &&
         pending_audio_fb_len == 0U && ReplyBuffer_Owner() == REPLY_OWNER_NONE);
  complete_tx();
  assert(transmissions == before_stream + 2U &&
         strcmp(transmitted, pending_audio_fb) == 0);
  Console_Poll();

  /* 同拍既有完整命令又有待发流帧时，优先发送命令回复，下一空闲轮询再发流帧。 */
  pending_stream_len = StreamWire_Encode(&stream_sample, pending_stream);
  feed("ping\n");
  Console_Poll();
  complete_tx();
  assert(transmissions == before_stream + 3U && strcmp(executed, "ping") == 0 &&
         strcmp(transmitted, "OK\r\n") == 0 &&
         pending_stream_len == STREAM_TORQUE_LINE_SIZE);
  Console_Poll();
  complete_tx();
  assert(transmissions == before_stream + 4U &&
         strcmp(transmitted, pending_stream) == 0);
  Console_Poll();

  /* TX 忙期间，连续 3 帧 !AUDIO 跨越 512 B 接收环边界时须按序直通且不占缓冲。
   */
  while (((RX_RING_CAPACITY - DMA1_Channel4->CNDTR) % RX_RING_CAPACITY) !=
         470U) {
    feed("\n");
  }
  Console_Poll();
  while ((DMA1_Channel5->CCR & DMA_CCR_EN) != 0U) {
    complete_tx();
    Console_Poll();
  }
  const unsigned audio_before_busy_wrap = audio_frames;
  const unsigned cmd_before_busy_wrap = commands;
  feed("status\n");
  Console_Poll();
  assert(commands == cmd_before_busy_wrap + 1U &&
         (DMA1_Channel5->CCR & DMA_CCR_EN) != 0U &&
         ReplyBuffer_Owner() == REPLY_OWNER_CONSOLE);
  char wrap_audio[3][36];
  for (int i = 0; i < 3; ++i) {
    wrap_audio[i][0] = '!';
    memset(wrap_audio[i] + 1, 'B' + i, 32);
    wrap_audio[i][33] = '\n';
    wrap_audio[i][34] = '\0';
    feed(wrap_audio[i]);
  }
  Console_Poll();
  assert(audio_frames == audio_before_busy_wrap + 3U &&
         commands == cmd_before_busy_wrap + 1U &&
         ReplyBuffer_Owner() == REPLY_OWNER_CONSOLE &&
         strlen(last_audio_frame) == 33U &&
         memcmp(last_audio_frame, wrap_audio[2], 33U) == 0);
  complete_tx();
  Console_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* TX 忙期间超长 !AUDIO 帧仅丢弃自身，紧随的有效音频帧与普通命令互不干扰。 */
  const unsigned audio_before_big = audio_frames;
  const unsigned cmd_before_big = commands;
  feed("status\n");
  Console_Poll();
  assert(commands == cmd_before_big + 1U &&
         (DMA1_Channel5->CCR & DMA_CCR_EN) != 0U);
  char big_audio[120];
  big_audio[0] = '!';
  memset(big_audio + 1, 'Z', 115);
  big_audio[116] = '\n';
  big_audio[117] = '\0';
  feed(big_audio);
  feed("!VALID_AFTER_BIG\nping\n");
  Console_Poll();
  assert(audio_frames == audio_before_big + 1U &&
         strcmp(last_audio_frame, "!VALID_AFTER_BIG") == 0 &&
         commands == cmd_before_big + 1U);
  complete_tx();
  Console_Poll();
  assert(commands == cmd_before_big + 2U && strcmp(executed, "ping") == 0 &&
         ReplyBuffer_Owner() == REPLY_OWNER_CONSOLE);
  complete_tx();
  Console_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 全程仅屏蔽优先级 3 的通信中断，绝不阻塞快环/编码器/保护中断；不误清 Ch1。
   */
  assert(console_max_basepri_prio == G431_COMM_IRQ_PRIORITY);
  assert((DMA1->ISR & DMA_ISR_TCIF1) != 0U);
  return 0;
}
