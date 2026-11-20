/** @file can_transport_test.c
 *  @brief 用 FDCAN HAL 桩核对节点地址范围、过滤 ID、轮询配额、FD 帧拒绝、首次 Bus-Off 恢复时序和错误计数。
 */

#include "communication/can.h"
#include "communication/can_protocol.h"
#include "fdcan.h"
#include <assert.h>
#include <string.h>

/* HAL 桩用全局计数器记录调用，并以 now/fd_frame/off 模拟总线状态。 */
FDCAN_HandleTypeDef hfdcan1;
static uint32_t now;
static unsigned received,commands,starts,stops,fd_frame,off,last_error,tx_free=1;
static uint32_t filter_id;
uint32_t HAL_GetTick(void){return now;}
unsigned HAL_FDCAN_Stop(FDCAN_HandleTypeDef*h){(void)h;++stops;return HAL_OK;}
unsigned HAL_FDCAN_Start(FDCAN_HandleTypeDef*h){(void)h;++starts;return HAL_OK;}
unsigned HAL_FDCAN_ConfigFilter(FDCAN_HandleTypeDef*h,FDCAN_FilterTypeDef*f){(void)h;filter_id=f->FilterID1;return HAL_OK;}
unsigned HAL_FDCAN_ConfigGlobalFilter(FDCAN_HandleTypeDef*h,unsigned a,unsigned b,unsigned c,unsigned d){(void)h;(void)a;(void)b;(void)c;(void)d;return HAL_OK;}
unsigned HAL_FDCAN_GetTxFifoFreeLevel(FDCAN_HandleTypeDef*h){(void)h;return tx_free;}
unsigned HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef*h,FDCAN_TxHeaderTypeDef*t,uint8_t*d){
  /* 反馈 ID 为 0x280 + 节点号，节点 127 即 0x2ff；首字节来自 Axis_CanFeedback。 */
  (void)h;assert(t->Identifier==0x2ff && t->DataLength==8);assert(d[0]==7);return HAL_OK;
}
unsigned HAL_FDCAN_GetRxFifoFillLevel(FDCAN_HandleTypeDef*h,unsigned fifo){(void)h;(void)fifo;return received;}
unsigned HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef*h,unsigned fifo,FDCAN_RxHeaderTypeDef*r,uint8_t*d){
  (void)h;(void)fifo;--received;
  *r=(FDCAN_RxHeaderTypeDef){FDCAN_STANDARD_ID,FDCAN_DATA_FRAME,fd_frame?FDCAN_FD_CAN:FDCAN_CLASSIC_CAN,fd_frame?64:8};
  /* HAL 先拷贝载荷，调用方随后才检查 FD/DLC 字段。 */
  memset(d,0,fd_frame?64:8);d[0]=CAN_HEARTBEAT;return HAL_OK;
}
unsigned HAL_FDCAN_GetProtocolStatus(FDCAN_HandleTypeDef*h,FDCAN_ProtocolStatusTypeDef*s){(void)h;s->BusOff=off;s->LastErrorCode=last_error;last_error=FDCAN_PROTOCOL_ERROR_NO_CHANGE;return HAL_OK;}
bool Axis_CanCommand(uint8_t op,float value){assert(op==CAN_HEARTBEAT && value==0);++commands;return true;}
void Axis_CanFeedback(uint8_t data[8]){memset(data,0,8);data[0]=7;}

int main(void){
  /* 节点号只接受 1..127；节点 127 的接收过滤器基址为 0x200 + 127。 */
  assert(!Can_Init(0) && !Can_Init(128));
  assert(Can_Init(127) && filter_id==0x27f);
  /* 每次轮询最多处理 3 帧，剩余帧留在 FIFO。 */
  received=5; Can_Poll(); assert(commands==3 && received==2);
  Can_Poll();assert(commands==5 && received==0);
  /* 取到桩返回的 FD 帧后计错，已执行的命令数保持不变。 */
  fd_frame=1;received=1;Can_Poll();assert(commands==5 && Can_Errors()==1);
  /* 首次检测到 Bus-Off 时计错，满 100 ms 才调用 HAL 重启；199 ms 时还未到下次尝试。 */
  off=1;Can_Poll();assert(Can_Errors()==2 && starts==1);
  now=99;Can_Poll();assert(starts==1);
  now=100;Can_Poll();assert(starts==2 && stops==1 && commands==5);
  now=199;Can_Poll();assert(starts==2);
  off=0;fd_frame=0;received=1;Can_Poll();assert(commands==6);
  /* 让桩报告发送 FIFO 无空位，检查错误计数增加。 */
  tx_free=0;received=1;Can_Poll();assert(Can_Errors()>=3);
  /* 非 NO_CHANGE 的协议错误只计一次。 */
  const unsigned previous=Can_Errors();last_error=3;Can_Poll();assert(Can_Errors()==previous+1);
  Can_Poll();assert(Can_Errors()==previous+1);
  return 0;
}
