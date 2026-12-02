/** @file can_transport_test.c
 *  @brief 验证 CAN 双通道、回执寿命、共用缓冲互斥及节点号延迟切换。
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "communication/can.h"
#include "communication/can_protocol.h"
#include "communication/console.h"
#include "communication/isotp.h"
#include "communication/reply_buffer.h"
#include "fdcan.h"

enum { QUEUE_CAP = 32, kTxSlots = 3 };

struct MockFrame {
  uint32_t id;
  uint8_t dlc;
  uint8_t data[64];
  bool fd;
};

/* HAL 桩记录双过滤器、Tx 队列及两路 Rx FIFO
 * 状态，兼容原实时用例与管理通道测试。 */
static FDCAN_GlobalTypeDef registers;
FDCAN_HandleTypeDef hfdcan1 = {.Instance = &registers};
static uint32_t now;
static unsigned received, commands, starts, stops, fd_frame, off, last_error,
    tx_free = 1;
static uint32_t filter_id, mgmt_filter_id, impedance_filter_id,
    realtime_filter_type;
static uint32_t filter_config[2];
static bool use_fifo_queues;
/* 管理用例手动驱动帧交换；回执寿命用例另启用真实三槽 FIFO 生命周期。 */
static bool use_hardware_tx_fifo;
static uint8_t incoming_opcode = CAN_HEARTBEAT, last_command;
static unsigned hw_tx_head, hw_tx_put, hw_tx_count, abort_requests;
static uint32_t abort_pending, last_abort_request;
static bool transmit_before_abort, stop_fails;
static unsigned filter_updates;
static uint8_t tx_opcode[kTxSlots];
static struct MockFrame rx0_q[QUEUE_CAP], rx1_q[QUEUE_CAP], tx_q[QUEUE_CAP];
static unsigned rx0_head, rx0_tail, rx1_head, rx1_tail, tx_head, tx_tail;
static unsigned axis_cmd_calls;
static char last_axis_cmd[128];
static char next_axis_reply[PHASECHORD_REPLY_CAPACITY];
static unsigned requested_new_node;
static unsigned realtime_before_mgmt;
static unsigned impedance_commands;
static bool impedance_accepted = true;
static CanImpedanceCommand last_impedance;

static void ResetMock(void) {
  Can_SetPeriodicFeedback(false);
  use_hardware_tx_fifo = false;
  hw_tx_head = hw_tx_put = hw_tx_count = abort_requests = 0;
  abort_pending = last_abort_request = 0;
  transmit_before_abort = stop_fails = false;
  filter_updates = 0;
  incoming_opcode = CAN_HEARTBEAT;
  last_command = 0;
  memset(&registers, 0, sizeof(registers));
  hfdcan1.LatestTxFifoQRequest = 0;
  now = 0;
  received = commands = starts = stops = fd_frame = off = last_error = 0;
  tx_free = 3;
  filter_id = mgmt_filter_id = 0;
  impedance_filter_id = realtime_filter_type = impedance_commands = 0;
  impedance_accepted = true;
  memset(&last_impedance, 0, sizeof(last_impedance));
  filter_config[0] = filter_config[1] = 0;
  rx0_head = rx0_tail = rx1_head = rx1_tail = tx_head = tx_tail = 0;
  axis_cmd_calls = 0;
  requested_new_node = 0;
  realtime_before_mgmt = 0;
  memset(last_axis_cmd, 0, sizeof(last_axis_cmd));
  static const char ok_reply[] = "{\"ok\":true}\n";
  memcpy(next_axis_reply, ok_reply, sizeof(ok_reply));
}

static void PushRx(struct MockFrame* q, unsigned* tail, uint32_t id,
                   const uint8_t* data, uint8_t dlc) {
  struct MockFrame f = {0};
  f.id = id;
  f.dlc = dlc;
  memcpy(f.data, data, dlc);
  q[*tail % QUEUE_CAP] = f;
  ++(*tail);
}

static void UpdateTxStatus(void) {
  registers.TXFQS = (kTxSlots - hw_tx_count) |
                    (hw_tx_head << FDCAN_TXFQS_TFGI_Pos) |
                    (hw_tx_put << FDCAN_TXFQS_TFQPI_Pos);
  if (hw_tx_count == kTxSlots) {
    registers.TXFQS |= FDCAN_TXFQS_TFQF;
  }
}

static void FinishHeadTransmission(void) {
  assert(hw_tx_count != 0);
  const uint32_t head = 1u << hw_tx_head;
  assert(registers.TXBRP & head);
  registers.TXBRP &= ~head;
  abort_pending &= ~head;
  hw_tx_head = (hw_tx_head + 1) % kTxSlots;
  --hw_tx_count;
  UpdateTxStatus();
}

static void FinishHeadCancellation(void) {
  /* 写 TXBCR 只预约取消，实际释放队头需等待外设完成。 */
  assert(abort_pending & (1u << hw_tx_head));
  FinishHeadTransmission();
}

static bool PopTx(uint32_t* id, uint8_t out[8]) {
  if (tx_head == tx_tail) {
    return false;
  }
  const struct MockFrame* f = &tx_q[tx_head % QUEUE_CAP];
  *id = f->id;
  memcpy(out, f->data, 8);
  ++tx_head;
  if (use_hardware_tx_fifo) {
    FinishHeadTransmission();
  }
  return true;
}

uint32_t HAL_GetTick(void) { return now; }
unsigned HAL_FDCAN_Stop(FDCAN_HandleTypeDef* h) {
  ++stops;
  if (stop_fails) {
    return HAL_ERROR;
  }
  if (use_hardware_tx_fifo) {
    /* HAL 置 CCE 时硬件清发送请求和收发 FIFO。 */
    received = hw_tx_head = hw_tx_put = hw_tx_count = 0;
    rx0_head = rx0_tail = rx1_head = rx1_tail = tx_head = tx_tail = 0;
    h->Instance->TXBRP = abort_pending = 0;
    h->LatestTxFifoQRequest = 0;
    UpdateTxStatus();
  }
  return HAL_OK;
}
unsigned HAL_FDCAN_Start(FDCAN_HandleTypeDef* h) {
  (void)h;
  ++starts;
  if (use_hardware_tx_fifo) {
    UpdateTxStatus();
  }
  return HAL_OK;
}
unsigned HAL_FDCAN_ConfigFilter(FDCAN_HandleTypeDef* h,
                                FDCAN_FilterTypeDef* f) {
  (void)h;
  ++filter_updates;
  if (f->FilterIndex == 0) {
    filter_id = f->FilterID1;
    impedance_filter_id = f->FilterID2;
    realtime_filter_type = f->FilterType;
    filter_config[0] = f->FilterConfig;
  } else if (f->FilterIndex == 1) {
    mgmt_filter_id = f->FilterID1;
    filter_config[1] = f->FilterConfig;
  }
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
  return use_hardware_tx_fifo ? h->Instance->TXFQS & FDCAN_TXFQS_TFFL : tx_free;
}
unsigned HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef* h,
                                       FDCAN_TxHeaderTypeDef* t, uint8_t* d) {
  assert(t->DataLength == 8);
  if (use_hardware_tx_fifo) {
    if (hw_tx_count == kTxSlots) {
      return HAL_ERROR;
    }
    assert(t->Identifier == filter_id + 0x80 ||
           t->Identifier == mgmt_filter_id + 0x80);
    const uint32_t slot = 1u << hw_tx_put;
    assert(!(registers.TXBRP & slot));
    tx_opcode[hw_tx_put] = d[2];
    registers.TXBRP |= slot;
    h->LatestTxFifoQRequest = slot;
    hw_tx_put = (hw_tx_put + 1) % kTxSlots;
    ++hw_tx_count;
    UpdateTxStatus();
  }
  if (!use_fifo_queues) {
    /* 原实时测试用例期待节点 127 的 0x2ff 反馈帧。 */
    assert(t->Identifier == 0x2ff && d[0] == 7);
    return HAL_OK;
  }
  if (tx_free == 0) {
    return HAL_ERROR;
  }
  struct MockFrame f = {0};
  f.id = t->Identifier;
  f.dlc = 8;
  memcpy(f.data, d, 8);
  tx_q[tx_tail % QUEUE_CAP] = f;
  ++tx_tail;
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
  if (!use_fifo_queues) {
    return fifo == FDCAN_RX_FIFO0 ? received : 0;
  }
  return fifo == FDCAN_RX_FIFO0 ? (rx0_tail - rx0_head) : (rx1_tail - rx1_head);
}
unsigned HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef* h, unsigned fifo,
                                FDCAN_RxHeaderTypeDef* r, uint8_t* d) {
  (void)h;
  if (!use_fifo_queues) {
    assert(fifo == FDCAN_RX_FIFO0);
    --received;
    *r = (FDCAN_RxHeaderTypeDef){FDCAN_STANDARD_ID, FDCAN_DATA_FRAME,
                                 fd_frame ? FDCAN_FD_CAN : FDCAN_CLASSIC_CAN,
                                 fd_frame ? 64 : 8, filter_id};
    /* HAL 先拷贝载荷，调用方随后才检查 FD/DLC 字段。 */
    memset(d, 0, fd_frame ? 64 : 8);
    d[0] = incoming_opcode;
    return HAL_OK;
  }
  const struct MockFrame* f = NULL;
  if (fifo == FDCAN_RX_FIFO0) {
    assert(rx0_head < rx0_tail);
    f = &rx0_q[rx0_head++ % QUEUE_CAP];
  } else {
    assert(fifo == FDCAN_RX_FIFO1);
    assert(rx1_head < rx1_tail);
    f = &rx1_q[rx1_head++ % QUEUE_CAP];
  }
  *r =
      (FDCAN_RxHeaderTypeDef){FDCAN_STANDARD_ID, FDCAN_DATA_FRAME,
                               f->fd ? FDCAN_FD_CAN : FDCAN_CLASSIC_CAN, f->dlc,
                               f->id};
  memcpy(d, f->data, f->dlc);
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
bool Axis_CanCommand(uint8_t op, float value, const uint8_t args[3]) {
  assert(!args[0] && !args[1] && !args[2]);
  assert(op == incoming_opcode && value == 0);
  last_command = op;
  ++commands;
  return true;
}
void Axis_CanFeedback(uint8_t data[8]) {
  memset(data, 0, 8);
  data[0] = 7;
}
bool Axis_CanImpedanceCommand(const CanImpedanceCommand* command,
                              uint8_t reply[8]) {
  ++impedance_commands;
  last_impedance = *command;
  const CanImpedanceFeedback feedback = {.state = 8,
                                         .accepted = impedance_accepted,
                                         .position_rad = 0.25f,
                                         .velocity_rad_s = -0.5f,
                                         .iq_a = 0.125f,
                                         .position_valid = true,
                                         .velocity_valid = true,
                                         .iq_valid = true};
  CanImpedance_EncodeFeedback(&feedback, reply);
  return impedance_accepted;
}
void Axis_Command(const char* line, char* reply, size_t capacity) {
  const size_t cmd_len = strlen(line);
  assert(cmd_len < sizeof(last_axis_cmd));
  memcpy(last_axis_cmd, line, cmd_len + 1u);
  ++axis_cmd_calls;
  if (axis_cmd_calls == 1 && commands > 0) {
    realtime_before_mgmt = commands;
  }
  if (requested_new_node != 0) {
    assert(Can_Init(requested_new_node));
  }
  const size_t n = strlen(next_axis_reply);
  assert(n < capacity);
  memcpy(reply, next_axis_reply, n + 1u);
}

static void RunLegacyRealtimeTests(void) {
  use_fifo_queues = false;
  /* 节点号只接受 1..127；节点 127 的双过滤器分别为 0x27f 与 0x37f。 */
  assert(!Can_Init(0) && !Can_Init(128));
  assert(Can_Init(127) && filter_id == 0x27f && mgmt_filter_id == 0x37f);
  assert(filter_config[0] == FDCAN_FILTER_TO_RXFIFO0 &&
         filter_config[1] == FDCAN_FILTER_TO_RXFIFO1);
  /* 每次轮询最多处理 3 帧，剩余帧留在 FIFO。 */
  received = 5;
  Can_Poll();
  assert(commands == 3 && received == 2);
  Can_Poll();
  assert(commands == 5 && received == 0);
  /* 取到桩返回的 FD 帧后计错，已执行的命令数保持不变。 */
  fd_frame = 1;
  received = 1;
  Can_Poll();
  assert(commands == 5 && Can_Errors() == 1);
  /* 首次检测到 Bus-Off 时计错，满 100 ms 才调用 HAL 重启；199 ms
   * 时还未到下次尝试。 */
  off = 1;
  Can_Poll();
  assert(Can_Errors() == 2 && starts == 1);
  now = 99;
  Can_Poll();
  assert(starts == 1);
  now = 100;
  Can_Poll();
  assert(starts == 2 && stops == 1 && commands == 5);
  now = 199;
  Can_Poll();
  assert(starts == 2);
  off = 0;
  fd_frame = 0;
  received = 1;
  Can_Poll();
  assert(commands == 6);
  /* 让桩报告发送 FIFO 无空位，检查错误计数增加。 */
  tx_free = 0;
  received = 1;
  Can_Poll();
  assert(Can_Errors() >= 3);
  /* 非 NO_CHANGE 的协议错误只计一次。 */
  const unsigned previous = Can_Errors();
  last_error = 3;
  Can_Poll();
  assert(Can_Errors() == previous + 1);
  Can_Poll();
  assert(Can_Errors() == previous + 1);
}

static void ExchangeViaHostIsoTp(unsigned node, const char* cmd,
                                 char* reply_out, size_t reply_cap) {
  uint8_t host_rx[PHASECHORD_REPLY_CAPACITY];
  IsoTp host;
  const IsoTpConfig cfg = {host_rx, sizeof(host_rx), 2, 0, 250, 250};
  IsoTp_Init(&host, &cfg);
  assert(IsoTp_Send(&host, (const uint8_t*)cmd, strlen(cmd)));

  bool got_reply = false;
  for (int step = 0; step < 500 && !got_reply; ++step) {
    uint8_t frame[8];
    while (IsoTp_NextTxFrame(&host, now, frame)) {
      PushRx(rx1_q, &rx1_tail, 0x300u + node, frame, 8);
    }
    Can_Poll();
    uint32_t tx_id = 0;
    while (PopTx(&tx_id, frame)) {
      if (tx_id == 0x380u + node) {
        const uint32_t ev = IsoTp_OnFrame(&host, frame, 8, now);
        assert((ev & (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_TX_ERROR)) == 0);
        if (ev & ISOTP_EVENT_RX_COMPLETE) {
          got_reply = true;
        }
      }
    }
  }
  assert(got_reply);
  size_t len = 0;
  const uint8_t* rx = IsoTp_RxData(&host, &len);
  assert(len < reply_cap);
  memcpy(reply_out, rx, len);
  reply_out[len] = '\0';
  IsoTp_ConsumeRx(&host);
}

static void TestIsoTpCommandsAndPriority(void) {
  ResetMock();
  use_fifo_queues = true;
  assert(Can_Init(3));
  assert(filter_id == 0x203 && mgmt_filter_id == 0x303);

  /* 单帧命令经 ISO-TP 进入 Axis_Command 并返回短 JSON。 */
  char reply[PHASECHORD_REPLY_CAPACITY];
  ExchangeViaHostIsoTp(3, "info", reply, sizeof(reply));
  assert(axis_cmd_calls == 1 && strcmp(last_axis_cmd, "info") == 0);
  assert(strcmp(reply, "{\"ok\":true}\n") == 0);
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 多帧命令 + 超长回复（1024 字节 JSON）。 */
  memset(next_axis_reply, 'x', 1020);
  memcpy(next_axis_reply, "{\"ok\":true,\"pad\":\"", 18);
  memcpy(next_axis_reply + 1020, "\"}\n", 4);
  ExchangeViaHostIsoTp(3, "set current_bandwidth_hz 1500\r\n", reply,
                       sizeof(reply));
  assert(axis_cmd_calls == 2 &&
         strcmp(last_axis_cmd, "set current_bandwidth_hz 1500") == 0);
  assert(strcmp(reply, next_axis_reply) == 0);
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 非法控制字符由 CAN 通道直接拒绝，不进入 Axis_Command。 */
  const unsigned before_calls = axis_cmd_calls;
  const char bad_cmd[5] = {'i', 'n', 0x01, 'o', '\n'};
  uint8_t host_rx[128];
  IsoTp host;
  const IsoTpConfig cfg = {host_rx, sizeof(host_rx), 2, 0, 250, 250};
  IsoTp_Init(&host, &cfg);
  assert(IsoTp_Send(&host, (const uint8_t*)bad_cmd, sizeof(bad_cmd)));
  for (int i = 0; i < 20 && !IsoTp_RxReady(&host); ++i) {
    uint8_t f[8];
    while (IsoTp_NextTxFrame(&host, now, f)) {
      PushRx(rx1_q, &rx1_tail, 0x303, f, 8);
    }
    Can_Poll();
    uint32_t id = 0;
    while (PopTx(&id, f)) {
      if (id == 0x383) {
        (void)IsoTp_OnFrame(&host, f, 8, now);
      }
    }
  }
  assert(IsoTp_RxReady(&host) && axis_cmd_calls == before_calls);
  size_t bad_len = 0;
  const uint8_t* bad_rx = IsoTp_RxData(&host, &bad_len);
  assert(strstr((const char*)bad_rx, "\"invalid command\"") != NULL);
  IsoTp_ConsumeRx(&host);

  /* 同一轮轮询中实时 RX_FIFO0 必须先于管理 RX_FIFO1 执行。 */
  axis_cmd_calls = 0;
  commands = 0;
  realtime_before_mgmt = 0;
  static const char ok_reply[] = "{\"ok\":true}\n";
  memcpy(next_axis_reply, ok_reply, sizeof(ok_reply));
  const uint8_t hb[8] = {CAN_HEARTBEAT, 0, 0, 0, 0, 0, 0, 0};
  const uint8_t sf_ping[8] = {0x04, 'p', 'i', 'n', 'g', 0, 0, 0};
  PushRx(rx0_q, &rx0_tail, 0x203, hb, 8);
  PushRx(rx1_q, &rx1_tail, 0x303, sf_ping, 8);
  Can_Poll();
  assert(commands == 1 && axis_cmd_calls == 1 && realtime_before_mgmt == 1);
  /* 排空回执后恢复空闲。 */
  tx_head = tx_tail;
  /* 先发 FC(CTS) 消费掉上面 ping 的多帧回复。 */
  const uint8_t cts[8] = {0x30, 2, 0, 0, 0, 0, 0, 0};
  PushRx(rx1_q, &rx1_tail, 0x303, cts, 8);
  Can_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);
}

static void TestSharedBufferContentionAndDeferredNodeSwitch(void) {
  ResetMock();
  use_fifo_queues = true;
  assert(Can_Init(4));

  /* 串口占着共用回复缓冲时，CAN 收到的命令先暂停执行，释放后立即派发。 */
  assert(ReplyBuffer_Acquire(REPLY_OWNER_CONSOLE) != NULL);
  const uint8_t sf[8] = {0x04, 'i', 'n', 'f', 'o', 0, 0, 0};
  PushRx(rx1_q, &rx1_tail, 0x304, sf, 8);
  Can_Poll();
  assert(axis_cmd_calls == 0 && ReplyBuffer_Owner() == REPLY_OWNER_CONSOLE);

  ReplyBuffer_Release(REPLY_OWNER_CONSOLE);
  Can_Poll();
  assert(axis_cmd_calls == 1 && ReplyBuffer_Owner() == REPLY_OWNER_CAN);
  /* 读出 FF 并发回 FC(CTS)，再发 CF 结束。 */
  uint32_t tx_id = 0;
  uint8_t frame[8];
  assert(PopTx(&tx_id, frame) && tx_id == 0x384 &&
         (frame[0] >> 4) == ISOTP_PCI_FF);
  const uint8_t cts[8] = {0x30, 2, 0};
  PushRx(rx1_q, &rx1_tail, 0x304, cts, 8);
  Can_Poll();
  assert(PopTx(&tx_id, frame) && tx_id == 0x384 &&
         (frame[0] >> 4) == ISOTP_PCI_CF);
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 经 CAN 修改 can_node_id：回复先走旧 ID（0x384），Tx FIFO 排空后才切到新
   * ID（7）。 */
  requested_new_node = 7;
  tx_free = 2; /* 模拟 Tx FIFO 中仍有待发出帧，未完全排空。 */
  uint8_t host_rx[128];
  IsoTp host;
  const IsoTpConfig cfg = {host_rx, sizeof(host_rx), 2, 0, 250, 250};
  IsoTp_Init(&host, &cfg);
  const char* cmd = "set can_node_id 7";
  assert(IsoTp_Send(&host, (const uint8_t*)cmd, strlen(cmd)));
  while (IsoTp_NextTxFrame(&host, now, frame)) {
    PushRx(rx1_q, &rx1_tail, 0x304, frame, 8);
  }
  Can_Poll();
  /* 正在发 FC + 收 CF；把 CF 送完触发 Axis_Command。 */
  while (PopTx(&tx_id, frame)) {
    if (tx_id == 0x384) {
      (void)IsoTp_OnFrame(&host, frame, 8, now);
    }
  }
  while (IsoTp_NextTxFrame(&host, now, frame)) {
    PushRx(rx1_q, &rx1_tail, 0x304, frame, 8);
  }
  Can_Poll();
  assert(strcmp(last_axis_cmd, "set can_node_id 7") == 0);
  /* Axis_Command 内调用了 Can_Init(7)，但此时过滤器仍保持旧节点 4。 */
  assert(filter_id == 0x204 && mgmt_filter_id == 0x304);
  while (PopTx(&tx_id, frame)) {
    assert(tx_id == 0x384);
    (void)IsoTp_OnFrame(&host, frame, 8, now);
  }
  /* 主机发 FC(CTS) 收完 {"ok":true}\n 末帧，此时 tx_free=2 仍未排空。 */
  assert(IsoTp_NextTxFrame(&host, now, frame));
  PushRx(rx1_q, &rx1_tail, 0x304, frame, 8);
  Can_Poll();
  assert(PopTx(&tx_id, frame) && tx_id == 0x384);
  assert(IsoTp_OnFrame(&host, frame, 8, now) == ISOTP_EVENT_RX_COMPLETE);
  assert(filter_id == 0x204 && mgmt_filter_id == 0x304);

  /* Tx FIFO 仍未排空且未满 100 ms 时，依然不切换。 */
  now += 99;
  Can_Poll();
  assert(filter_id == 0x204 && mgmt_filter_id == 0x304);

  /* 一旦 Tx FIFO 排空（tx_free == 3），立即应用 Can_Init(7)。 */
  tx_free = 3;
  Can_Poll();
  assert(filter_id == 0x207 && mgmt_filter_id == 0x307);

  /* ISO-TP TX 等待 FC 超时必须计错并释放共用回复缓冲。 */
  requested_new_node = 0;
  const uint8_t sf7[8] = {0x04, 'i', 'n', 'f', 'o', 0, 0, 0};
  PushRx(rx1_q, &rx1_tail, 0x307, sf7, 8);
  Can_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_CAN);
  const uint32_t err_before = Can_Errors();
  now += 250;
  Can_Poll();
  assert(Can_Errors() > err_before && ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* Bus-Off 时同样清空在途 ISO-TP 会话并释放共用回复缓冲。 */
  tx_head = tx_tail;
  PushRx(rx1_q, &rx1_tail, 0x307, sf7, 8);
  Can_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_CAN);
  off = 1;
  Can_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);
}

static void TestPeriodicTelemetrySwitch(void) {
  ResetMock();
  use_fifo_queues = true;
  now = 1000;
  assert(Can_Init(5));
  assert(!Can_PeriodicFeedbackEnabled());

  /* 默认关闭时不主动发周期状态帧，但仍应答显式心跳请求。 */
  now += 200;
  Can_Poll();
  uint32_t tx_id = 0;
  uint8_t frame[8];
  assert(!PopTx(&tx_id, frame));

  const uint8_t hb[8] = {CAN_HEARTBEAT, 0, 0, 0, 0, 0, 0, 0};
  PushRx(rx0_q, &rx0_tail, 0x205, hb, 8);
  Can_Poll();
  assert(PopTx(&tx_id, frame) && tx_id == 0x285 && frame[2] == CAN_HEARTBEAT &&
         frame[3] == 1);
  assert(!PopTx(&tx_id, frame));

  /* 开启后需等满 100 ms 才发出周期帧，有 ISO-TP
   * 待发时继续让路，关闭后立即停止。 */
  Can_SetPeriodicFeedback(true);
  assert(Can_PeriodicFeedbackEnabled());
  now += 99;
  Can_Poll();
  assert(!PopTx(&tx_id, frame));
  now += 1;
  Can_Poll();
  assert(PopTx(&tx_id, frame) && tx_id == 0x285 && frame[2] == CAN_STATUS &&
         frame[3] == 1);

  Can_SetPeriodicFeedback(false);
  assert(!Can_PeriodicFeedbackEnabled());
  now += 200;
  Can_Poll();
  assert(!PopTx(&tx_id, frame));
}

static void StartNode(uint32_t tick) {
  ResetMock();
  use_fifo_queues = false;
  use_hardware_tx_fifo = true;
  now = tick;
  UpdateTxStatus();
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
  assert(registers.TXBRP == 0 && hw_tx_head == 1);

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
  assert(hw_tx_head == 1);
  FinishHeadTransmission();
}

static void TestPeriodicFeedbackLeavesRoomForReplies(void) {
  StartNode(350);
  Can_SetPeriodicFeedback(true);
  received = 1;
  Can_Poll();
  assert(hw_tx_count == 1 && tx_opcode[hw_tx_head] == CAN_HEARTBEAT);

  now = 450;
  Can_Poll();
  assert(hw_tx_count == 1 && tx_opcode[hw_tx_head] == CAN_HEARTBEAT);
  FinishHeadCancellation();

  now = 550;
  Can_Poll();
  assert(hw_tx_count == 1 && tx_opcode[hw_tx_head] == CAN_STATUS);
  FinishHeadTransmission();
}

static void TestReceiveQuotaAndCongestedEstop(void) {
  StartNode(575);
  const unsigned before = commands;
  /* 每轮最多处理三帧，即使还有待处理命令。 */
  received = 5;
  Can_Poll();
  assert(commands == before + 3 && received == 2 && hw_tx_count == kTxSlots);
  while (hw_tx_count != 0) {
    FinishHeadTransmission();
  }
  Can_Poll();
  assert(commands == before + 5 && received == 0 && hw_tx_count == 2);
  received = 1;
  Can_Poll();
  assert(hw_tx_count == kTxSlots);

  const uint32_t old_errors = Can_Errors();
  incoming_opcode = CAN_ESTOP;
  received = 1;
  Can_Poll();
  assert(last_command == CAN_ESTOP && commands == before + 7);
  assert(Can_Errors() > old_errors);
  assert(hw_tx_count == kTxSlots);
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
  assert(commands == old_commands + 1 && hw_tx_count == 1);
  assert(tx_opcode[hw_tx_head] == CAN_HEARTBEAT);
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

static void TestManagementFrameKeepsIsoTpLifetime(void) {
  ResetMock();
  use_fifo_queues = use_hardware_tx_fifo = true;
  now = 1000;
  UpdateTxStatus();
  assert(Can_Init(5));

  /* 槽 0 先用于已过期的实时回执，再环绕重用为管理回复，不能沿用旧回收标记。 */
  const uint8_t hb[8] = {CAN_HEARTBEAT, 0, 0, 0, 0, 0, 0, 0};
  PushRx(rx0_q, &rx0_tail, 0x205, hb, 8);
  Can_Poll();
  now += 100;
  Can_Poll();
  assert(abort_requests == 1);
  FinishHeadCancellation();
  tx_head = tx_tail;
  PushRx(rx0_q, &rx0_tail, 0x205, hb, 8);
  PushRx(rx0_q, &rx0_tail, 0x205, hb, 8);
  Can_Poll();
  uint32_t id;
  uint8_t frame[8];
  assert(PopTx(&id, frame) && PopTx(&id, frame));
  assert(hw_tx_head == 0);

  const uint8_t info[8] = {0x04, 'i', 'n', 'f', 'o', 0, 0, 0};
  PushRx(rx1_q, &rx1_tail, 0x305, info, 8);
  Can_Poll();
  assert(registers.TXBRP == FDCAN_TX_BUFFER0);
  assert(ReplyBuffer_Owner() == REPLY_OWNER_CAN);
  now += 100;
  Can_Poll();
  assert(abort_requests == 1 && registers.TXBRP == FDCAN_TX_BUFFER0);
  assert(ReplyBuffer_Owner() == REPLY_OWNER_CAN);

  /* 250 ms 后同时释放回复缓冲并取消旧管理帧，恢复实时回执的发送空间。 */
  now += 150;
  Can_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);
  if (abort_requests != 2 || last_abort_request != FDCAN_TX_BUFFER0) {
    fprintf(stderr, "expired management frame still blocks the FIFO head\n");
    exit(EXIT_FAILURE);
  }
  FinishHeadCancellation();
  tx_head = tx_tail;
  PushRx(rx0_q, &rx0_tail, 0x205, hb, 8);
  Can_Poll();
  assert(PopTx(&id, frame) && id == 0x285 && frame[2] == CAN_HEARTBEAT);
}

static void TestImpedanceChannel(void) {
  for (unsigned node = 1; node <= 127; node += 126) {
    ResetMock();
    use_fifo_queues = true;
    assert(Can_Init(node));
    assert(realtime_filter_type == FDCAN_FILTER_DUAL &&
           impedance_filter_id == CAN_IMPEDANCE_COMMAND_ID_BASE + node);
    const CanImpedanceCommand command = {-0.25f, 0.5f, 0.125f, 0.001953125f,
                                         -0.001953125f};
    uint8_t data[8];
    assert(CanImpedance_EncodeCommand(&command, data));
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data, 8);
    Can_Poll();
    assert(
        impedance_commands == 1 && commands == 0 &&
        last_impedance.position_rad == command.position_rad &&
        last_impedance.velocity_rad_s == command.velocity_rad_s &&
        last_impedance.stiffness_nm_per_rad == command.stiffness_nm_per_rad &&
        last_impedance.damping_nm_s_per_rad == command.damping_nm_s_per_rad &&
        last_impedance.feedforward_torque_nm == command.feedforward_torque_nm);
    uint32_t id;
    CanImpedanceFeedback feedback;
    assert(PopTx(&id, data) && id == CAN_IMPEDANCE_FEEDBACK_ID_BASE + node);
    assert(CanImpedance_DecodeFeedback(data, &feedback) && feedback.accepted &&
           feedback.state == 8 && feedback.position_valid &&
           feedback.position_rad == 0.25f && feedback.velocity_rad_s == -0.5f &&
           feedback.iq_a == 0.125f);

    /* 拒绝也返回测量，不能把收到完整帧当作命令已生效。 */
    impedance_accepted = false;
    assert(CanImpedance_EncodeCommand(&command, data));
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data, 8);
    Can_Poll();
    assert(PopTx(&id, data) && CanImpedance_DecodeFeedback(data, &feedback) &&
           !feedback.accepted && impedance_commands == 2);

    const unsigned before = Can_Errors();
    const unsigned foreign = node == 1 ? 2 : 1;
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + foreign, data, 8);
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data, 7);
    PushRx(rx0_q, &rx0_tail, 0x200u + foreign, data, 8);
    Can_Poll();
    assert(impedance_commands == 2 && commands == 0 &&
           Can_Errors() == before + 3 && tx_head == tx_tail);

    /* Tx 满只丢反馈，仍消费设定；沿用实时回执计错语义。 */
    tx_free = 0;
    assert(CanImpedance_EncodeCommand(&command, data));
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data, 8);
    Can_Poll();
    assert(impedance_commands == 3 && Can_Errors() == before + 4);
  }
}

int main(void) {
  RunLegacyRealtimeTests();
  TestImpedanceChannel();
  TestIsoTpCommandsAndPriority();
  TestSharedBufferContentionAndDeferredNodeSwitch();
  TestPeriodicTelemetrySwitch();
  TestExpiredHead();
  TestOverdueHeadsAcrossTickWrap();
  TestHeadCompletesBeforeAbort();
  TestPeriodicFeedbackLeavesRoomForReplies();
  TestReceiveQuotaAndCongestedEstop();
  TestBusOffRetriesFailedStopBeforeFlushing();
  TestInvalidFramesAndProtocolErrors();
  TestInitStopFailureDisablesPolling();
  TestManagementFrameKeepsIsoTpLifetime();
  return 0;
}
