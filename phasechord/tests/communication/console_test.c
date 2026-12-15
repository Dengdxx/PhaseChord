/** @file console_test.c
 *  @brief USART1 循环 DMA 接收、音频帧旁路、命令回复和空闲发送测试。
 */

#include "communication/console.h"

#include <assert.h>
#include <string.h>

#include "communication/audio_stream_wire.h"
#include "communication/reply_buffer.h"
#include "communication/stream_wire.h"
#include "usart.h"

/* HAL 桩把输入字节写入循环 DMA 缓冲并按半环/满环触发回调。 */
static DMA_Channel_TypeDef rx_dma_channel = {0};
static DMA_HandleTypeDef rx_dma_handle = {&rx_dma_channel};
UART_HandleTypeDef huart1 = {HAL_UART_STATE_READY, HAL_UART_STATE_READY,
                             &rx_dma_handle};
static uint8_t* dma_buffer;
static uint16_t dma_capacity;
static uint16_t dma_write_pos;
static unsigned commands;
static unsigned audio_frames;
static unsigned transmissions;
static unsigned interrupt_after;
static uint32_t primask;
static char executed[80];
static char last_audio_frame[128];
static char transmitted[768];
static char pending_stream[STREAM_LINE_SIZE + 1U];
static size_t pending_stream_len;
static char pending_audio_fb[AUDIO_FEEDBACK_LINE_SIZE + 1U];
static size_t pending_audio_fb_len;

unsigned HAL_UART_Receive_DMA(UART_HandleTypeDef* uart, uint8_t* data,
                              uint16_t n) {
  assert(n == 256U);
  dma_buffer = data;
  dma_capacity = n;
  dma_write_pos = 0U;
  rx_dma_channel.CNDTR = n;
  uart->RxState = HAL_UART_STATE_BUSY_RX;
  return HAL_OK;
}
unsigned HAL_UART_Transmit_DMA(UART_HandleTypeDef* uart, uint8_t* data,
                               uint16_t n) {
  (void)uart;
  assert(n < sizeof(transmitted));
  memcpy(transmitted, data, n);
  transmitted[n] = 0;
  ++transmissions;
  return HAL_OK;
}
uint32_t __get_PRIMASK(void) { return primask; }
void __disable_irq(void) { primask = 1; }
/* 恢复中断时按计数注入一次接收错误，模拟前台处理命令期间的异步 UART 事件。 */
void __set_PRIMASK(uint32_t value) {
  primask = value;
  if (!value && interrupt_after && --interrupt_after == 0) {
    HAL_UART_ErrorCallback(&huart1);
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
static void feed(const char* text) {
  while (*text) {
    dma_buffer[dma_write_pos] = (uint8_t)*text++;
    dma_write_pos = (uint16_t)((dma_write_pos + 1U) % dma_capacity);
    rx_dma_channel.CNDTR = (uint32_t)(dma_capacity - dma_write_pos);
    if (dma_write_pos == dma_capacity / 2U) {
      HAL_UART_RxHalfCpltCallback(&huart1);
    } else if (dma_write_pos == 0U) {
      HAL_UART_RxCpltCallback(&huart1);
    }
  }
}
static void complete_tx(void) { HAL_UART_TxCpltCallback(&huart1); }

int main(void) {
  Console_Init();
  Console_Poll();
  assert(commands == 0 && audio_frames == 0 && transmissions == 0);
  feed("status\r\n");
  Console_Poll();
  assert(commands == 1 && strcmp(executed, "status") == 0);
  complete_tx();
  Console_Poll();

  /* 错误在前台消费命令期间到达，而不是在 Poll 之前。 */
  feed("set gain_a 0.0081\n");
  interrupt_after = 4;
  Console_Poll();
  assert(commands == 1 && Console_RxErrors() == 1);
  feed("\n");
  Console_Poll();
  assert(commands == 1 && strstr(transmitted, "\"ok\":false") != 0);
  complete_tx();
  feed("status\n");
  Console_Poll();
  assert(commands == 2 && strcmp(executed, "status") == 0);
  complete_tx();

  /* DMA 接收环跨圈覆盖后，截断的命令不得被当作有效命令行执行。 */
  for (unsigned i = 0; i < 320U; ++i) {
    feed("x");
  }
  feed("zero\n");
  Console_Poll();
  assert(commands == 2);
  feed("\n");
  Console_Poll();
  assert(commands == 2 && strstr(transmitted, "\"ok\":false") != 0);
  complete_tx();
  feed("stop\n");
  Console_Poll();
  assert(commands == 3 && strcmp(executed, "stop") == 0);
  complete_tx();

  /* 超过 LINE_CAPACITY 的行整行丢弃并回一条错误。 */
  for (unsigned i = 0; i < 140U; ++i) {
    feed("a");
  }
  feed("\n");
  Console_Poll();
  assert(commands == 3 && strstr(transmitted, "\"ok\":false") != 0);
  complete_tx();

  /* 回复期间先保留积压命令，全部回复发完后不再启动 DMA。 */
  const unsigned before = transmissions;
  feed("status\nstop\n");
  Console_Poll();
  assert(commands == 4 && transmissions == before + 1 &&
         strcmp(executed, "status") == 0);
  Console_Poll();
  assert(commands == 4 && transmissions == before + 1);
  complete_tx();
  Console_Poll();
  assert(commands == 5 && transmissions == before + 2 &&
         strcmp(executed, "stop") == 0);
  complete_tx();
  Console_Poll();
  Console_Poll();
  assert(commands == 5 && transmissions == before + 2 &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* TX 忙期间，! 开头的音频流数据帧仍可旁路直通，不占 ReplyBuffer。 */
  feed("status\n!AUDIO_TEST_FRAME\n");
  Console_Poll();
  assert(commands == 6 && transmissions == before + 3);
  Console_Poll();
  assert(audio_frames == 1 &&
         strcmp(last_audio_frame, "!AUDIO_TEST_FRAME") == 0 &&
         transmissions == before + 3);
  complete_tx();
  Console_Poll();

  /* CAN 占用共用回复缓冲时暂缓消费新串口行，释放后立刻补发执行。 */
  assert(ReplyBuffer_Acquire(REPLY_OWNER_CAN) != NULL);
  feed("info\n");
  Console_Poll();
  assert(commands == 6 && transmissions == before + 3 &&
         ReplyBuffer_Owner() == REPLY_OWNER_CAN);
  Console_Poll();
  assert(commands == 6 && transmissions == before + 3);
  ReplyBuffer_Release(REPLY_OWNER_CAN);
  Console_Poll();
  assert(commands == 7 && transmissions == before + 4 &&
         strcmp(executed, "info") == 0 &&
         ReplyBuffer_Owner() == REPLY_OWNER_CONSOLE);
  complete_tx();
  Console_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 未开启或无待发推流帧时，空闲轮询不触发 DMA。 */
  const unsigned before_stream = transmissions;
  Console_Poll();
  assert(transmissions == before_stream &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 空闲且待发流帧存在时发出推流帧，且不申请 ReplyBuffer。 */
  StreamSample stream_sample;
  memset(&stream_sample, 0, sizeof(stream_sample));
  stream_sample.seq = 42;
  pending_stream_len = StreamWire_Encode(&stream_sample, pending_stream);
  assert(pending_stream_len == STREAM_LINE_SIZE);
  Console_Poll();
  assert(transmissions == before_stream + 1 &&
         strcmp(transmitted, pending_stream) == 0 &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* @ 音频水位帧在空闲时通过同一静态缓冲区发送，且优先让位给 $ 遥测帧。 */
  AudioFeedback fb;
  memset(&fb, 0, sizeof(fb));
  fb.buffered_samples = 256;
  fb.capacity_samples = 512;
  pending_audio_fb_len = AudioFeedback_Encode(&fb, pending_audio_fb);
  assert(pending_audio_fb_len == AUDIO_FEEDBACK_LINE_SIZE);
  Console_Poll();
  assert(transmissions == before_stream + 1);
  complete_tx();
  Console_Poll();
  assert(transmissions == before_stream + 2 &&
         strcmp(transmitted, pending_audio_fb) == 0 &&
         ReplyBuffer_Owner() == REPLY_OWNER_NONE);
  complete_tx();

  /* 同拍既有完整命令又有待发流帧时，优先发送命令回复，下一空闲轮询再发流帧。 */
  pending_stream_len = StreamWire_Encode(&stream_sample, pending_stream);
  feed("ping\n");
  Console_Poll();
  assert(transmissions == before_stream + 3 && strcmp(executed, "ping") == 0 &&
         strcmp(transmitted, "OK\r\n") == 0 &&
         pending_stream_len == STREAM_LINE_SIZE);
  complete_tx();
  Console_Poll();
  assert(transmissions == before_stream + 4 &&
         strcmp(transmitted, pending_stream) == 0);
  complete_tx();
  return 0;
}
