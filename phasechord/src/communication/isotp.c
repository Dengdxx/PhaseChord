/** @file isotp.c
 *  @brief CAN FD ISO-TP（ISO 15765-2:2016）分片、重组与流控实现。
 */

#include "communication/isotp.h"

#include <string.h>

static bool IsValidCanFdLen(uint8_t len) {
  if (len >= 1u && len <= 8u) {
    return true;
  }
  switch (len) {
    case 12u:
    case 16u:
    case 20u:
    case 24u:
    case 32u:
    case 48u:
    case 64u:
      return true;
    default:
      return false;
  }
}

static uint8_t RoundUpCanFdLen(size_t raw_len) {
  if (raw_len <= 8u) {
    return 8u;
  }
  if (raw_len <= 12u) {
    return 12u;
  }
  if (raw_len <= 16u) {
    return 16u;
  }
  if (raw_len <= 20u) {
    return 20u;
  }
  if (raw_len <= 24u) {
    return 24u;
  }
  if (raw_len <= 32u) {
    return 32u;
  }
  if (raw_len <= 48u) {
    return 48u;
  }
  return 64u;
}

static uint8_t MinFdSfDataLen(uint8_t can_dl) {
  switch (can_dl) {
    case 12u:
      return 8u;
    case 16u:
      return 11u;
    case 20u:
      return 15u;
    case 24u:
      return 19u;
    case 32u:
      return 23u;
    case 48u:
      return 31u;
    case 64u:
      return 47u;
    default:
      return 0u;
  }
}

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
  tp->rx_dl = 0;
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
  uint8_t sf_len = 0;
  const uint8_t* src = NULL;
  if (dlc <= 8u) {
    if (low == 0u || low > 7u || dlc < (uint8_t)(low + 1u)) {
      return ISOTP_EVENT_RX_ERROR;
    }
    sf_len = low;
    src = &data[1];
  } else {
    if (low != 0u) {
      return ISOTP_EVENT_RX_ERROR;
    }
    sf_len = data[1];
    const uint8_t min_len = MinFdSfDataLen(dlc);
    if (min_len == 0u || sf_len < min_len || sf_len > (uint8_t)(dlc - 2u)) {
      return ISOTP_EVENT_RX_ERROR;
    }
    src = &data[2];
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
  if (!tp->config.rx_buffer || sf_len > tp->config.rx_capacity) {
    return events | ISOTP_EVENT_RX_ERROR;
  }
  memcpy(tp->config.rx_buffer, src, sf_len);
  tp->rx_expected_len = sf_len;
  tp->rx_received = sf_len;
  tp->rx_state = ISOTP_RX_COMPLETE;
  return events | ISOTP_EVENT_RX_COMPLETE;
}

static uint32_t HandleFirstFrame(IsoTp* tp, const uint8_t* data, uint8_t dlc,
                                 uint8_t low, uint32_t now_ms) {
  if (dlc < 8u) {
    return ISOTP_EVENT_RX_ERROR;
  }
  const uint16_t short_len = (uint16_t)(((uint16_t)low << 8) | data[1]);
  uint32_t ff_len = short_len;
  if (short_len == 0u) {
    ff_len = ((uint32_t)data[2] << 24) | ((uint32_t)data[3] << 16) |
             ((uint32_t)data[4] << 8) | (uint32_t)data[5];
    if (ff_len <= ISOTP_MAX_LENGTH) {
      return ISOTP_EVENT_RX_ERROR;
    }
  } else if ((dlc == 8u && ff_len < 8u) ||
             (dlc > 8u && ff_len <= (uint32_t)(dlc - 2u))) {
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
  if (!tp->config.rx_buffer || ff_len > tp->config.rx_capacity ||
      ff_len > ISOTP_MAX_LENGTH) {
    QueueFc(tp, ISOTP_FC_OVFLW, 0u, 0u);
    return events | ISOTP_EVENT_RX_ERROR;
  }

  const size_t first_chunk = (size_t)(dlc - 2u);
  memcpy(tp->config.rx_buffer, &data[2], first_chunk);
  tp->rx_dl = dlc;
  tp->rx_expected_len = (size_t)ff_len;
  tp->rx_received = first_chunk;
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
  if (low != tp->rx_next_sn || tp->rx_dl < 8u) {
    ClearRx(tp);
    return ISOTP_EVENT_RX_ERROR;
  }
  const size_t max_chunk = (size_t)(tp->rx_dl - 1u);
  const size_t remaining = tp->rx_expected_len - tp->rx_received;
  const size_t chunk = remaining > max_chunk ? max_chunk : remaining;
  bool valid_dlc = false;
  if (remaining > max_chunk) {
    valid_dlc = (dlc == tp->rx_dl);
  } else if (chunk + 1u <= 8u) {
    valid_dlc = (dlc >= (uint8_t)(chunk + 1u)) && (dlc <= 8u);
  } else {
    valid_dlc = (dlc <= tp->rx_dl) && (dlc == RoundUpCanFdLen(chunk + 1u));
  }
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
    const size_t ff_data =
        tp->config.tx_dl == ISOTP_CLASSIC_FRAME_SIZE ? 6u : ISOTP_FF_DATA_SIZE;
    tp->tx_block_size = data[1];
    tp->tx_block_remaining = data[1];
    tp->tx_stmin_ms = DecodeStminMs(data[2]);
    tp->tx_wait_count = 0u;
    /* FF 后的首帧连续帧（tx_offset == ff_data）立即发出；
     * 跨块续传沿用上一帧 CF 的 STmin 间隔。 */
    tp->tx_wait_stmin = (tp->tx_offset > ff_data) && (tp->tx_stmin_ms > 0u);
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
    tp->config.tx_dl = (tp->config.tx_dl == ISOTP_CLASSIC_FRAME_SIZE)
                           ? ISOTP_CLASSIC_FRAME_SIZE
                           : ISOTP_MAX_FRAME_SIZE;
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
  if (!tp || !data || !IsValidCanFdLen(dlc) ||
      (tp->config.tx_dl <= ISOTP_CLASSIC_FRAME_SIZE &&
       dlc > ISOTP_CLASSIC_FRAME_SIZE)) {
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
  const size_t sf_max = tp->config.tx_dl == ISOTP_CLASSIC_FRAME_SIZE
                            ? 7u
                            : ISOTP_SF_MAX_DATA_SIZE;
  tp->tx_state = len <= sf_max ? ISOTP_TX_SEND_SF : ISOTP_TX_SEND_FF;
  return true;
}

bool IsoTp_NextTxFrame(IsoTp* tp, uint32_t now_ms,
                       uint8_t frame[ISOTP_MAX_FRAME_SIZE],
                       uint8_t* frame_len) {
  if (!tp || !frame || !frame_len) {
    return false;
  }
  if (tp->fc_pending) {
    memset(frame, 0, 8u);
    frame[0] = (uint8_t)((ISOTP_PCI_FC << 4) | (tp->fc_status & 0x0Fu));
    frame[1] = tp->fc_bs;
    frame[2] = tp->fc_stmin;
    *frame_len = 8u;
    tp->fc_pending = false;
    return true;
  }
  if (tp->tx_state == ISOTP_TX_SEND_SF) {
    if (tp->tx_len <= 7u) {
      memset(frame, 0, 8u);
      frame[0] = (uint8_t)((ISOTP_PCI_SF << 4) | (tp->tx_len & 0x0Fu));
      memcpy(&frame[1], tp->tx_data, tp->tx_len);
      *frame_len = 8u;
    } else {
      const uint8_t can_dl = RoundUpCanFdLen(2u + tp->tx_len);
      memset(frame, 0, can_dl);
      frame[0] = (uint8_t)(ISOTP_PCI_SF << 4);
      frame[1] = (uint8_t)tp->tx_len;
      memcpy(&frame[2], tp->tx_data, tp->tx_len);
      *frame_len = can_dl;
    }
    IsoTp_ResetTx(tp);
    return true;
  }
  if (tp->tx_state == ISOTP_TX_SEND_FF) {
    const uint8_t tx_dl = tp->config.tx_dl == ISOTP_CLASSIC_FRAME_SIZE
                              ? ISOTP_CLASSIC_FRAME_SIZE
                              : ISOTP_MAX_FRAME_SIZE;
    const size_t ff_data = (size_t)(tx_dl - 2u);
    frame[0] = (uint8_t)((ISOTP_PCI_FF << 4) | ((tp->tx_len >> 8) & 0x0Fu));
    frame[1] = (uint8_t)(tp->tx_len & 0xFFu);
    memcpy(&frame[2], tp->tx_data, ff_data);
    *frame_len = tx_dl;
    tp->tx_offset = ff_data;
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
    const uint8_t tx_dl = tp->config.tx_dl == ISOTP_CLASSIC_FRAME_SIZE
                              ? ISOTP_CLASSIC_FRAME_SIZE
                              : ISOTP_MAX_FRAME_SIZE;
    const size_t cf_max = (size_t)(tx_dl - 1u);
    const size_t remaining = tp->tx_len - tp->tx_offset;
    const size_t chunk = remaining > cf_max ? cf_max : remaining;
    const uint8_t can_dl =
        tx_dl == ISOTP_CLASSIC_FRAME_SIZE ? tx_dl : RoundUpCanFdLen(1u + chunk);
    memset(frame, 0, can_dl);
    frame[0] = (uint8_t)((ISOTP_PCI_CF << 4) | (tp->tx_next_sn & 0x0Fu));
    memcpy(&frame[1], tp->tx_data + tp->tx_offset, chunk);
    *frame_len = can_dl;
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
    tp->rx_dl = 0;
  }
}
