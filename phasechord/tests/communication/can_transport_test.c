/** @file can_transport_test.c
 *  @brief 验证 CAN FD 双通道、回执寿命、共用缓冲互斥及节点号延迟切换。
 */

#include <assert.h>
#include <math.h>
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
  uint8_t len;
  uint8_t data[ISOTP_MAX_FRAME_SIZE];
  bool fd;
  bool brs;
};

/* HAL 桩记录双过滤器、Tx 队列及两路 Rx FIFO 状态。 */
static FDCAN_GlobalTypeDef registers;
FDCAN_HandleTypeDef hfdcan1 = {.Instance = &registers};
static uint32_t now;
static unsigned received, commands, starts, stops, inits, classic_frame, off,
    last_error, data_last_error, tx_free = 1;
static bool tdc_configured, tdc_enabled;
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
static bool requested_new_fd_mode = true;
static bool request_reinit_in_cmd;
static unsigned realtime_before_mgmt;
static unsigned impedance_commands;
static bool impedance_accepted = true;
static CanImpedanceCommand last_impedance;

static uint8_t StubDlcToBytes(uint32_t dlc) {
  static const uint8_t table[16] = {0u, 1u,  2u,  3u,  4u,  5u,  6u,  7u,
                                    8u, 12u, 16u, 20u, 24u, 32u, 48u, 64u};
  assert(dlc < 16u);
  return table[dlc];
}

static uint32_t StubBytesToDlc(uint8_t len) {
  switch (len) {
    case 0u:
      return FDCAN_DLC_BYTES_0;
    case 1u:
      return FDCAN_DLC_BYTES_1;
    case 2u:
      return FDCAN_DLC_BYTES_2;
    case 3u:
      return FDCAN_DLC_BYTES_3;
    case 4u:
      return FDCAN_DLC_BYTES_4;
    case 5u:
      return FDCAN_DLC_BYTES_5;
    case 6u:
      return FDCAN_DLC_BYTES_6;
    case 7u:
      return FDCAN_DLC_BYTES_7;
    case 8u:
      return FDCAN_DLC_BYTES_8;
    case 12u:
      return FDCAN_DLC_BYTES_12;
    case 16u:
      return FDCAN_DLC_BYTES_16;
    case 20u:
      return FDCAN_DLC_BYTES_20;
    case 24u:
      return FDCAN_DLC_BYTES_24;
    case 32u:
      return FDCAN_DLC_BYTES_32;
    case 48u:
      return FDCAN_DLC_BYTES_48;
    case 64u:
      return FDCAN_DLC_BYTES_64;
    default:
      assert(!"invalid CAN FD frame byte length");
      return FDCAN_DLC_BYTES_0;
  }
}

static void SetLongReply(void) {
  memset(next_axis_reply, 'x', 92);
  memcpy(next_axis_reply, "{\"ok\":true,\"pad\":\"", 18);
  memcpy(next_axis_reply + 92, "\"}\n", 4);
}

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
  hfdcan1.Init.FrameFormat = FDCAN_FRAME_FD_BRS;
  now = 0;
  received = commands = starts = stops = inits = classic_frame = off =
      last_error = data_last_error = 0;
  tdc_configured = tdc_enabled = false;
  tx_free = 3;
  filter_id = mgmt_filter_id = 0;
  impedance_filter_id = realtime_filter_type = impedance_commands = 0;
  impedance_accepted = true;
  memset(&last_impedance, 0, sizeof(last_impedance));
  filter_config[0] = filter_config[1] = 0;
  rx0_head = rx0_tail = rx1_head = rx1_tail = tx_head = tx_tail = 0;
  axis_cmd_calls = 0;
  requested_new_node = 0;
  requested_new_fd_mode = true;
  request_reinit_in_cmd = false;
  realtime_before_mgmt = 0;
  memset(last_axis_cmd, 0, sizeof(last_axis_cmd));
  static const char ok_reply[] = "{\"ok\":true}\n";
  memcpy(next_axis_reply, ok_reply, sizeof(ok_reply));
}

static void PushRxFormat(struct MockFrame* q, unsigned* tail, uint32_t id,
                         const uint8_t* data, uint8_t len, bool fd) {
  struct MockFrame f = {0};
  f.id = id;
  f.len = len;
  f.fd = fd;
  f.brs = fd;
  memcpy(f.data, data, len);
  q[*tail % QUEUE_CAP] = f;
  ++(*tail);
}

static void PushRx(struct MockFrame* q, unsigned* tail, uint32_t id,
                   const uint8_t* data, uint8_t len) {
  PushRxFormat(q, tail, id, data, len, true);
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

static bool PopTx(uint32_t* id, uint8_t out[ISOTP_MAX_FRAME_SIZE],
                  uint8_t* out_len) {
  if (tx_head == tx_tail) {
    return false;
  }
  const struct MockFrame* f = &tx_q[tx_head % QUEUE_CAP];
  const bool expected_fd = hfdcan1.Init.FrameFormat == FDCAN_FRAME_FD_BRS;
  assert(f->fd == expected_fd && f->brs == expected_fd);
  *id = f->id;
  if (out_len) {
    *out_len = f->len;
  }
  memcpy(out, f->data, f->len);
  ++tx_head;
  if (use_hardware_tx_fifo) {
    FinishHeadTransmission();
  }
  return true;
}

uint32_t HAL_GetTick(void) { return now; }
unsigned HAL_FDCAN_Init(FDCAN_HandleTypeDef* h) {
  ++inits;
  if (h->Init.FrameFormat == FDCAN_FRAME_FD_BRS) {
    /* 模拟 HAL_FDCAN_Init 重写 DBTP 清除硬件 TDC 的行为。 */
    tdc_configured = false;
    tdc_enabled = false;
  }
  return HAL_OK;
}
unsigned HAL_FDCAN_ConfigTxDelayCompensation(FDCAN_HandleTypeDef* h,
                                             uint32_t tdco, uint32_t tdcf) {
  (void)h;
  assert(tdco == 25U && tdcf == 0U);
  tdc_configured = true;
  return HAL_OK;
}
unsigned HAL_FDCAN_EnableTxDelayCompensation(FDCAN_HandleTypeDef* h) {
  (void)h;
  assert(tdc_configured);
  tdc_enabled = true;
  return HAL_OK;
}
unsigned HAL_FDCAN_DisableTxDelayCompensation(FDCAN_HandleTypeDef* h) {
  (void)h;
  tdc_enabled = false;
  return HAL_OK;
}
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
  const bool expected_fd = h->Init.FrameFormat == FDCAN_FRAME_FD_BRS;
  assert(t->FDFormat == (expected_fd ? FDCAN_FD_CAN : FDCAN_CLASSIC_CAN) &&
         t->BitRateSwitch == (expected_fd ? FDCAN_BRS_ON : FDCAN_BRS_OFF));
  const uint8_t len = StubDlcToBytes(t->DataLength);
  assert(expected_fd ? (len >= 8u && len <= ISOTP_MAX_FRAME_SIZE)
                     : (len == 8u));
  if (use_hardware_tx_fifo) {
    if (hw_tx_count == kTxSlots) {
      return HAL_ERROR;
    }
    assert(t->Identifier == filter_id + 0x80 ||
           t->Identifier == mgmt_filter_id + 0x80 ||
           t->Identifier == impedance_filter_id + 0x80);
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
    assert(t->Identifier == 0x2ff && len == 8u && d[0] == 7);
    return HAL_OK;
  }
  if (tx_free == 0) {
    return HAL_ERROR;
  }
  struct MockFrame f = {0};
  f.id = t->Identifier;
  f.len = len;
  f.fd = expected_fd;
  f.brs = expected_fd;
  memcpy(f.data, d, len);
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
    *r = (FDCAN_RxHeaderTypeDef){
        FDCAN_STANDARD_ID,
        FDCAN_DATA_FRAME,
        classic_frame ? FDCAN_CLASSIC_CAN : FDCAN_FD_CAN,
        classic_frame ? FDCAN_BRS_OFF : FDCAN_BRS_ON,
        FDCAN_DLC_BYTES_8,
        filter_id};
    memset(d, 0, 8u);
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
  *r = (FDCAN_RxHeaderTypeDef){FDCAN_STANDARD_ID,
                               FDCAN_DATA_FRAME,
                               f->fd ? FDCAN_FD_CAN : FDCAN_CLASSIC_CAN,
                               f->brs ? FDCAN_BRS_ON : FDCAN_BRS_OFF,
                               StubBytesToDlc(f->len),
                               f->id};
  memcpy(d, f->data, f->len);
  return HAL_OK;
}
unsigned HAL_FDCAN_GetProtocolStatus(FDCAN_HandleTypeDef* h,
                                     FDCAN_ProtocolStatusTypeDef* s) {
  (void)h;
  s->BusOff = off;
  s->LastErrorCode = last_error;
  s->DataLastErrorCode = data_last_error;
  last_error = FDCAN_PROTOCOL_ERROR_NO_CHANGE;
  data_last_error = FDCAN_PROTOCOL_ERROR_NO_CHANGE;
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
                              uint8_t reply[CAN_IMPEDANCE_FEEDBACK_SIZE]) {
  ++impedance_commands;
  last_impedance = *command;
  const CanImpedanceFeedback feedback = {.state = 8,
                                         .accepted = impedance_accepted,
                                         .position_rad = 12.5f,
                                         .velocity_rad_s = -35.25f,
                                         .iq_a = 1.25f,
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
  if (request_reinit_in_cmd) {
    assert(Can_Init(requested_new_node, requested_new_fd_mode));
  } else if (requested_new_node != 0) {
    assert(Can_Init(requested_new_node, true));
  }
  const size_t n = strlen(next_axis_reply);
  assert(n < capacity);
  memcpy(reply, next_axis_reply, n + 1u);
}

/* 核对自 before 起各类错误的增量，包括总计。 */
static void ExpectErrors(CanErrorCounts before, CanErrorCounts delta) {
  const CanErrorCounts after = Can_ErrorCounts();
  assert(after.total == Can_Errors());
  assert(after.total - before.total == delta.total);
  assert(after.tx_expired - before.tx_expired == delta.tx_expired);
  assert(after.tx_fifo_full - before.tx_fifo_full == delta.tx_fifo_full);
  assert(after.bus_off - before.bus_off == delta.bus_off);
  assert(after.rx_invalid - before.rx_invalid == delta.rx_invalid);
  assert(after.isotp_timeout - before.isotp_timeout == delta.isotp_timeout);
}

static void RunRealtimeTests(void) {
  use_fifo_queues = false;
  /* 节点号只接受 1..127；节点 127 的双过滤器分别为 0x27f 与 0x37f。 */
  assert(!Can_Init(0, true) && !Can_Init(128, true));
  assert(Can_Init(127, true) && Can_FdEnabled() && tdc_enabled &&
         filter_id == 0x27f && mgmt_filter_id == 0x37f);
  assert(filter_config[0] == FDCAN_FILTER_TO_RXFIFO0 &&
         filter_config[1] == FDCAN_FILTER_TO_RXFIFO1);
  /* 每次轮询最多处理 3 帧，剩余帧留在 FIFO。 */
  received = 5;
  Can_Poll();
  assert(commands == 3 && received == 2);
  Can_Poll();
  assert(commands == 5 && received == 0);
  /* 收到经典 CAN 2.0 帧时计错并拒绝，已执行的命令数保持不变。 */
  classic_frame = 1;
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
  classic_frame = 0;
  received = 1;
  Can_Poll();
  assert(commands == 6);
  /* 让桩报告发送 FIFO 无空位，检查错误计数增加。 */
  tx_free = 0;
  received = 1;
  Can_Poll();
  assert(Can_Errors() >= 3);
  /* 非 NO_CHANGE 的协议错误只计一次（包含 LEC 与 BRS 数据段 DLEC）。 */
  const unsigned previous = Can_Errors();
  last_error = 3;
  Can_Poll();
  assert(Can_Errors() == previous + 1);
  Can_Poll();
  assert(Can_Errors() == previous + 1);
  data_last_error = 3;
  Can_Poll();
  assert(Can_Errors() == previous + 2);
  Can_Poll();
  assert(Can_Errors() == previous + 2);
}

static void ExchangeViaHostIsoTpMode(unsigned node, bool fd_mode,
                                     const char* cmd, char* reply_out,
                                     size_t reply_cap) {
  uint8_t host_rx[PHASECHORD_REPLY_CAPACITY];
  IsoTp host;
  const IsoTpConfig cfg = {
      host_rx,
      sizeof(host_rx),
      2,
      0,
      250,
      250,
      fd_mode ? ISOTP_MAX_FRAME_SIZE : ISOTP_CLASSIC_FRAME_SIZE,
  };
  IsoTp_Init(&host, &cfg);
  assert(IsoTp_Send(&host, (const uint8_t*)cmd, strlen(cmd)));

  bool got_reply = false;
  for (int step = 0; step < 500 && !got_reply; ++step) {
    uint8_t frame[ISOTP_MAX_FRAME_SIZE];
    uint8_t frame_len = 0;
    while (IsoTp_NextTxFrame(&host, now, frame, &frame_len)) {
      PushRxFormat(rx1_q, &rx1_tail, 0x300u + node, frame, frame_len, fd_mode);
    }
    Can_Poll();
    uint32_t tx_id = 0;
    while (PopTx(&tx_id, frame, &frame_len)) {
      if (tx_id == 0x380u + node) {
        const uint32_t ev = IsoTp_OnFrame(&host, frame, frame_len, now);
        assert((ev & (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_TX_ERROR)) == 0);
        if (ev & ISOTP_EVENT_RX_COMPLETE) {
          got_reply = true;
        }
      }
    }
    ++now;
  }
  assert(got_reply);
  size_t len = 0;
  const uint8_t* rx = IsoTp_RxData(&host, &len);
  assert(len < reply_cap);
  memcpy(reply_out, rx, len);
  reply_out[len] = '\0';
  IsoTp_ConsumeRx(&host);
}

static void ExchangeViaHostIsoTp(unsigned node, const char* cmd,
                                 char* reply_out, size_t reply_cap) {
  ExchangeViaHostIsoTpMode(node, true, cmd, reply_out, reply_cap);
}

static void TestIsoTpCommandsAndPriority(void) {
  ResetMock();
  use_fifo_queues = true;
  assert(Can_Init(3, true));
  assert(filter_id == 0x203 && mgmt_filter_id == 0x303);

  /* 单帧命令经 64B CAN FD ISO-TP 进入 Axis_Command 并返回短 JSON。 */
  char reply[PHASECHORD_REPLY_CAPACITY];
  ExchangeViaHostIsoTp(3, "info", reply, sizeof(reply));
  assert(axis_cmd_calls == 1 && strcmp(last_axis_cmd, "info") == 0);
  assert(strcmp(reply, "{\"ok\":true}\n") == 0);
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* FD 扩展单帧命令（17B -> 20B 帧）+ 超长回复（1024 字节 JSON）。 */
  memset(next_axis_reply, 'x', 1020);
  memcpy(next_axis_reply, "{\"ok\":true,\"pad\":\"", 18);
  memcpy(next_axis_reply + 1020, "\"}\n", 4);
  ExchangeViaHostIsoTp(3, "set current_bandwidth_hz 1500\r\n", reply,
                       sizeof(reply));
  assert(axis_cmd_calls == 2 &&
         strcmp(last_axis_cmd, "set current_bandwidth_hz 1500") == 0);
  assert(strcmp(reply, next_axis_reply) == 0);
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 多帧主机命令（>62B）+ 超长回复。 */
  char long_cmd[80];
  memset(long_cmd, 'a', 76);
  memcpy(long_cmd, "set pad ", 8);
  long_cmd[76] = '\0';
  ExchangeViaHostIsoTp(3, long_cmd, reply, sizeof(reply));
  assert(axis_cmd_calls == 3 && strcmp(last_axis_cmd, long_cmd) == 0);
  assert(strcmp(reply, next_axis_reply) == 0);

  /* 经典 CAN 2.0 管理帧（RX FIFO1）必须被拒收并计错。 */
  const CanErrorCounts errors = Can_ErrorCounts();
  const uint8_t classic_info[8] = {0x04, 'i', 'n', 'f', 'o', 0, 0, 0};
  PushRxFormat(rx1_q, &rx1_tail, 0x303, classic_info, 8u, false);
  Can_Poll();
  assert(axis_cmd_calls == 3);
  ExpectErrors(errors, (CanErrorCounts){.total = 1, .rx_invalid = 1});

  /* 非法控制字符由 CAN 通道直接拒绝，不进入 Axis_Command。 */
  const unsigned before_calls = axis_cmd_calls;
  const char bad_cmd[5] = {'i', 'n', 0x01, 'o', '\n'};
  uint8_t host_rx[128];
  IsoTp host;
  const IsoTpConfig cfg = {host_rx, sizeof(host_rx), 2, 0, 250, 250};
  IsoTp_Init(&host, &cfg);
  assert(IsoTp_Send(&host, (const uint8_t*)bad_cmd, sizeof(bad_cmd)));
  for (int i = 0; i < 20 && !IsoTp_RxReady(&host); ++i) {
    uint8_t f[ISOTP_MAX_FRAME_SIZE];
    uint8_t flen = 0;
    while (IsoTp_NextTxFrame(&host, now, f, &flen)) {
      PushRx(rx1_q, &rx1_tail, 0x303, f, flen);
    }
    Can_Poll();
    uint32_t id = 0;
    while (PopTx(&id, f, &flen)) {
      if (id == 0x383) {
        (void)IsoTp_OnFrame(&host, f, flen, now);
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
  tx_head = tx_tail;
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);
}

static void TestSharedBufferContentionAndDeferredNodeSwitch(void) {
  ResetMock();
  use_fifo_queues = true;
  assert(Can_Init(4, true));
  /* 构造 > 62B 回复以覆盖多帧 FF/FC/CF 握手、等待 FC 超时与 Bus-Off 清理。 */
  SetLongReply();

  /* 串口占着共用回复缓冲时，CAN 收到的命令先暂停执行，释放后立即派发。 */
  assert(ReplyBuffer_Acquire(REPLY_OWNER_CONSOLE) != NULL);
  const uint8_t sf[8] = {0x04, 'i', 'n', 'f', 'o', 0, 0, 0};
  PushRx(rx1_q, &rx1_tail, 0x304, sf, 8);
  Can_Poll();
  assert(axis_cmd_calls == 0 && ReplyBuffer_Owner() == REPLY_OWNER_CONSOLE);

  ReplyBuffer_Release(REPLY_OWNER_CONSOLE);
  Can_Poll();
  assert(axis_cmd_calls == 1 && ReplyBuffer_Owner() == REPLY_OWNER_CAN);
  /* 读出 64B FF 并发回 FC(CTS)，再发 CF 结束。 */
  uint32_t tx_id = 0;
  uint8_t frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t flen = 0;
  assert(PopTx(&tx_id, frame, &flen) && tx_id == 0x384 &&
         flen == ISOTP_MAX_FRAME_SIZE && (frame[0] >> 4) == ISOTP_PCI_FF);
  const uint8_t cts[8] = {0x30, 2, 0};
  PushRx(rx1_q, &rx1_tail, 0x304, cts, 8);
  Can_Poll();
  assert(PopTx(&tx_id, frame, &flen) && tx_id == 0x384 && flen == 48u &&
         (frame[0] >> 4) == ISOTP_PCI_CF);
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);

  /* 经 CAN 修改 can_node_id：回复先走旧 ID（0x384），Tx FIFO 排空后才切到新
   * ID（7）。 */
  requested_new_node = 7;
  tx_free = 2; /* 模拟 Tx FIFO 中仍有待发出帧，未完全排空。 */
  uint8_t host_rx[256];
  IsoTp host;
  const IsoTpConfig cfg = {host_rx, sizeof(host_rx), 2, 0, 250, 250};
  IsoTp_Init(&host, &cfg);
  const char* cmd = "set can_node_id 7";
  assert(IsoTp_Send(&host, (const uint8_t*)cmd, strlen(cmd)));
  while (IsoTp_NextTxFrame(&host, now, frame, &flen)) {
    PushRx(rx1_q, &rx1_tail, 0x304, frame, flen);
  }
  Can_Poll();
  assert(strcmp(last_axis_cmd, "set can_node_id 7") == 0);
  /* Axis_Command 内调用了 Can_Init(7)，但此时过滤器仍保持旧节点 4。 */
  assert(filter_id == 0x204 && mgmt_filter_id == 0x304);
  while (PopTx(&tx_id, frame, &flen)) {
    assert(tx_id == 0x384);
    (void)IsoTp_OnFrame(&host, frame, flen, now);
  }
  /* 主机发 FC(CTS) 收完 95B 末帧，此时 tx_free=2 仍未排空。 */
  assert(IsoTp_NextTxFrame(&host, now, frame, &flen));
  PushRx(rx1_q, &rx1_tail, 0x304, frame, flen);
  Can_Poll();
  assert(PopTx(&tx_id, frame, &flen) && tx_id == 0x384);
  assert(IsoTp_OnFrame(&host, frame, flen, now) == ISOTP_EVENT_RX_COMPLETE);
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
  assert(Can_Init(5, true));
  assert(!Can_PeriodicFeedbackEnabled());

  /* 默认关闭时不主动发周期状态帧，但仍应答显式心跳请求。 */
  now += 200;
  Can_Poll();
  uint32_t tx_id = 0;
  uint8_t frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t flen = 0;
  assert(!PopTx(&tx_id, frame, &flen));

  const uint8_t hb[8] = {CAN_HEARTBEAT, 0, 0, 0, 0, 0, 0, 0};
  PushRx(rx0_q, &rx0_tail, 0x205, hb, 8);
  Can_Poll();
  assert(PopTx(&tx_id, frame, &flen) && tx_id == 0x285 && flen == 8u &&
         frame[2] == CAN_HEARTBEAT && frame[3] == 1);
  assert(!PopTx(&tx_id, frame, &flen));

  /* 开启后需等满 100 ms 才发出周期帧，有 ISO-TP
   * 待发时继续让路，关闭后立即停止。 */
  Can_SetPeriodicFeedback(true);
  assert(Can_PeriodicFeedbackEnabled());
  now += 99;
  Can_Poll();
  assert(!PopTx(&tx_id, frame, &flen));
  now += 1;
  Can_Poll();
  assert(PopTx(&tx_id, frame, &flen) && tx_id == 0x285 && flen == 8u &&
         frame[2] == CAN_STATUS && frame[3] == 1);

  Can_SetPeriodicFeedback(false);
  assert(!Can_PeriodicFeedbackEnabled());
  now += 200;
  Can_Poll();
  assert(!PopTx(&tx_id, frame, &flen));
}

static void StartNode(uint32_t tick) {
  ResetMock();
  use_fifo_queues = false;
  use_hardware_tx_fifo = true;
  now = tick;
  UpdateTxStatus();
  off = classic_frame = 0;
  incoming_opcode = CAN_HEARTBEAT;
  assert(Can_Init(127, true) && filter_id == 0x27f);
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
  const CanErrorCounts errors = Can_ErrorCounts();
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
  ExpectErrors(errors, (CanErrorCounts){.total = 2, .tx_expired = 2});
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

  const CanErrorCounts errors = Can_ErrorCounts();
  incoming_opcode = CAN_ESTOP;
  received = 1;
  Can_Poll();
  assert(last_command == CAN_ESTOP && commands == before + 7);
  ExpectErrors(errors, (CanErrorCounts){.total = 1, .tx_fifo_full = 1});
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
  const CanErrorCounts errors = Can_ErrorCounts();
  off = 1;
  Can_Poll();
  ExpectErrors(errors, (CanErrorCounts){.total = 1, .bus_off = 1});
  now = 699;
  Can_Poll();
  assert(starts == old_starts && registers.TXBRP == FDCAN_TX_BUFFER0);
  now = 700;
  stop_fails = true;
  Can_Poll();
  assert(starts == old_starts && stops == old_stops + 1);
  assert(registers.TXBRP == FDCAN_TX_BUFFER0 && received == 1 &&
         commands == old_commands);
  /* 停止外设失败不归类，持续离线不重复计 Bus-Off。 */
  ExpectErrors(errors, (CanErrorCounts){.total = 2, .bus_off = 1});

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
  const CanErrorCounts errors = Can_ErrorCounts();
  const unsigned old_commands = commands;
  classic_frame = 1;
  received = 1;
  Can_Poll();
  assert(commands == old_commands);
  ExpectErrors(errors, (CanErrorCounts){.total = 1, .rx_invalid = 1});
  /* 总线协议错误不归类。 */
  last_error = 3;
  Can_Poll();
  ExpectErrors(errors, (CanErrorCounts){.total = 2, .rx_invalid = 1});
  Can_Poll();
  ExpectErrors(errors, (CanErrorCounts){.total = 2, .rx_invalid = 1});
}

static void TestIsoTpErrorCauses(void) {
  ResetMock();
  use_fifo_queues = true;
  assert(Can_Init(5, true));
  CanErrorCounts errors = Can_ErrorCounts();
  uint32_t id = 0;
  uint8_t frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t len = 0;

  /* 首帧声明 100 字节，随后连续帧序号错误或迟迟不到。 */
  uint8_t first[ISOTP_MAX_FRAME_SIZE] = {0x10, 100};
  uint8_t bad_sn[ISOTP_MAX_FRAME_SIZE] = {0x23};
  memset(first + 2, 'a', sizeof(first) - 2);
  PushRx(rx1_q, &rx1_tail, 0x305, first, sizeof(first));
  Can_Poll();
  assert(PopTx(&id, frame, &len) && id == 0x385 && frame[0] == 0x30);
  PushRx(rx1_q, &rx1_tail, 0x305, bad_sn, sizeof(bad_sn));
  Can_Poll();
  ExpectErrors(errors, (CanErrorCounts){.total = 1, .rx_invalid = 1});

  PushRx(rx1_q, &rx1_tail, 0x305, first, sizeof(first));
  Can_Poll();
  assert(PopTx(&id, frame, &len));
  now += 250;
  Can_Poll();
  ExpectErrors(errors, (CanErrorCounts){
                           .total = 2, .rx_invalid = 1, .isotp_timeout = 1});

  /* 长回复发出首帧后等不到流控帧，或对端以溢出流控中止。 */
  errors = Can_ErrorCounts();
  SetLongReply();
  const uint8_t info[8] = {0x04, 'i', 'n', 'f', 'o', 0, 0, 0};
  PushRx(rx1_q, &rx1_tail, 0x305, info, sizeof(info));
  Can_Poll();
  assert(PopTx(&id, frame, &len) && ReplyBuffer_Owner() == REPLY_OWNER_CAN);
  now += 250;
  Can_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);
  ExpectErrors(errors, (CanErrorCounts){.total = 1, .isotp_timeout = 1});

  const uint8_t overflow[8] = {0x32, 0, 0, 0, 0, 0, 0, 0};
  PushRx(rx1_q, &rx1_tail, 0x305, info, sizeof(info));
  Can_Poll();
  assert(PopTx(&id, frame, &len));
  PushRx(rx1_q, &rx1_tail, 0x305, overflow, sizeof(overflow));
  Can_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_NONE);
  ExpectErrors(errors, (CanErrorCounts){.total = 2, .isotp_timeout = 1});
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
  assert(!Can_Init(126, true));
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
  assert(Can_Init(5, true));
  /* 构造 > 62B 回复以进入 WAIT_FC，验证 250 ms 超时回收与缓冲区释放。 */
  SetLongReply();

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
  uint8_t frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t flen = 0;
  assert(PopTx(&id, frame, &flen) && PopTx(&id, frame, &flen));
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
  assert(PopTx(&id, frame, &flen) && id == 0x285 && flen == 8u &&
         frame[2] == CAN_HEARTBEAT);
}

static void TestImpedanceChannel(void) {
  for (unsigned node = 1; node <= 127; node += 126) {
    ResetMock();
    use_fifo_queues = true;
    assert(Can_Init(node, true));
    assert(realtime_filter_type == FDCAN_FILTER_DUAL &&
           impedance_filter_id == CAN_IMPEDANCE_COMMAND_ID_BASE + node);
    const CanImpedanceCommand command = {12.5f, -35.25f, 4.75f, 0.125f, -1.25f};
    uint8_t data[CAN_IMPEDANCE_COMMAND_SIZE];
    assert(CanImpedance_EncodeCommand(&command, data));
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data,
           CAN_IMPEDANCE_COMMAND_SIZE);
    Can_Poll();
    assert(
        impedance_commands == 1 && commands == 0 &&
        last_impedance.position_rad == command.position_rad &&
        last_impedance.velocity_rad_s == command.velocity_rad_s &&
        last_impedance.stiffness_nm_per_rad == command.stiffness_nm_per_rad &&
        last_impedance.damping_nm_s_per_rad == command.damping_nm_s_per_rad &&
        last_impedance.feedforward_torque_nm == command.feedforward_torque_nm);
    uint32_t id;
    uint8_t rx_buf[ISOTP_MAX_FRAME_SIZE];
    uint8_t rx_len = 0;
    CanImpedanceFeedback feedback;
    assert(PopTx(&id, rx_buf, &rx_len) &&
           id == CAN_IMPEDANCE_FEEDBACK_ID_BASE + node &&
           rx_len == CAN_IMPEDANCE_FEEDBACK_SIZE);
    assert(CanImpedance_DecodeFeedback(rx_buf, &feedback) &&
           feedback.accepted && feedback.state == 8 &&
           feedback.position_valid && feedback.position_rad == 12.5f &&
           feedback.velocity_rad_s == -35.25f && feedback.iq_a == 1.25f);

    /* 拒绝也返回 16B 测量，不能把收到完整帧当作命令已生效。 */
    impedance_accepted = false;
    assert(CanImpedance_EncodeCommand(&command, data));
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data,
           CAN_IMPEDANCE_COMMAND_SIZE);
    Can_Poll();
    assert(PopTx(&id, rx_buf, &rx_len) &&
           rx_len == CAN_IMPEDANCE_FEEDBACK_SIZE &&
           CanImpedance_DecodeFeedback(rx_buf, &feedback) &&
           !feedback.accepted && impedance_commands == 2);

    /* 拒绝异节点帧、错误长度（8B/16B）、经典 CAN 帧与含 NaN 的 20B 帧。 */
    const CanErrorCounts before = Can_ErrorCounts();
    const unsigned foreign = node == 1 ? 2 : 1;
    uint8_t nan_cmd[CAN_IMPEDANCE_COMMAND_SIZE];
    memcpy(nan_cmd, data, sizeof(nan_cmd));
    nan_cmd[2] = 0xc0u;
    nan_cmd[3] = 0x7fu;
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + foreign, data,
           CAN_IMPEDANCE_COMMAND_SIZE);
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data, 8u);
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data, 16u);
    PushRxFormat(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data,
                 8u, false);
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, nan_cmd,
           CAN_IMPEDANCE_COMMAND_SIZE);
    PushRx(rx0_q, &rx0_tail, 0x200u + foreign, data, 8u);
    Can_Poll();
    Can_Poll();
    assert(impedance_commands == 2 && commands == 0 && tx_head == tx_tail);
    ExpectErrors(before, (CanErrorCounts){.total = 6, .rx_invalid = 6});

    /* Tx 满只丢反馈，仍消费设定；沿用实时回执计错语义。 */
    tx_free = 0;
    assert(CanImpedance_EncodeCommand(&command, data));
    PushRx(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + node, data,
           CAN_IMPEDANCE_COMMAND_SIZE);
    Can_Poll();
    assert(impedance_commands == 3);
    ExpectErrors(before, (CanErrorCounts){
                             .total = 7, .rx_invalid = 6, .tx_fifo_full = 1});
  }
}

static void TestClassicCan2Mode(void) {
  ResetMock();
  use_fifo_queues = true;
  assert(Can_Init(6, false));
  assert(!Can_FdEnabled() && hfdcan1.Init.FrameFormat == FDCAN_FRAME_CLASSIC &&
         !tdc_enabled);
  assert(realtime_filter_type == FDCAN_FILTER_MASK && filter_id == 0x206 &&
         impedance_filter_id == 0x7ffU && mgmt_filter_id == 0x306);

  /* 1. 经典 8B 实时帧往返。 */
  const uint8_t hb[8] = {CAN_HEARTBEAT, 0, 0, 0, 0, 0, 0, 0};
  PushRxFormat(rx0_q, &rx0_tail, 0x206, hb, 8u, false);
  Can_Poll();
  uint32_t tx_id = 0;
  uint8_t out[ISOTP_MAX_FRAME_SIZE];
  uint8_t out_len = 0;
  assert(commands == 1 && PopTx(&tx_id, out, &out_len) && tx_id == 0x286 &&
         out_len == 8u && out[2] == CAN_HEARTBEAT);

  /* 2. 经典 8B ISO-TP 短/长命令往返（>6B 走多帧 FF+CF）。 */
  char reply[PHASECHORD_REPLY_CAPACITY];
  memset(next_axis_reply, 'k', 120);
  memcpy(next_axis_reply, "{\"ok\":true,\"pad\":\"", 18);
  memcpy(next_axis_reply + 120, "\"}\n", 4);
  ExchangeViaHostIsoTpMode(6, false, "set can_fd 0", reply, sizeof(reply));
  assert(axis_cmd_calls == 1 && strcmp(last_axis_cmd, "set can_fd 0") == 0);
  assert(strcmp(reply, next_axis_reply) == 0);

  /* 3. 经典模式拒绝 FD 管理帧、FD 实时帧、阻抗帧，且不累计 BRS DLEC 错误。 */
  const unsigned err_before = Can_Errors();
  const uint8_t fd_info[12] = {0x00, 0x09, '1', '2', '3', '4',
                               '5',  '6',  '7', '8', '9', 0};
  const uint8_t imp_cmd[20] = {0};
  PushRxFormat(rx1_q, &rx1_tail, 0x306, fd_info, 12u, true);
  PushRxFormat(rx0_q, &rx0_tail, 0x206, hb, 8u, true);
  PushRxFormat(rx0_q, &rx0_tail, CAN_IMPEDANCE_COMMAND_ID_BASE + 6u, imp_cmd,
               8u, false);
  Can_Poll();
  assert(commands == 1 && axis_cmd_calls == 1 && impedance_commands == 0 &&
         Can_Errors() == err_before + 3u);
  data_last_error = 4;
  Can_Poll();
  assert(Can_Errors() == err_before + 3u);
  last_error = 4;
  Can_Poll();
  assert(Can_Errors() == err_before + 4u);

  /* 4. 经典模式下经 CAN 命令将 can_fd 切回 1：回复先走经典 8B，排空后切
   * FD+TDC。 */
  static const char ok_reply[] = "{\"o\":1}";
  memcpy(next_axis_reply, ok_reply, sizeof(ok_reply));
  request_reinit_in_cmd = true;
  requested_new_node = 6;
  requested_new_fd_mode = true;
  tx_free = 2;
  const uint8_t sf_fd1[8] = {0x07, 's', 'e', 't', ' ', 'f', 'd', '1'};
  PushRxFormat(rx1_q, &rx1_tail, 0x306, sf_fd1, 8u, false);
  Can_Poll();
  /* 仍处于经典模式直到 Tx FIFO 排空。 */
  assert(!Can_FdEnabled() && hfdcan1.Init.FrameFormat == FDCAN_FRAME_CLASSIC);
  assert(PopTx(&tx_id, out, &out_len) && tx_id == 0x386 && out_len == 8u);
  tx_free = 3;
  Can_Poll();
  assert(Can_FdEnabled() && hfdcan1.Init.FrameFormat == FDCAN_FRAME_FD_BRS &&
         tdc_enabled && realtime_filter_type == FDCAN_FILTER_DUAL);
}

static void TestPeriodicTelemetryDuringTxWaitFc(void) {
  ResetMock();
  use_fifo_queues = true;
  assert(Can_Init(3, true));
  Can_SetPeriodicFeedback(true);
  tx_free = kTxSlots;
  SetLongReply();

  /* 发出单帧管理命令触发多帧 FD 回复，Can_Poll 发送首帧后进入 TX_WAIT_FC。 */
  const uint8_t sf_info[8] = {0x04, 'i', 'n', 'f', 'o', 0, 0, 0};
  PushRxFormat(rx1_q, &rx1_tail, 0x303, sf_info, 8u, true);
  Can_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_CAN);

  uint8_t host_rx[256];
  IsoTp host;
  const IsoTpConfig cfg = {
      host_rx, sizeof(host_rx), 0, 0, 250, 250, ISOTP_MAX_FRAME_SIZE,
  };
  IsoTp_Init(&host, &cfg);

  uint32_t tx_id = 0;
  uint8_t out[ISOTP_MAX_FRAME_SIZE];
  uint8_t out_len = 0;
  assert(PopTx(&tx_id, out, &out_len) && tx_id == 0x383 &&
         (out[0] & 0xF0u) == 0x10u);
  const uint32_t ff_ev = IsoTp_OnFrame(&host, out, out_len, now);
  assert((ff_ev & (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_TX_ERROR)) == 0u);
  /* 取走主机自动排队的 FC 帧，延后发送以维持固件处于 TX_WAIT_FC。 */
  uint8_t fc_frame[ISOTP_MAX_FRAME_SIZE];
  uint8_t fc_len = 0;
  assert(IsoTp_NextTxFrame(&host, now, fc_frame, &fc_len));
  assert(tx_head == tx_tail);

  /* 等待流控期间超过周期遥测间隔且 Tx FIFO 全空：允许发送周期状态帧，
     但不得中断在途 ISO-TP 会话或提前释放 ReplyBuffer。 */
  now += 100u;
  tx_free = kTxSlots;
  Can_Poll();
  assert(ReplyBuffer_Owner() == REPLY_OWNER_CAN);
  assert(PopTx(&tx_id, out, &out_len) && tx_id == 0x283 && out_len == 8u &&
         out[2] == CAN_STATUS);

  /* 回送 FC 帧后，剩余连续帧完整到达并释放共用回复缓冲。 */
  PushRxFormat(rx1_q, &rx1_tail, 0x303, fc_frame, fc_len, true);
  bool done = false;
  for (int step = 0; step < 32 && !done; ++step) {
    Can_Poll();
    while (PopTx(&tx_id, out, &out_len)) {
      if (tx_id == 0x383) {
        const uint32_t ev = IsoTp_OnFrame(&host, out, out_len, now);
        assert((ev & (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_TX_ERROR)) == 0u);
        if (ev & ISOTP_EVENT_RX_COMPLETE) {
          done = true;
        }
      }
    }
    ++now;
  }
  assert(done && ReplyBuffer_Owner() == REPLY_OWNER_NONE);
  size_t rx_len = 0;
  const uint8_t* rx = IsoTp_RxData(&host, &rx_len);
  assert(rx_len == strlen(next_axis_reply) &&
         memcmp(rx, next_axis_reply, rx_len) == 0);
  IsoTp_ConsumeRx(&host);
}

int main(void) {
  RunRealtimeTests();
  TestImpedanceChannel();
  TestIsoTpCommandsAndPriority();
  TestSharedBufferContentionAndDeferredNodeSwitch();
  TestPeriodicTelemetrySwitch();
  TestPeriodicTelemetryDuringTxWaitFc();
  TestExpiredHead();
  TestOverdueHeadsAcrossTickWrap();
  TestHeadCompletesBeforeAbort();
  TestPeriodicFeedbackLeavesRoomForReplies();
  TestReceiveQuotaAndCongestedEstop();
  TestBusOffRetriesFailedStopBeforeFlushing();
  TestInvalidFramesAndProtocolErrors();
  TestIsoTpErrorCauses();
  TestInitStopFailureDisablesPolling();
  TestManagementFrameKeepsIsoTpLifetime();
  TestClassicCan2Mode();
  return 0;
}
