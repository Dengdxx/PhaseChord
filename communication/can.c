#include "communication/can.h"
#include "communication/can_protocol.h"
#include "fdcan.h"

static unsigned node_id;
static uint32_t errors;
static bool running;
static uint32_t last_feedback_ms;
static uint32_t recovery_ms;
static bool bus_off;

bool Can_Init(unsigned node) {
  if (running) { (void)HAL_FDCAN_Stop(&hfdcan1); running = false; }
  if (node < 1 || node > 127) { return false; }
  FDCAN_FilterTypeDef filter = {0};
  filter.IdType = FDCAN_STANDARD_ID;
  filter.FilterIndex = 0;
  filter.FilterType = FDCAN_FILTER_MASK;
  filter.FilterConfig = FDCAN_FILTER_TO_RXFIFO0;
  filter.FilterID1 = 0x200U + node;
  filter.FilterID2 = 0x7ff;
  if (HAL_FDCAN_ConfigFilter(&hfdcan1, &filter) != HAL_OK ||
      HAL_FDCAN_ConfigGlobalFilter(&hfdcan1, FDCAN_REJECT, FDCAN_REJECT,
                                   FDCAN_REJECT_REMOTE, FDCAN_REJECT_REMOTE) != HAL_OK ||
      HAL_FDCAN_Start(&hfdcan1) != HAL_OK) { ++errors; return false; }
  node_id = node;
  bus_off = false;
  running = true;
  return true;
}

uint32_t Can_Errors(void) { return errors; }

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
  if (HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, &header, data) != HAL_OK) { ++errors; }
}

void Can_Poll(void) {
  if (!running) { return; }
  const uint32_t now = HAL_GetTick();
  FDCAN_ProtocolStatusTypeDef protocol;
  if (HAL_FDCAN_GetProtocolStatus(&hfdcan1, &protocol) != HAL_OK) { ++errors; return; }
  if (protocol.LastErrorCode != FDCAN_PROTOCOL_ERROR_NONE &&
      protocol.LastErrorCode != FDCAN_PROTOCOL_ERROR_NO_CHANGE) { ++errors; }
  if (protocol.BusOff) {
    if (!bus_off) { ++errors; recovery_ms = now; }
    bus_off = true;
    if (now - recovery_ms >= 100) {
      recovery_ms = now;
      /* Re-enter bus synchronization. Axis faults and timeout state are untouched. */
      if (HAL_FDCAN_Stop(&hfdcan1) != HAL_OK || HAL_FDCAN_Start(&hfdcan1) != HAL_OK) { ++errors; }
    }
    return;
  }
  bus_off = false;
  for (unsigned i = 0; i < 3 && HAL_FDCAN_GetRxFifoFillLevel(&hfdcan1, FDCAN_RX_FIFO0); ++i) {
    FDCAN_RxHeaderTypeDef header;
    uint8_t data[64];
    if (HAL_FDCAN_GetRxMessage(&hfdcan1, FDCAN_RX_FIFO0, &header, data) != HAL_OK) { ++errors; break; }
    uint8_t opcode;
    float value;
    if (header.IdType != FDCAN_STANDARD_ID || header.RxFrameType != FDCAN_DATA_FRAME ||
        header.FDFormat != FDCAN_CLASSIC_CAN || header.DataLength != FDCAN_DLC_BYTES_8 ||
        !Can_Decode(data, &opcode, &value)) { ++errors; continue; }
    Feedback(opcode, Axis_CanCommand(opcode, value));
  }
  if (now - last_feedback_ms >= 100) {
    last_feedback_ms = now;
    Feedback(CAN_STATUS, true);
  }
  if (hfdcan1.ErrorCode != HAL_FDCAN_ERROR_NONE) {
    ++errors;
    hfdcan1.ErrorCode = HAL_FDCAN_ERROR_NONE;
  }
}
