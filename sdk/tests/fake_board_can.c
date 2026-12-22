/** @file fake_board_can.c
 *  @brief 把固件 can.c 使用的 FDCAN HAL 接到套接字上，每条消息是一个 CAN FD
 *  帧。
 */
#include <linux/can.h>
#include <stdbool.h>
#include <string.h>
#include <sys/socket.h>

#include "fake_board.h"
#include "fdcan.h"

enum { RX_DEPTH = 3 };

typedef struct {
  struct canfd_frame frames[RX_DEPTH];
  unsigned count;
} RxFifo;

static FDCAN_GlobalTypeDef registers;
FDCAN_HandleTypeDef hfdcan1 = {.Instance = &registers};
static uint32_t filters[2][2];
static bool started;
static RxFifo fifos[2];

/* 与硬件不同，FIFO 满时把后续帧留在套接字里：主机进程的调度停顿不应被当成总线
 * 丢帧，丢帧由测试显式注入。 */
static void Receive(void) {
  while (started && fifos[0].count < RX_DEPTH && fifos[1].count < RX_DEPTH) {
    struct canfd_frame frame;
    if (recv(fake_board_fd, &frame, sizeof(frame), MSG_DONTWAIT) !=
        (ssize_t)CANFD_MTU) {
      return;
    }
    RxFifo* fifo = NULL;
    if (frame.can_id == filters[0][0] || frame.can_id == filters[0][1]) {
      fifo = &fifos[0];
    } else if (frame.can_id == filters[1][0]) {
      fifo = &fifos[1];
    }
    if (fifo) {
      fifo->frames[fifo->count++] = frame;
    }
  }
}

static uint8_t DlcToLength(uint32_t dlc) {
  static const uint8_t lengths[16] = {0, 1,  2,  3,  4,  5,  6,  7,
                                      8, 12, 16, 20, 24, 32, 48, 64};
  return lengths[dlc & 15u];
}

static uint32_t LengthToDlc(uint8_t length) {
  uint32_t dlc = 0;
  while (DlcToLength(dlc) < length) {
    ++dlc;
  }
  return dlc;
}

unsigned HAL_FDCAN_Init(FDCAN_HandleTypeDef* handle) {
  handle->ErrorCode = HAL_FDCAN_ERROR_NONE;
  return HAL_OK;
}
unsigned HAL_FDCAN_Start(FDCAN_HandleTypeDef* handle) {
  (void)handle;
  started = true;
  return HAL_OK;
}
unsigned HAL_FDCAN_Stop(FDCAN_HandleTypeDef* handle) {
  (void)handle;
  started = false;
  fifos[0].count = fifos[1].count = 0;
  return HAL_OK;
}
unsigned HAL_FDCAN_ConfigTxDelayCompensation(FDCAN_HandleTypeDef* handle,
                                             uint32_t offset, uint32_t filter) {
  (void)handle;
  (void)offset;
  (void)filter;
  return HAL_OK;
}
unsigned HAL_FDCAN_EnableTxDelayCompensation(FDCAN_HandleTypeDef* handle) {
  (void)handle;
  return HAL_OK;
}
unsigned HAL_FDCAN_DisableTxDelayCompensation(FDCAN_HandleTypeDef* handle) {
  (void)handle;
  return HAL_OK;
}
unsigned HAL_FDCAN_ConfigFilter(FDCAN_HandleTypeDef* handle,
                                FDCAN_FilterTypeDef* filter) {
  (void)handle;
  filters[filter->FilterIndex][0] = filter->FilterID1;
  filters[filter->FilterIndex][1] = filter->FilterID2;
  return HAL_OK;
}
unsigned HAL_FDCAN_ConfigGlobalFilter(FDCAN_HandleTypeDef* handle, unsigned a,
                                      unsigned b, unsigned c, unsigned d) {
  (void)handle;
  (void)a;
  (void)b;
  (void)c;
  (void)d;
  return HAL_OK;
}
unsigned HAL_FDCAN_GetTxFifoFreeLevel(const FDCAN_HandleTypeDef* handle) {
  (void)handle;
  return 3;
}
uint32_t HAL_FDCAN_GetLatestTxFifoQRequestBuffer(
    const FDCAN_HandleTypeDef* handle) {
  (void)handle;
  return FDCAN_TX_BUFFER0;
}
uint32_t HAL_FDCAN_IsTxBufferMessagePending(const FDCAN_HandleTypeDef* handle,
                                            uint32_t buffer) {
  (void)handle;
  (void)buffer;
  return 0;
}
unsigned HAL_FDCAN_AbortTxRequest(FDCAN_HandleTypeDef* handle,
                                  uint32_t buffer) {
  (void)handle;
  (void)buffer;
  return HAL_OK;
}
unsigned HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef* handle,
                                       FDCAN_TxHeaderTypeDef* header,
                                       uint8_t* data) {
  (void)handle;
  struct canfd_frame frame = {0};
  frame.can_id = header->Identifier;
  frame.len = DlcToLength(header->DataLength);
  frame.flags = header->BitRateSwitch == FDCAN_BRS_ON ? CANFD_BRS : 0;
  memcpy(frame.data, data, frame.len);
  return send(fake_board_fd, &frame, CANFD_MTU, MSG_DONTWAIT | MSG_NOSIGNAL) ==
                 (ssize_t)CANFD_MTU
             ? HAL_OK
             : HAL_ERROR;
}
unsigned HAL_FDCAN_GetRxFifoFillLevel(FDCAN_HandleTypeDef* handle,
                                      unsigned fifo) {
  (void)handle;
  Receive();
  return fifos[fifo == FDCAN_RX_FIFO1].count;
}
unsigned HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef* handle, unsigned fifo,
                                FDCAN_RxHeaderTypeDef* header, uint8_t* data) {
  (void)handle;
  RxFifo* queue = &fifos[fifo == FDCAN_RX_FIFO1];
  const struct canfd_frame frame = queue->frames[0];
  --queue->count;
  memmove(&queue->frames[0], &queue->frames[1],
          queue->count * sizeof(queue->frames[0]));
  *header = (FDCAN_RxHeaderTypeDef){.IdType = FDCAN_STANDARD_ID,
                                    .RxFrameType = FDCAN_DATA_FRAME,
                                    .FDFormat = FDCAN_FD_CAN,
                                    .BitRateSwitch = FDCAN_BRS_ON,
                                    .DataLength = LengthToDlc(frame.len),
                                    .Identifier = frame.can_id};
  memcpy(data, frame.data, frame.len);
  return HAL_OK;
}
unsigned HAL_FDCAN_GetProtocolStatus(FDCAN_HandleTypeDef* handle,
                                     FDCAN_ProtocolStatusTypeDef* status) {
  (void)handle;
  *status = (FDCAN_ProtocolStatusTypeDef){
      .BusOff = 0,
      .LastErrorCode = FDCAN_PROTOCOL_ERROR_NONE,
      .DataLastErrorCode = FDCAN_PROTOCOL_ERROR_NONE};
  return HAL_OK;
}
uint32_t HAL_GetTick(void) { return FakeBoard_Milliseconds(); }
