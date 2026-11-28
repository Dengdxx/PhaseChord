/** @file can_transport_test.c
 *  @brief 用三槽 FIFO 验证 CAN 回执寿命、轮询配额和 Bus-Off 恢复。
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "communication/can.h"
#include "communication/can_protocol.h"
#include "fdcan.h"

enum { kTxSlots = 3 };
static FDCAN_GlobalTypeDef registers;
FDCAN_HandleTypeDef hfdcan1 = {.Instance = &registers};
static uint32_t now, filter_id;
static unsigned received, commands, starts, stops, fd_frame, off, last_error;
static uint8_t incoming_opcode = CAN_HEARTBEAT, last_command;
static unsigned tx_head, tx_put, tx_count, abort_requests;
static uint32_t abort_pending, last_abort_request;
static bool transmit_before_abort, stop_fails;
static unsigned filter_updates;
static uint8_t tx_opcode[kTxSlots];

static void UpdateTxStatus(void) {
  registers.TXFQS = (kTxSlots - tx_count) | (tx_head << FDCAN_TXFQS_TFGI_Pos) |
                    (tx_put << FDCAN_TXFQS_TFQPI_Pos);
  if (tx_count == kTxSlots) {
    registers.TXFQS |= FDCAN_TXFQS_TFQF;
  }
}

static void FinishHeadTransmission(void) {
  assert(tx_count != 0);
  const uint32_t head = 1u << tx_head;
  assert(registers.TXBRP & head);
  registers.TXBRP &= ~head;
  abort_pending &= ~head;
  tx_head = (tx_head + 1) % kTxSlots;
  --tx_count;
  UpdateTxStatus();
}

static void FinishHeadCancellation(void) {
  /* 写 TXBCR 只预约取消，实际释放队头需等待外设完成。 */
  assert(abort_pending & (1u << tx_head));
  FinishHeadTransmission();
}

uint32_t HAL_GetTick(void) { return now; }

unsigned HAL_FDCAN_Stop(FDCAN_HandleTypeDef* h) {
  ++stops;
  if (stop_fails) {
    return HAL_ERROR;
  }
  /* HAL 置 CCE 时硬件清发送请求和收发 FIFO。 */
  received = tx_head = tx_put = tx_count = 0;
  h->Instance->TXBRP = abort_pending = 0;
  h->LatestTxFifoQRequest = 0;
  UpdateTxStatus();
  return HAL_OK;
}

unsigned HAL_FDCAN_Start(FDCAN_HandleTypeDef* h) {
  (void)h;
  ++starts;
  UpdateTxStatus();
  return HAL_OK;
}

unsigned HAL_FDCAN_ConfigFilter(FDCAN_HandleTypeDef* h,
                                FDCAN_FilterTypeDef* f) {
  (void)h;
  ++filter_updates;
  filter_id = f->FilterID1;
  return HAL_OK;
}
unsigned HAL_FDCAN_ConfigGlobalFilter(FDCAN_HandleTypeDef* h, unsigned a,
                                      unsigned b, unsigned c, unsigned d) {
  (void)h;
  (void)a;
  (void)b;
  (void)c;
  (void)d;
  ++filter_updates;
  return HAL_OK;
}
unsigned HAL_FDCAN_GetTxFifoFreeLevel(const FDCAN_HandleTypeDef* h) {
  return h->Instance->TXFQS & FDCAN_TXFQS_TFFL;
}
unsigned HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef* h,
                                       FDCAN_TxHeaderTypeDef* t, uint8_t* d) {
  if (tx_count == kTxSlots) {
    return HAL_ERROR;
  }
  assert(t->Identifier == filter_id + 0x80 && t->DataLength == 8);
  assert(d[0] == 7 && d[3] == 1);
  const uint32_t slot = 1u << tx_put;
  assert(!(registers.TXBRP & slot));
  tx_opcode[tx_put] = d[2];
  registers.TXBRP |= slot;
  h->LatestTxFifoQRequest = slot;
  tx_put = (tx_put + 1) % kTxSlots;
  ++tx_count;
  UpdateTxStatus();
  return HAL_OK;
}
uint32_t HAL_FDCAN_GetLatestTxFifoQRequestBuffer(const FDCAN_HandleTypeDef* h) {
  return h->LatestTxFifoQRequest;
}
uint32_t HAL_FDCAN_IsTxBufferMessagePending(const FDCAN_HandleTypeDef* h,
                                            uint32_t mask) {
  return (h->Instance->TXBRP & mask) != 0;
}
unsigned HAL_FDCAN_AbortTxRequest(FDCAN_HandleTypeDef* h, uint32_t mask) {
  ++abort_requests;
  last_abort_request = mask;
  if (transmit_before_abort) {
    /* 外设可能在读 TXBRP 与写 TXBCR 之间发完旧队头。 */
    transmit_before_abort = false;
    FinishHeadTransmission();
  }
  abort_pending |= h->Instance->TXBRP & mask;
  return HAL_OK;
}
unsigned HAL_FDCAN_GetRxFifoFillLevel(FDCAN_HandleTypeDef* h, unsigned fifo) {
  (void)h;
  (void)fifo;
  return received;
}
unsigned HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef* h, unsigned fifo,
                                FDCAN_RxHeaderTypeDef* r, uint8_t* d) {
  (void)h;
  (void)fifo;
  --received;
  *r = (FDCAN_RxHeaderTypeDef){FDCAN_STANDARD_ID, FDCAN_DATA_FRAME,
                               fd_frame ? FDCAN_FD_CAN : FDCAN_CLASSIC_CAN,
                               fd_frame ? 64 : 8};
  /* HAL 先拷贝载荷，调用方随后才检查 FD/DLC 字段。 */
  memset(d, 0, fd_frame ? 64 : 8);
  d[0] = incoming_opcode;
  return HAL_OK;
}
unsigned HAL_FDCAN_GetProtocolStatus(FDCAN_HandleTypeDef* h,
                                     FDCAN_ProtocolStatusTypeDef* s) {
  (void)h;
  s->BusOff = off;
  s->LastErrorCode = last_error;
  last_error = FDCAN_PROTOCOL_ERROR_NO_CHANGE;
  return HAL_OK;
}
bool Axis_CanCommand(uint8_t op, float value) {
  assert(op == incoming_opcode && value == 0);
  ++commands;
  last_command = op;
  return true;
}
void Axis_CanFeedback(uint8_t data[8]) {
  memset(data, 0, 8);
  data[0] = 7;
}

static void StartNode(uint32_t tick) {
  now = tick;
  off = fd_frame = 0;
  incoming_opcode = CAN_HEARTBEAT;
  assert(Can_Init(127) && filter_id == 0x27f);
}

static void TestExpiredHead(void) {
  StartNode(10);
  received = 1;
  Can_Poll();
  assert(registers.TXBRP == FDCAN_TX_BUFFER0);

  now = 109;
  Can_Poll();
  assert(abort_requests == 0);
  now = 110;
  Can_Poll();
  if (abort_requests != 1 || last_abort_request != FDCAN_TX_BUFFER0) {
    fprintf(
        stderr,
        "100 ms: expected one cancellation of pending FIFO head 0, got %u\n",
        abort_requests);
    exit(EXIT_FAILURE);
  }
  assert(registers.TXBRP == FDCAN_TX_BUFFER0);
  Can_Poll();
  assert(abort_requests == 1);
  FinishHeadCancellation();
  assert(registers.TXBRP == 0 && tx_head == 1);

  /* 环形队列回到槽 0 时，这一代回执有自己的寿命。 */
  received = 2;
  Can_Poll();
  FinishHeadTransmission();
  FinishHeadTransmission();
  now = 130;
  received = 1;
  Can_Poll();
  assert(registers.TXBRP == FDCAN_TX_BUFFER0);
  now = 229;
  Can_Poll();
  assert(abort_requests == 1);
  now = 230;
  Can_Poll();
  assert(abort_requests == 2 && last_abort_request == FDCAN_TX_BUFFER0);
  FinishHeadCancellation();
}

static void TestOverdueHeadsAcrossTickWrap(void) {
  const uint32_t start = UINT32_MAX - 50u;
  StartNode(start);
  const unsigned before = abort_requests;
  received = 2;
  Can_Poll();
  assert(registers.TXBRP == (FDCAN_TX_BUFFER0 | FDCAN_TX_BUFFER1));
  now = start + 99u;
  Can_Poll();
  assert(abort_requests == before);
  ++now;
  Can_Poll();
  assert(abort_requests == before + 1 &&
         last_abort_request == FDCAN_TX_BUFFER0);
  FinishHeadCancellation();
  Can_Poll();
  assert(abort_requests == before + 2 &&
         last_abort_request == FDCAN_TX_BUFFER1);
  FinishHeadCancellation();
}

static void TestHeadCompletesBeforeAbort(void) {
  StartNode(150);
  received = 1;
  Can_Poll();
  now = 175;
  received = 1;
  Can_Poll();
  assert(registers.TXBRP == (FDCAN_TX_BUFFER0 | FDCAN_TX_BUFFER1));

  const unsigned before = abort_requests;
  now = 250;
  transmit_before_abort = true;
  Can_Poll();
  assert(abort_requests == before + 1 &&
         last_abort_request == FDCAN_TX_BUFFER0);
  assert(registers.TXBRP == FDCAN_TX_BUFFER1 && abort_pending == 0);
  assert(tx_head == 1);
  FinishHeadTransmission();
}

static void TestPeriodicFeedbackLeavesRoomForReplies(void) {
  StartNode(350);
  received = 1;
  Can_Poll();
  assert(tx_count == 1 && tx_opcode[tx_head] == CAN_HEARTBEAT);

  now = 450;
  Can_Poll();
  assert(tx_count == 1 && tx_opcode[tx_head] == CAN_HEARTBEAT);
  FinishHeadCancellation();

  now = 550;
  Can_Poll();
  assert(tx_count == 1 && tx_opcode[tx_head] == CAN_STATUS);
  FinishHeadTransmission();
}

static void TestReceiveQuotaAndCongestedEstop(void) {
  StartNode(575);
  const unsigned before = commands;
  /* 每轮最多处理三帧，即使还有待处理命令。 */
  received = 5;
  Can_Poll();
  assert(commands == before + 3 && received == 2 && tx_count == kTxSlots);
  while (tx_count != 0) {
    FinishHeadTransmission();
  }
  Can_Poll();
  assert(commands == before + 5 && received == 0 && tx_count == 2);
  received = 1;
  Can_Poll();
  assert(tx_count == kTxSlots);

  const uint32_t old_errors = Can_Errors();
  incoming_opcode = CAN_ESTOP;
  received = 1;
  Can_Poll();
  assert(last_command == CAN_ESTOP && commands == before + 7);
  assert(Can_Errors() > old_errors);
  assert(tx_count == kTxSlots);
}

static void TestBusOffRetriesFailedStopBeforeFlushing(void) {
  StartNode(600);
  received = 1;
  Can_Poll();
  assert(registers.TXBRP == FDCAN_TX_BUFFER0 && tx_opcode[0] == CAN_HEARTBEAT);
  received = 1;
  const unsigned old_starts = starts, old_stops = stops,
                 old_commands = commands;
  const uint32_t old_errors = Can_Errors();
  off = 1;
  Can_Poll();
  assert(Can_Errors() == old_errors + 1);
  now = 699;
  Can_Poll();
  assert(starts == old_starts && registers.TXBRP == FDCAN_TX_BUFFER0);
  now = 700;
  stop_fails = true;
  Can_Poll();
  assert(starts == old_starts && stops == old_stops + 1);
  assert(registers.TXBRP == FDCAN_TX_BUFFER0 && received == 1 &&
         commands == old_commands);
  assert(Can_Errors() == old_errors + 2);

  stop_fails = false;
  now = 799;
  Can_Poll();
  assert(starts == old_starts && stops == old_stops + 1);
  now = 800;
  Can_Poll();
  assert(starts == old_starts + 1 && stops == old_stops + 2);
  assert(registers.TXBRP == 0 && received == 0 && commands == old_commands);
  now = 899;
  Can_Poll();
  assert(starts == old_starts + 1);

  off = 0;
  received = 1;
  Can_Poll();
  assert(commands == old_commands + 1 && tx_count == 1);
  assert(tx_opcode[tx_head] == CAN_HEARTBEAT);
  FinishHeadTransmission();
}

static void TestInvalidFramesAndProtocolErrors(void) {
  StartNode(910);
  const uint32_t old_errors = Can_Errors();
  const unsigned old_commands = commands;
  fd_frame = 1;
  received = 1;
  Can_Poll();
  assert(commands == old_commands && Can_Errors() == old_errors + 1);
  last_error = 3;
  Can_Poll();
  assert(Can_Errors() == old_errors + 2);
  Can_Poll();
  assert(Can_Errors() == old_errors + 2);
}

static void TestInitStopFailureDisablesPolling(void) {
  StartNode(1000);
  received = 1;
  Can_Poll();
  assert(registers.TXBRP == FDCAN_TX_BUFFER0);
  const unsigned old_stops = stops, old_starts = starts;
  const unsigned old_commands = commands, old_filters = filter_updates;
  const unsigned old_aborts = abort_requests;

  stop_fails = true;
  assert(!Can_Init(126));
  assert(stops == old_stops + 1 && starts == old_starts);
  assert(filter_updates == old_filters && filter_id == 0x27f);

  /* 旧实例仍有待处理数据，重配失败后的软件轮询不能继续服务。 */
  received = 1;
  now = 1200;
  Can_Poll();
  assert(received == 1 && commands == old_commands);
  assert(registers.TXBRP == FDCAN_TX_BUFFER0 && abort_requests == old_aborts);
  stop_fails = false;
}

int main(void) {
  assert(!Can_Init(0) && !Can_Init(128));
  TestExpiredHead();
  TestOverdueHeadsAcrossTickWrap();
  TestHeadCompletesBeforeAbort();
  TestPeriodicFeedbackLeavesRoomForReplies();
  TestReceiveQuotaAndCongestedEstop();
  TestBusOffRetriesFailedStopBeforeFlushing();
  TestInvalidFramesAndProtocolErrors();
  TestInitStopFailureDisablesPolling();
  return 0;
}
