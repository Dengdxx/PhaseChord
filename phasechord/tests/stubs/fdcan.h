/** @file phasechord/tests/stubs/fdcan.h
 *  @brief FDCAN HAL 桩的最小声明集合：仅供 can.c 在主机上编译，行为由 can_transport_test.c 提供。
 */

#ifndef TEST_FDCAN_H
#define TEST_FDCAN_H
#include <stdint.h>
enum {
  HAL_OK,
  HAL_ERROR,
  FDCAN_STANDARD_ID,
  FDCAN_EXTENDED_ID,
  FDCAN_FILTER_MASK,
  FDCAN_FILTER_DUAL,
  FDCAN_FILTER_TO_RXFIFO0,
  FDCAN_FILTER_TO_RXFIFO1,
  FDCAN_REJECT,
  FDCAN_REJECT_REMOTE,
  FDCAN_DATA_FRAME,
  FDCAN_ESI_ACTIVE,
  FDCAN_BRS_OFF,
  FDCAN_BRS_ON,
  FDCAN_CLASSIC_CAN,
  FDCAN_FD_CAN,
  FDCAN_NO_TX_EVENTS,
  FDCAN_RX_FIFO0,
  FDCAN_RX_FIFO1,
  FDCAN_FRAME_CLASSIC,
  FDCAN_FRAME_FD_BRS
};
#define FDCAN_DLC_BYTES_0 0u
#define FDCAN_DLC_BYTES_1 1u
#define FDCAN_DLC_BYTES_2 2u
#define FDCAN_DLC_BYTES_3 3u
#define FDCAN_DLC_BYTES_4 4u
#define FDCAN_DLC_BYTES_5 5u
#define FDCAN_DLC_BYTES_6 6u
#define FDCAN_DLC_BYTES_7 7u
#define FDCAN_DLC_BYTES_8 8u
#define FDCAN_DLC_BYTES_12 9u
#define FDCAN_DLC_BYTES_16 10u
#define FDCAN_DLC_BYTES_20 11u
#define FDCAN_DLC_BYTES_24 12u
#define FDCAN_DLC_BYTES_32 13u
#define FDCAN_DLC_BYTES_48 14u
#define FDCAN_DLC_BYTES_64 15u
#define HAL_FDCAN_ERROR_NONE 0u
#define FDCAN_PROTOCOL_ERROR_NONE 0u
#define FDCAN_PROTOCOL_ERROR_NO_CHANGE 7u
#define FDCAN_TX_BUFFER0 1u
#define FDCAN_TX_BUFFER1 2u
#define FDCAN_TX_BUFFER2 4u
#define FDCAN_TXFQS_TFFL 7u
#define FDCAN_TXFQS_TFGI_Pos 8u
#define FDCAN_TXFQS_TFGI (3u << FDCAN_TXFQS_TFGI_Pos)
#define FDCAN_TXFQS_TFQPI_Pos 16u
#define FDCAN_TXFQS_TFQPI (3u << FDCAN_TXFQS_TFQPI_Pos)
#define FDCAN_TXFQS_TFQF (1u << 21u)
typedef struct {
  uint32_t TXFQS, TXBRP;
} FDCAN_GlobalTypeDef;
typedef struct {
  uint32_t FrameFormat;
} FDCAN_InitTypeDef;
typedef struct {
  uint32_t ErrorCode, LatestTxFifoQRequest;
  FDCAN_GlobalTypeDef* Instance;
  FDCAN_InitTypeDef Init;
} FDCAN_HandleTypeDef;
typedef struct {uint32_t IdType,FilterIndex,FilterType,FilterConfig,FilterID1,FilterID2;} FDCAN_FilterTypeDef;
typedef struct {uint32_t Identifier,IdType,TxFrameType,DataLength,ErrorStateIndicator,
  BitRateSwitch,FDFormat,TxEventFifoControl;} FDCAN_TxHeaderTypeDef;
typedef struct {
  uint32_t IdType, RxFrameType, FDFormat, BitRateSwitch, DataLength, Identifier;
} FDCAN_RxHeaderTypeDef;
typedef struct {
  uint32_t BusOff, LastErrorCode, DataLastErrorCode;
} FDCAN_ProtocolStatusTypeDef;
extern FDCAN_HandleTypeDef hfdcan1;
unsigned HAL_FDCAN_Init(FDCAN_HandleTypeDef*);
unsigned HAL_FDCAN_Stop(FDCAN_HandleTypeDef*);
unsigned HAL_FDCAN_Start(FDCAN_HandleTypeDef*);
unsigned HAL_FDCAN_ConfigTxDelayCompensation(FDCAN_HandleTypeDef*, uint32_t,
                                             uint32_t);
unsigned HAL_FDCAN_EnableTxDelayCompensation(FDCAN_HandleTypeDef*);
unsigned HAL_FDCAN_DisableTxDelayCompensation(FDCAN_HandleTypeDef*);
unsigned HAL_FDCAN_ConfigFilter(FDCAN_HandleTypeDef*,FDCAN_FilterTypeDef*);
unsigned HAL_FDCAN_ConfigGlobalFilter(FDCAN_HandleTypeDef*,unsigned,unsigned,unsigned,unsigned);
unsigned HAL_FDCAN_GetTxFifoFreeLevel(const FDCAN_HandleTypeDef*);
uint32_t HAL_FDCAN_GetLatestTxFifoQRequestBuffer(const FDCAN_HandleTypeDef*);
uint32_t HAL_FDCAN_IsTxBufferMessagePending(const FDCAN_HandleTypeDef*,
                                            uint32_t);
unsigned HAL_FDCAN_AbortTxRequest(FDCAN_HandleTypeDef*, uint32_t);
unsigned HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef*,FDCAN_TxHeaderTypeDef*,uint8_t*);
unsigned HAL_FDCAN_GetRxFifoFillLevel(FDCAN_HandleTypeDef*,unsigned);
unsigned HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef*,unsigned,FDCAN_RxHeaderTypeDef*,uint8_t*);
unsigned HAL_FDCAN_GetProtocolStatus(FDCAN_HandleTypeDef*,FDCAN_ProtocolStatusTypeDef*);
uint32_t HAL_GetTick(void);
#endif
