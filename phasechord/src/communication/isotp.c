/** @file isotp.c
 *  @brief 标准经典 CAN ISO-TP（ISO 15765-2）分片、重组与流控实现。
 */

#include "communication/isotp.h"

#include <string.h>

static uint32_t DecodeStminMs(uint8_t stmin) {
  if (stmin <= 0x7Fu) {
    return stmin;
  }
  if (stmin >= 0xF1u && stmin <= 0xF9u) {
    /* 100..900 us 向上取整为 1 ms，匹配毫秒级前景轮询时基。 */
    return 1u;
  }
  /* ISO 15765-2 规定保留 STmin 编码按最大标准间隔 127 ms 处理。 */
  return 0x7Fu;
}

static void ClearRx(IsoTp* tp) {
  tp->rx_state = ISOTP_RX_IDLE;
  tp->rx_expected_len = 0;
  tp->rx_received = 0;
  tp->rx_next_sn = 0;
  tp->rx_block_count = 0;
  tp->rx_last_frame_ms = 0;
  tp->fc_pending = false;
  tp->fc_status = 0;
  tp->fc_bs = 0;
  tp->fc_stmin = 0;
}

static void QueueFc(IsoTp* tp, uint8_t status, uint8_t bs, uint8_t stmin) {
  tp->fc_pending = true;
  tp->fc_status = status;
  tp->fc_bs = bs;
  tp->fc_stmin = stmin;
}

static uint32_t HandleSingleFrame(IsoTp* tp, const uint8_t* data, uint8_t dlc,
                                  uint8_t low) {
  if (low == 0u || low > 7u || dlc < (uint8_t)(low + 1u)) {
    return ISOTP_EVENT_RX_ERROR;
  }
  if (tp->rx_state == ISOTP_RX_COMPLETE) {
    /* 上一条完整消息尚未被上层消费，拒绝新消息以防覆盖缓冲。 */
    return ISOTP_EVENT_RX_ERROR;
  }
  uint32_t events = ISOTP_EVENT_NONE;
  if (tp->rx_state == ISOTP_RX_RECEIVING) {
    ClearRx(tp);
    events |= ISOTP_EVENT_RX_ERROR;
  }
  if (!tp->config.rx_buffer || low > tp->config.rx_capacity) {
    return ISOTP_EVENT_RX_ERROR;
  }
  memcpy(tp->config.rx_buffer, &data[1], low);
  tp->rx_expected_len = low;
  tp->rx_received = low;
  tp->rx_state = ISOTP_RX_COMPLETE;
  return events | ISOTP_EVENT_RX_COMPLETE;
}

static uint32_t HandleFirstFrame(IsoTp* tp, const uint8_t* data, uint8_t dlc,
                                 uint8_t low, uint32_t now_ms) {
  if (dlc != ISOTP_FRAME_SIZE) {
    return ISOTP_EVENT_RX_ERROR;
  }
  const uint16_t ff_len = (uint16_t)(((uint16_t)low << 8) | data[1]);
  if (ff_len < 8u) {
    return ISOTP_EVENT_RX_ERROR;
  }
  if (tp->rx_state == ISOTP_RX_COMPLETE) {
    return ISOTP_EVENT_RX_ERROR;
  }
  uint32_t events = ISOTP_EVENT_NONE;
  if (tp->rx_state == ISOTP_RX_RECEIVING) {
    ClearRx(tp);
    events |= ISOTP_EVENT_RX_ERROR;
  }
  if (!tp->config.rx_buffer || ff_len > tp->config.rx_capacity) {
    QueueFc(tp, ISOTP_FC_OVFLW, 0u, 0u);
    return events | ISOTP_EVENT_RX_ERROR;
  }
  memcpy(tp->config.rx_buffer, &data[2], 6u);
  tp->rx_expected_len = ff_len;
  tp->rx_received = 6u;
  tp->rx_next_sn = 1u;
  tp->rx_block_count = 0u;
  tp->rx_last_frame_ms = now_ms;
  tp->rx_state = ISOTP_RX_RECEIVING;
  QueueFc(tp, ISOTP_FC_CTS, tp->config.rx_block_size, tp->config.rx_stmin);
  return events;
}

static uint32_t HandleConsecutiveFrame(IsoTp* tp, const uint8_t* data,
                                       uint8_t dlc, uint8_t low,
                                       uint32_t now_ms) {
  if (tp->rx_state != ISOTP_RX_RECEIVING) {
    return ISOTP_EVENT_NONE;
  }
  if (low != tp->rx_next_sn) {
    ClearRx(tp);
    return ISOTP_EVENT_RX_ERROR;
  }
  const size_t remaining = tp->rx_expected_len - tp->rx_received;
  const size_t chunk = remaining > 7u ? 7u : remaining;
  const bool valid_dlc = remaining <= 7u ? (dlc >= (uint8_t)(chunk + 1u))
                                         : (dlc == ISOTP_FRAME_SIZE);
  if (!valid_dlc) {
    ClearRx(tp);
    return ISOTP_EVENT_RX_ERROR;
  }
  memcpy(tp->config.rx_buffer + tp->rx_received, &data[1], chunk);
  tp->rx_received += chunk;
  tp->rx_next_sn = (uint8_t)((tp->rx_next_sn + 1u) & 0x0Fu);
  tp->rx_last_frame_ms = now_ms;
  if (tp->rx_received >= tp->rx_expected_len) {
    tp->rx_state = ISOTP_RX_COMPLETE;
    tp->fc_pending = false;
    return ISOTP_EVENT_RX_COMPLETE;
  }
  if (tp->config.rx_block_size != 0u) {
    ++tp->rx_block_count;
    if (tp->rx_block_count >= tp->config.rx_block_size) {
      tp->rx_block_count = 0u;
      QueueFc(tp, ISOTP_FC_CTS, tp->config.rx_block_size, tp->config.rx_stmin);
    }
  }
  return ISOTP_EVENT_NONE;
}

static uint32_t HandleFlowControl(IsoTp* tp, const uint8_t* data, uint8_t dlc,
                                  uint8_t low, uint32_t now_ms) {
  if (tp->tx_state != ISOTP_TX_WAIT_FC) {
    return ISOTP_EVENT_NONE;
  }
  if (dlc < 3u) {
    IsoTp_ResetTx(tp);
    return ISOTP_EVENT_TX_ERROR;
  }
  if (low == ISOTP_FC_CTS) {
    tp->tx_block_size = data[1];
    tp->tx_block_remaining = data[1];
    tp->tx_stmin_ms = DecodeStminMs(data[2]);
    tp->tx_wait_count = 0u;
    /* FF 后的首帧连续帧（tx_offset == 6）立即发出；
     * 跨块续传沿用上一帧 CF 的 STmin 间隔。 */
    tp->tx_wait_stmin = (tp->tx_offset > 6u) && (tp->tx_stmin_ms > 0u);
    tp->tx_state = ISOTP_TX_SEND_CF;
    return ISOTP_EVENT_NONE;
  }
  if (low == ISOTP_FC_WAIT) {
    ++tp->tx_wait_count;
    if (tp->tx_wait_count > ISOTP_MAX_WAIT_FRAMES) {
      IsoTp_ResetTx(tp);
      return ISOTP_EVENT_TX_ERROR;
    }
    tp->tx_fc_wait_start_ms = now_ms;
    return ISOTP_EVENT_NONE;
  }
  IsoTp_ResetTx(tp);
  return ISOTP_EVENT_TX_ERROR;
}

void IsoTp_Init(IsoTp* tp, const IsoTpConfig* config) {
  if (!tp) {
    return;
  }
  memset(tp, 0, sizeof(*tp));
  if (config) {
    tp->config = *config;
    if (!tp->config.rx_buffer) {
      tp->config.rx_capacity = 0;
    }
  }
}

void IsoTp_Reset(IsoTp* tp) {
  if (!tp) {
    return;
  }
  ClearRx(tp);
  IsoTp_ResetTx(tp);
}

void IsoTp_ResetTx(IsoTp* tp) {
  if (!tp) {
    return;
  }
  tp->tx_state = ISOTP_TX_IDLE;
  tp->tx_data = NULL;
  tp->tx_len = 0;
  tp->tx_offset = 0;
  tp->tx_next_sn = 0;
  tp->tx_block_remaining = 0;
  tp->tx_block_size = 0;
  tp->tx_stmin_ms = 0;
  tp->tx_wait_count = 0;
  tp->tx_wait_stmin = false;
  tp->tx_last_cf_ms = 0;
  tp->tx_fc_wait_start_ms = 0;
}

uint32_t IsoTp_OnFrame(IsoTp* tp, const uint8_t* data, uint8_t dlc,
                       uint32_t now_ms) {
  if (!tp || !data || dlc == 0u || dlc > ISOTP_FRAME_SIZE) {
    return ISOTP_EVENT_RX_ERROR;
  }
  const uint8_t pci = (uint8_t)((data[0] >> 4) & 0x0Fu);
  const uint8_t low = (uint8_t)(data[0] & 0x0Fu);
  switch (pci) {
    case ISOTP_PCI_SF:
      return HandleSingleFrame(tp, data, dlc, low);
    case ISOTP_PCI_FF:
      return HandleFirstFrame(tp, data, dlc, low, now_ms);
    case ISOTP_PCI_CF:
      return HandleConsecutiveFrame(tp, data, dlc, low, now_ms);
    case ISOTP_PCI_FC:
      return HandleFlowControl(tp, data, dlc, low, now_ms);
    default:
      return ISOTP_EVENT_RX_ERROR;
  }
}

uint32_t IsoTp_PollTimeouts(IsoTp* tp, uint32_t now_ms) {
  if (!tp) {
    return ISOTP_EVENT_NONE;
  }
  uint32_t events = ISOTP_EVENT_NONE;
  if (tp->rx_state == ISOTP_RX_RECEIVING && tp->config.rx_timeout_ms > 0u &&
      (uint32_t)(now_ms - tp->rx_last_frame_ms) >= tp->config.rx_timeout_ms) {
    ClearRx(tp);
    events |= ISOTP_EVENT_RX_ERROR;
  }
  if (tp->tx_state == ISOTP_TX_WAIT_FC && tp->config.fc_timeout_ms > 0u &&
      (uint32_t)(now_ms - tp->tx_fc_wait_start_ms) >=
          tp->config.fc_timeout_ms) {
    IsoTp_ResetTx(tp);
    events |= ISOTP_EVENT_TX_ERROR;
  }
  return events;
}

bool IsoTp_Send(IsoTp* tp, const uint8_t* data, size_t len) {
  if (!tp || !data || len == 0u || len > ISOTP_MAX_LENGTH ||
      tp->tx_state != ISOTP_TX_IDLE) {
    return false;
  }
  tp->tx_data = data;
  tp->tx_len = len;
  tp->tx_offset = 0;
  tp->tx_next_sn = 1u;
  tp->tx_wait_count = 0u;
  tp->tx_wait_stmin = false;
  tp->tx_state = len <= 7u ? ISOTP_TX_SEND_SF : ISOTP_TX_SEND_FF;
  return true;
}

bool IsoTp_NextTxFrame(IsoTp* tp, uint32_t now_ms, uint8_t frame[8]) {
  if (!tp || !frame) {
    return false;
  }
  if (tp->fc_pending) {
    memset(frame, 0, ISOTP_FRAME_SIZE);
    frame[0] = (uint8_t)((ISOTP_PCI_FC << 4) | (tp->fc_status & 0x0Fu));
    frame[1] = tp->fc_bs;
    frame[2] = tp->fc_stmin;
    tp->fc_pending = false;
    return true;
  }
  if (tp->tx_state == ISOTP_TX_SEND_SF) {
    memset(frame, 0, ISOTP_FRAME_SIZE);
    frame[0] = (uint8_t)((ISOTP_PCI_SF << 4) | (tp->tx_len & 0x0Fu));
    memcpy(&frame[1], tp->tx_data, tp->tx_len);
    IsoTp_ResetTx(tp);
    return true;
  }
  if (tp->tx_state == ISOTP_TX_SEND_FF) {
    memset(frame, 0, ISOTP_FRAME_SIZE);
    frame[0] = (uint8_t)((ISOTP_PCI_FF << 4) | ((tp->tx_len >> 8) & 0x0Fu));
    frame[1] = (uint8_t)(tp->tx_len & 0xFFu);
    memcpy(&frame[2], tp->tx_data, 6u);
    tp->tx_offset = 6u;
    tp->tx_next_sn = 1u;
    tp->tx_wait_count = 0u;
    /* N_Bs 从 FF 实际产出时刻起算。 */
    tp->tx_fc_wait_start_ms = now_ms;
    tp->tx_state = ISOTP_TX_WAIT_FC;
    return true;
  }
  if (tp->tx_state == ISOTP_TX_SEND_CF) {
    if (tp->tx_wait_stmin && tp->tx_stmin_ms > 0u &&
        (uint32_t)(now_ms - tp->tx_last_cf_ms) < tp->tx_stmin_ms) {
      return false;
    }
    memset(frame, 0, ISOTP_FRAME_SIZE);
    const size_t remaining = tp->tx_len - tp->tx_offset;
    const size_t chunk = remaining > 7u ? 7u : remaining;
    frame[0] = (uint8_t)((ISOTP_PCI_CF << 4) | (tp->tx_next_sn & 0x0Fu));
    memcpy(&frame[1], tp->tx_data + tp->tx_offset, chunk);
    tp->tx_offset += chunk;
    tp->tx_next_sn = (uint8_t)((tp->tx_next_sn + 1u) & 0x0Fu);
    if (tp->tx_offset >= tp->tx_len) {
      IsoTp_ResetTx(tp);
      return true;
    }
    tp->tx_last_cf_ms = now_ms;
    if (tp->tx_block_size != 0u) {
      --tp->tx_block_remaining;
      if (tp->tx_block_remaining == 0u) {
        tp->tx_state = ISOTP_TX_WAIT_FC;
        tp->tx_wait_count = 0u;
        tp->tx_fc_wait_start_ms = now_ms;
        tp->tx_wait_stmin = false;
        return true;
      }
    }
    tp->tx_wait_stmin = tp->tx_stmin_ms > 0u;
    return true;
  }
  return false;
}

bool IsoTp_TxBusy(const IsoTp* tp) {
  return tp && tp->tx_state != ISOTP_TX_IDLE;
}

bool IsoTp_HasPendingTx(const IsoTp* tp) {
  return tp &&
         (tp->fc_pending || tp->tx_state == ISOTP_TX_SEND_SF ||
          tp->tx_state == ISOTP_TX_SEND_FF || tp->tx_state == ISOTP_TX_SEND_CF);
}

bool IsoTp_RxReady(const IsoTp* tp) {
  return tp && tp->rx_state == ISOTP_RX_COMPLETE;
}

const uint8_t* IsoTp_RxData(const IsoTp* tp, size_t* len) {
  if (!IsoTp_RxReady(tp)) {
    if (len) {
      *len = 0;
    }
    return NULL;
  }
  if (len) {
    *len = tp->rx_received;
  }
  return tp->config.rx_buffer;
}

void IsoTp_ConsumeRx(IsoTp* tp) {
  if (tp && tp->rx_state == ISOTP_RX_COMPLETE) {
    tp->rx_state = ISOTP_RX_IDLE;
    tp->rx_expected_len = 0;
    tp->rx_received = 0;
  }
}
