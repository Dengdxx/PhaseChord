#include "communication/can.h"
#include "communication/can_protocol.h"
#include "fdcan.h"
#include <assert.h>
#include <string.h>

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
  (void)h;assert(t->Identifier==0x2ff && t->DataLength==8);assert(d[0]==7);return HAL_OK;
}
unsigned HAL_FDCAN_GetRxFifoFillLevel(FDCAN_HandleTypeDef*h,unsigned fifo){(void)h;(void)fifo;return received;}
unsigned HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef*h,unsigned fifo,FDCAN_RxHeaderTypeDef*r,uint8_t*d){
  (void)h;(void)fifo;--received;
  *r=(FDCAN_RxHeaderTypeDef){FDCAN_STANDARD_ID,FDCAN_DATA_FRAME,fd_frame?FDCAN_FD_CAN:FDCAN_CLASSIC_CAN,fd_frame?64:8};
  /* HAL copies the payload before the caller can reject its FD/DLC fields. */
  memset(d,0,fd_frame?64:8);d[0]=CAN_HEARTBEAT;return HAL_OK;
}
unsigned HAL_FDCAN_GetProtocolStatus(FDCAN_HandleTypeDef*h,FDCAN_ProtocolStatusTypeDef*s){(void)h;s->BusOff=off;s->LastErrorCode=last_error;last_error=FDCAN_PROTOCOL_ERROR_NO_CHANGE;return HAL_OK;}
bool Axis_CanCommand(uint8_t op,float value){assert(op==CAN_HEARTBEAT && value==0);++commands;return true;}
void Axis_CanFeedback(uint8_t data[8]){memset(data,0,8);data[0]=7;}

int main(void){
  assert(!Can_Init(0) && !Can_Init(128));
  assert(Can_Init(127) && filter_id==0x27f);
  received=5; Can_Poll(); assert(commands==3 && received==2);
  Can_Poll();assert(commands==5 && received==0);
  fd_frame=1;received=1;Can_Poll();assert(commands==5 && Can_Errors()==1);
  off=1;Can_Poll();assert(Can_Errors()==2 && starts==1);
  now=99;Can_Poll();assert(starts==1);
  now=100;Can_Poll();assert(starts==2 && stops==1 && commands==5);
  now=199;Can_Poll();assert(starts==2);
  off=0;fd_frame=0;received=1;Can_Poll();assert(commands==6);
  tx_free=0;received=1;Can_Poll();assert(Can_Errors()>=3);
  const unsigned previous=Can_Errors();last_error=3;Can_Poll();assert(Can_Errors()==previous+1);
  Can_Poll();assert(Can_Errors()==previous+1);
  return 0;
}
