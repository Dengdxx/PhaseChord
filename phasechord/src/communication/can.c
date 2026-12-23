/** @file can.c
 *  @brief 轮询 FDCAN FD 实时控制通道与 ISO-TP
 * 管理通道，发送回执并处理总线错误。
 */

#include "communication/can.h"

#include <string.h>

#include "communication/can_protocol.h"
#include "communication/console.h"
#include "communication/isotp.h"
#include "communication/reply_buffer.h"
#include "fdcan.h"

enum {
  TX_SLOTS = 3,
  FEEDBACK_PERIOD_MS = 100,
  CAN_CMD_CAPACITY = 128,
  ISOTP_TIMEOUT_MS = 250,
  ISOTP_RX_BLOCK_SIZE = 2,
  ISOTP_RX_STMIN = 0
};

static unsigned node_id; /* Can_Init 成功后使用，未初始化时为 0。 */
static bool fd_enabled =
    true; /* true=CAN FD 1M/5M BRS，false=经典 CAN 2.0 1M。 */
static bool
    pending_reinit; /* CAN 命令回调改节点号或模式时暂存，待排空后应用。 */
static unsigned pending_node_id;
static bool pending_fd_mode = true;
static CanErrorCounts errors;
static bool running; /* FDCAN1 已配置并启动，Can_Poll 才收发。 */
static bool periodic_feedback_enabled; /* 默认关闭，由 telemetry 命令开启。 */
static bool in_can_command; /* 当前处于 CAN 管理命令回调，禁止当场重配。 */
static bool waiting_reinit_drain; /* 正在等待旧节点最后一条回复排空 Tx FIFO。 */
static uint32_t reinit_wait_ms; /* 开始等待 Tx FIFO 排空的 HAL_GetTick 时刻。 */
static uint32_t
    last_feedback_ms;        /* 上次尝试发送周期状态帧的 HAL_GetTick 时刻。 */
static uint32_t recovery_ms; /* 本次 Bus-Off 的初检或最近一次重同步尝试时刻。 */
static bool bus_off;         /* 已处于 Bus-Off，用于每次故障只计一次。 */
static uint32_t queued_ms[TX_SLOTS];
static uint32_t
    feedback_slots; /* 槽最近一次入队为实时回执，管理帧使用 ISO-TP 超时。 */
static uint32_t cancel_requested; /* 每个物理槽本次入队是否已申请取消。 */
static uint8_t isotp_rx_buf[CAN_CMD_CAPACITY];
static IsoTp isotp;
static char* cmd_reply; /* 当前 CAN 回复持有的共用前台缓冲，非空表示占用中。 */

/* 计入一次已归类的错误；其余错误只累加 errors.total。 */
static void CountError(uint32_t* kind) {
  ++errors.total;
  ++*kind;
}

static uint8_t DlcToLength(uint32_t dlc) {
  static const uint8_t table[16] = {0u, 1u,  2u,  3u,  4u,  5u,  6u,  7u,
                                    8u, 12u, 16u, 20u, 24u, 32u, 48u, 64u};
  return dlc < 16u ? table[dlc] : 0u;
}

static uint32_t LengthToDlc(uint8_t len) {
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
      return UINT32_MAX;
  }
}

static void ReleaseReplyBuffer(void) {
  if (cmd_reply) {
    ReplyBuffer_Release(REPLY_OWNER_CAN);
    cmd_reply = NULL;
  }
}

static void InitIsoTp(bool fd_mode) {
  const IsoTpConfig config = {
      isotp_rx_buf,
      sizeof(isotp_rx_buf),
      ISOTP_RX_BLOCK_SIZE,
      ISOTP_RX_STMIN,
      ISOTP_TIMEOUT_MS,
      ISOTP_TIMEOUT_MS,
      fd_mode ? ISOTP_MAX_FRAME_SIZE : ISOTP_CLASSIC_FRAME_SIZE,
  };
  IsoTp_Init(&isotp, &config);
}

bool Can_Init(unsigned node, bool fd_mode) {
  if (in_can_command) {
    if (node < 1U || node > 127U) {
      return false;
    }
    if (node == node_id && fd_mode == fd_enabled) {
      pending_reinit = false;
      pending_node_id = 0U;
    } else {
      pending_reinit = true;
      pending_node_id = node;
      pending_fd_mode = fd_mode;
    }
    return true;
  }
  ReleaseReplyBuffer();
  pending_reinit = false;
  pending_node_id = 0U;
  waiting_reinit_drain = false;
  /* 先退出软件收发状态，再校验新节点号，避免失败后继续使用旧地址。 */
  if (running) {
    running = false;
    if (HAL_FDCAN_Stop(&hfdcan1) != HAL_OK) {
      ++errors.total;
      return false;
    }
  }
  if (node < 1U || node > 127U) {
    return false;
  }
  InitIsoTp(fd_mode);
  hfdcan1.Init.FrameFormat = fd_mode ? FDCAN_FRAME_FD_BRS : FDCAN_FRAME_CLASSIC;
  if (HAL_FDCAN_Init(&hfdcan1) != HAL_OK) {
    ++errors.total;
    return false;
  }
  /* HAL_FDCAN_Init 在 FD_BRS 下会重写 DBTP 清除 TDC，需紧接着重配或关闭 TDC。
   */
  if (fd_mode) {
    if (HAL_FDCAN_ConfigTxDelayCompensation(&hfdcan1, 25U, 0U) != HAL_OK ||
        HAL_FDCAN_EnableTxDelayCompensation(&hfdcan1) != HAL_OK) {
      ++errors.total;
      return false;
    }
  } else if (HAL_FDCAN_DisableTxDelayCompensation(&hfdcan1) != HAL_OK) {
    ++errors.total;
    return false;
  }

  FDCAN_FilterTypeDef real_filter = {0};
  real_filter.IdType = FDCAN_STANDARD_ID;
  real_filter.FilterIndex = 0;
  real_filter.FilterConfig = FDCAN_FILTER_TO_RXFIFO0;
  if (fd_mode) {
    /* FD 模式双 ID 精确匹配：实时命令和阻抗设定均进入 FIFO0。 */
    real_filter.FilterType = FDCAN_FILTER_DUAL;
    real_filter.FilterID1 = CAN_COMMAND_ID_BASE + node;
    real_filter.FilterID2 = CAN_IMPEDANCE_COMMAND_ID_BASE + node;
  } else {
    /* 经典 CAN 2.0 仅接收 0x200+node 实时命令，拒绝 0x100+node 阻抗帧。 */
    real_filter.FilterType = FDCAN_FILTER_MASK;
    real_filter.FilterID1 = CAN_COMMAND_ID_BASE + node;
    real_filter.FilterID2 = 0x7ffU;
  }

  FDCAN_FilterTypeDef mgmt_filter = {0};
  mgmt_filter.IdType = FDCAN_STANDARD_ID;
  mgmt_filter.FilterIndex = 1;
  mgmt_filter.FilterType = FDCAN_FILTER_MASK;
  mgmt_filter.FilterConfig = FDCAN_FILTER_TO_RXFIFO1;
  /* 掩码 0x7ff 要求 11 位全等：只让本节点的 ISO-TP 管理帧进入 FIFO1。 */
  mgmt_filter.FilterID1 = CAN_MGMT_COMMAND_ID_BASE + node;
  mgmt_filter.FilterID2 = 0x7ff;

  /* 其余标准/扩展帧和远程帧一律拒绝；任一步失败都不进入 running。 */
  if (HAL_FDCAN_ConfigFilter(&hfdcan1, &real_filter) != HAL_OK ||
      HAL_FDCAN_ConfigFilter(&hfdcan1, &mgmt_filter) != HAL_OK ||
      HAL_FDCAN_ConfigGlobalFilter(&hfdcan1, FDCAN_REJECT, FDCAN_REJECT,
                                   FDCAN_REJECT_REMOTE,
                                   FDCAN_REJECT_REMOTE) != HAL_OK ||
      HAL_FDCAN_Start(&hfdcan1) != HAL_OK) {
    ++errors.total;
    return false;
  }
  node_id = node;
  fd_enabled = fd_mode;
  bus_off = false;
  feedback_slots = cancel_requested = 0;
  last_feedback_ms = HAL_GetTick();
  running = true;
  return true;
}

bool Can_FdEnabled(void) { return fd_enabled; }

void Can_SetPeriodicFeedback(bool enabled) {
  periodic_feedback_enabled = enabled;
  if (enabled) {
    last_feedback_ms = HAL_GetTick();
  }
}

bool Can_PeriodicFeedbackEnabled(void) { return periodic_feedback_enabled; }

uint32_t Can_Errors(void) { return errors.total; }

CanErrorCounts Can_ErrorCounts(void) { return errors; }

/* FIFO 只取消队头，其他槽的取消不会回收空间（RM0440，Tx FIFO）。
 * 本前台是唯一入队者，读取队头到申请取消之间不会重用该槽。外设完成取消前
 * 不重复申请，也不等待；已上总线的帧仍可能完成发送。管理帧沿用 250 ms 超时，
 * 同时回收外设中的旧分片，避免软件会话结束后仍占住队头。
 */
static void ExpireQueuedFrame(uint32_t now) {
  const unsigned head =
      (hfdcan1.Instance->TXFQS & FDCAN_TXFQS_TFGI) >> FDCAN_TXFQS_TFGI_Pos;
  const uint32_t mask = 1U << head;
  const uint32_t timeout =
      (feedback_slots & mask) ? FEEDBACK_PERIOD_MS : ISOTP_TIMEOUT_MS;
  if ((cancel_requested & mask) ||
      !HAL_FDCAN_IsTxBufferMessagePending(&hfdcan1, mask) ||
      now - queued_ms[head] < timeout) {
    return;
  }
  if (HAL_FDCAN_AbortTxRequest(&hfdcan1, mask) == HAL_OK) {
    cancel_requested |= mask;
  }
  CountError(&errors.tx_expired);
}

/* 成功入队后登记实际物理槽；槽重用时须清除上一代的类型和取消标记。 */
static void RecordQueuedFrame(bool feedback) {
  const uint32_t mask = HAL_FDCAN_GetLatestTxFifoQRequestBuffer(&hfdcan1);
  if (feedback) {
    feedback_slots |= mask;
  } else {
    feedback_slots &= ~mask;
  }
  for (unsigned slot = 0; slot < TX_SLOTS; ++slot) {
    if (mask & (1U << slot)) {
      queued_ms[slot] = HAL_GetTick();
    }
  }
  cancel_requested &= ~mask;
}

/* 尝试把回执送进 Tx FIFO；队列满时放弃这一帧，避免阻塞前台。 */
static void SendRealtimeFrame(uint32_t identifier, uint8_t* data, uint8_t len) {
  const uint32_t dlc = LengthToDlc(len);
  if ((!fd_enabled && len > ISOTP_CLASSIC_FRAME_SIZE) || dlc == UINT32_MAX) {
    ++errors.total;
    return;
  }
  if (HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) == 0U) {
    CountError(&errors.tx_fifo_full);
    return;
  }
  FDCAN_TxHeaderTypeDef header = {0};
  header.Identifier = identifier;
  header.IdType = FDCAN_STANDARD_ID;
  header.TxFrameType = FDCAN_DATA_FRAME;
  header.DataLength = dlc;
  header.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
  header.BitRateSwitch = fd_enabled ? FDCAN_BRS_ON : FDCAN_BRS_OFF;
  header.FDFormat = fd_enabled ? FDCAN_FD_CAN : FDCAN_CLASSIC_CAN;
  header.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
  if (HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, &header, data) != HAL_OK) {
    ++errors.total;
    return;
  }
  RecordQueuedFrame(true);
}

static void Feedback(uint8_t opcode, bool accepted) {
  uint8_t data[8];
  Axis_CanFeedback(data);
  data[2] = opcode;
  data[3] = accepted ? 1 : 0;
  SendRealtimeFrame(CAN_REPLY_ID_BASE + node_id, data, sizeof(data));
}

static bool SendMgmtFrame(uint8_t* frame, uint8_t frame_len) {
  const uint32_t dlc = LengthToDlc(frame_len);
  if ((!fd_enabled && frame_len > ISOTP_CLASSIC_FRAME_SIZE) ||
      dlc == UINT32_MAX || HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) == 0U) {
    return false;
  }
  FDCAN_TxHeaderTypeDef header = {0};
  header.Identifier = CAN_MGMT_REPLY_ID_BASE + node_id;
  header.IdType = FDCAN_STANDARD_ID;
  header.TxFrameType = FDCAN_DATA_FRAME;
  header.DataLength = dlc;
  header.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
  header.BitRateSwitch = fd_enabled ? FDCAN_BRS_ON : FDCAN_BRS_OFF;
  header.FDFormat = fd_enabled ? FDCAN_FD_CAN : FDCAN_CLASSIC_CAN;
  header.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
  if (HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, &header, frame) != HAL_OK) {
    return false;
  }
  RecordQueuedFrame(false);
  return true;
}

/* 剥离末尾可选 CR/LF 后校验 1..127 字节可打印 ASCII，合法时写入 NUL 结尾行。 */
static bool CopyValidCommandLine(const uint8_t* raw, size_t len,
                                 char line[CAN_CMD_CAPACITY]) {
  while (len > 0U && (raw[len - 1U] == '\n' || raw[len - 1U] == '\r')) {
    --len;
  }
  if (len == 0U || len >= CAN_CMD_CAPACITY) {
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    if (raw[i] < 32U || raw[i] >= 127U) {
      return false;
    }
    line[i] = (char)raw[i];
  }
  line[len] = '\0';
  return true;
}

static void ProcessManagementCommand(void) {
  if (!IsoTp_RxReady(&isotp) || IsoTp_TxBusy(&isotp) || cmd_reply) {
    return;
  }
  cmd_reply = ReplyBuffer_Acquire(REPLY_OWNER_CAN);
  if (!cmd_reply) {
    /* 共用回复缓冲被串口 DMA 占用，保留已收齐的命令待下轮继续尝试。 */
    return;
  }
  size_t raw_len = 0;
  const uint8_t* raw = IsoTp_RxData(&isotp, &raw_len);
  char line[CAN_CMD_CAPACITY];
  const bool valid = CopyValidCommandLine(raw, raw_len, line);
  IsoTp_ConsumeRx(&isotp);
  if (valid) {
    cmd_reply[0] = '\0';
    in_can_command = true;
    Axis_Command(line, cmd_reply, PHASECHORD_REPLY_CAPACITY);
    in_can_command = false;
    if (cmd_reply[0] == '\0') {
      static const char overflow[] =
          "{\"ok\":false,\"error\":\"reply overflow\"}\n";
      memcpy(cmd_reply, overflow, sizeof(overflow));
    }
  } else {
    static const char invalid[] =
        "{\"ok\":false,\"error\":\"invalid command\"}\n";
    memcpy(cmd_reply, invalid, sizeof(invalid));
  }
  if (!IsoTp_Send(&isotp, (const uint8_t*)cmd_reply, strlen(cmd_reply))) {
    ++errors.total;
    ReleaseReplyBuffer();
  }
}

void Can_Poll(void) {
  if (!running) {
    return;
  }
  const uint32_t now = HAL_GetTick();
  FDCAN_ProtocolStatusTypeDef protocol;
  if (HAL_FDCAN_GetProtocolStatus(&hfdcan1, &protocol) != HAL_OK) {
    ++errors.total;
    return;
  }
  /* 读取 PSR 后 LEC 与 DLEC 均变为 NO_CHANGE；经典模式仅看 LEC，FD 模式兼看
   * DLEC。 */
  const bool lec_error =
      protocol.LastErrorCode != FDCAN_PROTOCOL_ERROR_NONE &&
      protocol.LastErrorCode != FDCAN_PROTOCOL_ERROR_NO_CHANGE;
  const bool dlec_error =
      fd_enabled && protocol.DataLastErrorCode != FDCAN_PROTOCOL_ERROR_NONE &&
      protocol.DataLastErrorCode != FDCAN_PROTOCOL_ERROR_NO_CHANGE;
  if (lec_error || dlec_error) {
    ++errors.total;
  }
  if (protocol.BusOff) {
    if (!bus_off) {
      CountError(&errors.bus_off);
      recovery_ms = now;
      /* 进入 Bus-Off 时丢弃在途 ISO-TP 会话并释放共用回复缓冲。 */
      IsoTp_Reset(&isotp);
      ReleaseReplyBuffer();
      waiting_reinit_drain = false;
    }
    bus_off = true;
    if (now - recovery_ms >= FEEDBACK_PERIOD_MS) {
      recovery_ms = now;
      /* 重新进入总线同步；期间若轴已因远程命令超时锁存，仍须显式 clear/start。
       */
      if (HAL_FDCAN_Stop(&hfdcan1) != HAL_OK) {
        ++errors.total;
      } else {
        /* Stop 置 CCE，清除硬件收发 FIFO；同步丢弃旧槽的寿命与取消标记。 */
        feedback_slots = cancel_requested = 0;
        if (HAL_FDCAN_Start(&hfdcan1) != HAL_OK) {
          ++errors.total;
        }
      }
    }
    return;
  }
  bus_off = false;
  ExpireQueuedFrame(now);

  /* 1. 优先消费 RX FIFO0 的实时控制帧（每轮最多 3
   * 帧，严格匹配当前模式帧格式）。 */
  const uint32_t expected_format =
      fd_enabled ? FDCAN_FD_CAN : FDCAN_CLASSIC_CAN;
  for (unsigned i = 0;
       i < TX_SLOTS && HAL_FDCAN_GetRxFifoFillLevel(&hfdcan1, FDCAN_RX_FIFO0);
       ++i) {
    FDCAN_RxHeaderTypeDef header;
    uint8_t data[ISOTP_MAX_FRAME_SIZE];
    if (HAL_FDCAN_GetRxMessage(&hfdcan1, FDCAN_RX_FIFO0, &header, data) !=
        HAL_OK) {
      ++errors.total;
      break;
    }
    if (header.IdType != FDCAN_STANDARD_ID ||
        header.RxFrameType != FDCAN_DATA_FRAME ||
        header.FDFormat != expected_format) {
      CountError(&errors.rx_invalid);
      continue;
    }
    const uint8_t len = DlcToLength(header.DataLength);
    if (header.Identifier == CAN_IMPEDANCE_COMMAND_ID_BASE + node_id) {
      CanImpedanceCommand command;
      uint8_t reply[CAN_IMPEDANCE_FEEDBACK_SIZE];
      if (!fd_enabled || len != CAN_IMPEDANCE_COMMAND_SIZE ||
          !CanImpedance_DecodeCommand(data, &command)) {
        CountError(&errors.rx_invalid);
        continue;
      }
      (void)Axis_CanImpedanceCommand(&command, reply);
      SendRealtimeFrame(CAN_IMPEDANCE_FEEDBACK_ID_BASE + node_id, reply,
                        sizeof(reply));
    } else {
      uint8_t opcode;
      float value;
      if (header.Identifier != CAN_COMMAND_ID_BASE + node_id ||
          len != CAN_COMMAND_SIZE || !Can_Decode(data, &opcode, &value)) {
        CountError(&errors.rx_invalid);
        continue;
      }
      Feedback(opcode, Axis_CanCommand(opcode, value, &data[1]));
    }
  }

  /* 2. 轮询 ISO-TP 超时，TX 超时释放共用回复缓冲。 */
  const uint32_t timeout_events = IsoTp_PollTimeouts(&isotp, now);
  if (timeout_events & ISOTP_EVENT_RX_ERROR) {
    CountError(&errors.isotp_timeout);
  }
  if (timeout_events & ISOTP_EVENT_TX_ERROR) {
    CountError(&errors.isotp_timeout);
    ReleaseReplyBuffer();
  }

  /* 3. 未等待节点号切换排空时，消费 RX FIFO1 并派发已收齐的管理命令。 */
  if (!waiting_reinit_drain) {
    for (unsigned i = 0; i < TX_SLOTS && !IsoTp_RxReady(&isotp) &&
                         HAL_FDCAN_GetRxFifoFillLevel(&hfdcan1, FDCAN_RX_FIFO1);
         ++i) {
      FDCAN_RxHeaderTypeDef header;
      uint8_t data[ISOTP_MAX_FRAME_SIZE];
      if (HAL_FDCAN_GetRxMessage(&hfdcan1, FDCAN_RX_FIFO1, &header, data) !=
          HAL_OK) {
        ++errors.total;
        break;
      }
      const uint8_t len = DlcToLength(header.DataLength);
      const uint8_t max_len =
          fd_enabled ? ISOTP_MAX_FRAME_SIZE : ISOTP_CLASSIC_FRAME_SIZE;
      if (header.IdType != FDCAN_STANDARD_ID ||
          header.RxFrameType != FDCAN_DATA_FRAME ||
          header.FDFormat != expected_format || len == 0U || len > max_len) {
        CountError(&errors.rx_invalid);
        continue;
      }
      const uint32_t events = IsoTp_OnFrame(&isotp, data, len, now);
      if (events & ISOTP_EVENT_RX_ERROR) {
        CountError(&errors.rx_invalid);
      }
      if (events & ISOTP_EVENT_TX_ERROR) {
        ++errors.total;
        ReleaseReplyBuffer();
      }
    }
    ProcessManagementCommand();
  }

  /* 4. 推发 ISO-TP 回复或流控帧（每轮最多 3 帧）。 */
  for (unsigned i = 0;
       i < TX_SLOTS && HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) > 0U; ++i) {
    uint8_t tx_frame[ISOTP_MAX_FRAME_SIZE];
    uint8_t tx_len = 0U;
    if (!IsoTp_NextTxFrame(&isotp, now, tx_frame, &tx_len)) {
      break;
    }
    if (!SendMgmtFrame(tx_frame, tx_len)) {
      ++errors.total;
      if (IsoTp_TxBusy(&isotp)) {
        IsoTp_ResetTx(&isotp);
        ReleaseReplyBuffer();
      }
      break;
    }
  }

  /* 5. 发送结束立即归还共用缓冲；如有待生效节点号或模式，排空 Tx FIFO 后切换。
   */
  if (cmd_reply && !IsoTp_TxBusy(&isotp)) {
    ReleaseReplyBuffer();
  }
  if (!cmd_reply && !IsoTp_TxBusy(&isotp) && pending_reinit) {
    if (!waiting_reinit_drain) {
      waiting_reinit_drain = true;
      reinit_wait_ms = now;
    }
    if (HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) >= TX_SLOTS ||
        (uint32_t)(now - reinit_wait_ms) >= FEEDBACK_PERIOD_MS) {
      const unsigned next_node = pending_node_id;
      const bool next_fd = pending_fd_mode;
      pending_reinit = false;
      pending_node_id = 0U;
      waiting_reinit_drain = false;
      (void)Can_Init(next_node, next_fd);
      return;
    }
  }

  /* 6. 开启遥测且无待发 ISO-TP 帧及重配等待时，每 100 ms 发送周期状态帧。 */
  if (periodic_feedback_enabled && !IsoTp_HasPendingTx(&isotp) &&
      !waiting_reinit_drain &&
      (uint32_t)(now - last_feedback_ms) >= FEEDBACK_PERIOD_MS) {
    last_feedback_ms = now;
    /* 周期状态不挤占命令回执，也不在离线期间积压。 */
    if (HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) == TX_SLOTS) {
      Feedback(CAN_STATUS, true);
    }
  }
  if (hfdcan1.ErrorCode != HAL_FDCAN_ERROR_NONE) {
    /* 把 HAL 留下的错误位合计为一次再清除。其中可能包含前面已计过的收发失败。
     */
    ++errors.total;
    hfdcan1.ErrorCode = HAL_FDCAN_ERROR_NONE;
  }
}
