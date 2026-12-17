/** @file isotp.h
 *  @brief CAN FD ISO-TP（ISO 15765-2:2016，最大 64 字节标准帧）状态机接口。
 */

#ifndef PHASECHORD_ISOTP_H
#define PHASECHORD_ISOTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  ISOTP_CLASSIC_FRAME_SIZE = 8,
  ISOTP_MAX_FRAME_SIZE = 64,
  ISOTP_SF_MAX_DATA_SIZE = 62,
  ISOTP_FF_DATA_SIZE = 62,
  ISOTP_CF_DATA_SIZE = 63,
  ISOTP_MAX_LENGTH = 4095,
  ISOTP_MAX_WAIT_FRAMES = 10
};

/* ISO 15765-2 协议控制信息（N_PCI）类型与流控状态。 */
enum { ISOTP_PCI_SF = 0, ISOTP_PCI_FF = 1, ISOTP_PCI_CF = 2, ISOTP_PCI_FC = 3 };

enum { ISOTP_FC_CTS = 0, ISOTP_FC_WAIT = 1, ISOTP_FC_OVFLW = 2 };

/* IsoTp_OnFrame 与 IsoTp_PollTimeouts 返回的事件位掩码。 */
enum {
  ISOTP_EVENT_NONE = 0,
  ISOTP_EVENT_RX_COMPLETE = 1u << 0,
  ISOTP_EVENT_RX_ERROR = 1u << 1,
  ISOTP_EVENT_TX_ERROR = 1u << 2
};

typedef enum {
  ISOTP_RX_IDLE = 0,
  ISOTP_RX_RECEIVING = 1,
  ISOTP_RX_COMPLETE = 2
} IsoTpRxState;

typedef enum {
  ISOTP_TX_IDLE = 0,
  ISOTP_TX_SEND_SF = 1,
  ISOTP_TX_SEND_FF = 2,
  ISOTP_TX_WAIT_FC = 3,
  ISOTP_TX_SEND_CF = 4
} IsoTpTxState;

/* ISO-TP 实例初始化参数。rx_buffer 在实例使用期间必须保持有效；
 * rx_timeout_ms（N_Cr）与 fc_timeout_ms（N_Bs）取 0 表示关闭对应超时检查；
 * tx_dl 取 8 为经典 CAN 2.0（8B），0 或 64 为 CAN FD（64B）。 */
typedef struct {
  uint8_t* rx_buffer;
  size_t rx_capacity;
  uint8_t rx_block_size;
  uint8_t rx_stmin;
  uint32_t rx_timeout_ms;
  uint32_t fc_timeout_ms;
  uint8_t tx_dl;
} IsoTpConfig;

typedef struct {
  IsoTpConfig config;
  IsoTpRxState rx_state;
  size_t rx_expected_len;
  size_t rx_received;
  uint8_t rx_next_sn;
  uint8_t rx_block_count;
  uint8_t rx_dl;
  uint32_t rx_last_frame_ms;

  bool fc_pending;
  uint8_t fc_status;
  uint8_t fc_bs;
  uint8_t fc_stmin;

  IsoTpTxState tx_state;
  const uint8_t* tx_data;
  size_t tx_len;
  size_t tx_offset;
  uint8_t tx_next_sn;
  uint8_t tx_block_remaining;
  uint8_t tx_block_size;
  uint32_t tx_stmin_ms;
  uint8_t tx_wait_count;
  bool tx_wait_stmin;
  uint32_t tx_last_cf_ms;
  uint32_t tx_fc_wait_start_ms;
} IsoTp;

/* 按 config 初始化状态机，清空收发状态。
 * config 不可为空；rx_buffer 为空时有效接收容量视为 0。 */
void IsoTp_Init(IsoTp* tp, const IsoTpConfig* config);

/* 复位收发与待发流控状态，保留初始化配置。 */
void IsoTp_Reset(IsoTp* tp);

/* 仅中止并复位发送状态，保留正在进行或已完成的接收与待发 FC 状态。 */
void IsoTp_ResetTx(IsoTp* tp);

/* 输入一帧已通过 CAN ID 与帧类型过滤的数据帧（dlc 为合法 CAN FD/2.0 字节数
 * 1..8/12/16/20/24/32/48/64），now_ms 为当前毫秒时钟。经典模式（tx_dl=8）下
 * 超过 8 字节的帧返回 ISOTP_EVENT_RX_ERROR。未调用 IsoTp_ConsumeRx
 * 前不覆盖缓冲。 */
uint32_t IsoTp_OnFrame(IsoTp* tp, const uint8_t* data, uint8_t dlc,
                       uint32_t now_ms);

/* 检查 N_Cr（连续帧接收间隔）与 N_Bs（等待流控帧）超时并清理超时的会话。
 * 返回 ISOTP_EVENT_RX_ERROR / ISOTP_EVENT_TX_ERROR 掩码。 */
uint32_t IsoTp_PollTimeouts(IsoTp* tp, uint32_t now_ms);

/* 提交一条待发送消息（不拷贝载荷）。len 须在 1..ISOTP_MAX_LENGTH 且 data 非空。
 * 调用方在 IsoTp_TxBusy(tp) 为真期间必须保持 data 内容不变。
 * 当前发送忙、参数越界或 data 为空时返回 false。 */
bool IsoTp_Send(IsoTp* tp, const uint8_t* data, size_t len);

/* 拉取下一帧待发帧（经典模式固定 8 字节，CAN FD 按 ISO 15765-2:2016
 * 向上取整至合法 DLC， 填充字节填 0x00），通过 frame_len
 * 输出实际字节数（8..64）。 优先级：待发流控帧 > SF/FF > CF； FF 后首帧 CF
 * 立即发送，后续 CF（含跨块边界）按 STmin 节流。 有可立即发出的帧时写入 frame
 * 和 *frame_len 并返回 true，否则返回 false。 */
bool IsoTp_NextTxFrame(IsoTp* tp, uint32_t now_ms,
                       uint8_t frame[ISOTP_MAX_FRAME_SIZE], uint8_t* frame_len);

/* 返回发送通道是否处于忙状态（含正在发送 SF/FF/CF 及等待对端 FC）。 */
bool IsoTp_TxBusy(const IsoTp* tp);

/* 返回是否存在待发送或待节流调度的 CAN 帧（FC、SF、FF 或 CF）。 */
bool IsoTp_HasPendingTx(const IsoTp* tp);

/* 返回是否已收齐一条完整消息等待上层读取并消费。 */
bool IsoTp_RxReady(const IsoTp* tp);

/* 获取已完成接收的消息指针与字节长度；未就绪时返回 NULL 并将 *len 置 0。 */
const uint8_t* IsoTp_RxData(const IsoTp* tp, size_t* len);

/* 确认消费已完成的消息，使接收状态回到空闲以受理后续新消息。 */
void IsoTp_ConsumeRx(IsoTp* tp);

#ifdef __cplusplus
}
#endif

#endif
