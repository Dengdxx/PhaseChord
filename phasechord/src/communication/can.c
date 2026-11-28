/** @file can.c
 *  @brief 轮询 FDCAN 轴命令，发送回执和状态，并处理总线错误。
 */

#include "communication/can.h"
#include "communication/can_protocol.h"
#include "fdcan.h"

static unsigned node_id;          /* Can_Init 成功后使用，未初始化时为 0。 */
static uint32_t errors;
static bool running;              /* FDCAN1 已配置并启动，Can_Poll 才收发。 */
static uint32_t last_feedback_ms; /* 上次尝试发送周期状态帧的 HAL_GetTick 时刻。 */
static uint32_t recovery_ms;      /* 本次 Bus-Off 的初检或最近一次重同步尝试时刻。 */
static bool bus_off;              /* 已处于 Bus-Off，用于每次故障只计一次。 */
enum { TX_SLOTS = 3, FEEDBACK_PERIOD_MS = 100 };
static uint32_t queued_ms[TX_SLOTS];
static uint32_t cancel_requested; /* 每个物理槽本次入队是否已申请取消。 */

bool Can_Init(unsigned node) {
  /* 先退出软件收发状态，再校验新节点号，避免失败后继续使用旧地址。 */
  if (running) {
    running = false;
    if (HAL_FDCAN_Stop(&hfdcan1) != HAL_OK) {
      ++errors;
      return false;
    }
  }
  if (node < 1 || node > 127) { return false; }
  FDCAN_FilterTypeDef filter = {0};
  filter.IdType = FDCAN_STANDARD_ID;
  filter.FilterIndex = 0;
  filter.FilterType = FDCAN_FILTER_MASK;
  filter.FilterConfig = FDCAN_FILTER_TO_RXFIFO0;
  /* 掩码 0x7ff 要求 11 位全等：只让本节点的命令帧进入 FIFO0。 */
  filter.FilterID1 = 0x200U + node;
  filter.FilterID2 = 0x7ff;
  /* 其余标准/扩展帧和远程帧一律拒绝；任一步失败都不进入 running。 */
  if (HAL_FDCAN_ConfigFilter(&hfdcan1, &filter) != HAL_OK ||
      HAL_FDCAN_ConfigGlobalFilter(&hfdcan1, FDCAN_REJECT, FDCAN_REJECT,
                                   FDCAN_REJECT_REMOTE, FDCAN_REJECT_REMOTE) != HAL_OK ||
      HAL_FDCAN_Start(&hfdcan1) != HAL_OK) { ++errors; return false; }
  node_id = node;
  bus_off = false;
  cancel_requested = 0;
  running = true;
  return true;
}

uint32_t Can_Errors(void) { return errors; }

/* FIFO 只取消队头，其他槽的取消不会回收空间（RM0440，Tx FIFO）。
 * 本前台是唯一入队者，读取队头到申请取消之间不会重用该槽。外设完成取消前
 * 不重复申请，也不等待；已上总线的帧仍可能完成发送。 */
static void ExpireFeedback(uint32_t now) {
  const unsigned head =
      (hfdcan1.Instance->TXFQS & FDCAN_TXFQS_TFGI) >> FDCAN_TXFQS_TFGI_Pos;
  const uint32_t mask = 1U << head;
  if ((cancel_requested & mask) ||
      !HAL_FDCAN_IsTxBufferMessagePending(&hfdcan1, mask) ||
      now - queued_ms[head] < FEEDBACK_PERIOD_MS) {
    return;
  }
  if (HAL_FDCAN_AbortTxRequest(&hfdcan1, mask) == HAL_OK) {
    cancel_requested |= mask;
  }
  ++errors;
}

/* 尝试把回执送进 Tx FIFO；队列满时放弃这一帧，避免阻塞前台。 */
static void Feedback(uint8_t opcode, bool accepted) {
  if (HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) == 0) { ++errors; return; }
  FDCAN_TxHeaderTypeDef header = {0};
  header.Identifier = 0x280U + node_id;
  header.IdType = FDCAN_STANDARD_ID;
  header.TxFrameType = FDCAN_DATA_FRAME;
  header.DataLength = FDCAN_DLC_BYTES_8;
  header.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
  header.BitRateSwitch = FDCAN_BRS_OFF;
  header.FDFormat = FDCAN_CLASSIC_CAN;
  header.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
  uint8_t data[8];
  Axis_CanFeedback(data);
  data[2] = opcode;
  data[3] = accepted ? 1 : 0;
  if (HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, &header, data) != HAL_OK) {
    ++errors;
    return;
  }
  const uint32_t mask = HAL_FDCAN_GetLatestTxFifoQRequestBuffer(&hfdcan1);
  for (unsigned slot = 0; slot < TX_SLOTS; ++slot) {
    if (mask & (1U << slot)) {
      queued_ms[slot] = HAL_GetTick();
    }
  }
  cancel_requested &= ~mask;
}

void Can_Poll(void) {
  if (!running) { return; }
  const uint32_t now = HAL_GetTick();
  FDCAN_ProtocolStatusTypeDef protocol;
  if (HAL_FDCAN_GetProtocolStatus(&hfdcan1, &protocol) != HAL_OK) { ++errors; return; }
  /* 读取 PSR 后 LEC 变为 NO_CHANGE；只有新的协议错误才累计。 */
  if (protocol.LastErrorCode != FDCAN_PROTOCOL_ERROR_NONE &&
      protocol.LastErrorCode != FDCAN_PROTOCOL_ERROR_NO_CHANGE) {
    ++errors;
  }
  if (protocol.BusOff) {
    if (!bus_off) { ++errors; recovery_ms = now; }
    bus_off = true;
    if (now - recovery_ms >= 100) {
      recovery_ms = now;
      /* 重新进入总线同步；期间若轴已因远程命令超时锁存，仍须显式 clear/start。 */
      if (HAL_FDCAN_Stop(&hfdcan1) != HAL_OK) {
        ++errors;
      } else {
        /* Stop 置 CCE，清除硬件收发 FIFO；同步丢弃旧槽的取消标记。 */
        cancel_requested = 0;
        if (HAL_FDCAN_Start(&hfdcan1) != HAL_OK) {
          ++errors;
        }
      }
    }
    return;
  }
  bus_off = false;
  ExpireFeedback(now);
  /* 每轮最多取 3 帧，限制前台耗时；剩余帧留到下次，持续超载时由外设丢弃。 */
  for (unsigned i = 0; i < 3 && HAL_FDCAN_GetRxFifoFillLevel(&hfdcan1, FDCAN_RX_FIFO0); ++i) {
    FDCAN_RxHeaderTypeDef header;
    /* HAL 先按帧头长度拷贝负载，FD 帧最多 64 字节；类型和长度在拷贝后才校验。 */
    uint8_t data[64];
    if (HAL_FDCAN_GetRxMessage(&hfdcan1, FDCAN_RX_FIFO0, &header, data) != HAL_OK) { ++errors; break; }
    uint8_t opcode;
    float value;
    /* 只接受本节点的标准、经典、8 字节数据帧；FD/远程帧和畸形负载计错后继续。 */
    if (header.IdType != FDCAN_STANDARD_ID || header.RxFrameType != FDCAN_DATA_FRAME ||
        header.FDFormat != FDCAN_CLASSIC_CAN || header.DataLength != FDCAN_DLC_BYTES_8 ||
        !Can_Decode(data, &opcode, &value)) { ++errors; continue; }
    Feedback(opcode, Axis_CanCommand(opcode, value));
  }
  if (now - last_feedback_ms >= FEEDBACK_PERIOD_MS) {
    last_feedback_ms = now;
    /* 周期状态不挤占命令回执，也不在离线期间积压。 */
    if (HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) == TX_SLOTS) {
      Feedback(CAN_STATUS, true);
    }
  }
  if (hfdcan1.ErrorCode != HAL_FDCAN_ERROR_NONE) {
    /* 把 HAL 留下的错误位合计为一次再清除。其中可能包含前面已计过的收发失败。 */
    ++errors;
    hfdcan1.ErrorCode = HAL_FDCAN_ERROR_NONE;
  }
}
