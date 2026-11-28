/** @file reply_buffer.c
 *  @brief 分配与互斥管理前台唯一静态回复缓冲区。
 */

#include "communication/reply_buffer.h"

/* 唯一静态 1536 字节回复槽，串口 DMA 与 CAN ISO-TP 在前台互斥持有以节省 SRAM。
 */
static char reply_storage[PHASECHORD_REPLY_CAPACITY];
static ReplyOwner current_owner = REPLY_OWNER_NONE;

char* ReplyBuffer_Acquire(ReplyOwner owner) {
  if (owner == REPLY_OWNER_NONE) {
    return NULL;
  }
  if (current_owner != REPLY_OWNER_NONE && current_owner != owner) {
    return NULL;
  }
  current_owner = owner;
  return reply_storage;
}

void ReplyBuffer_Release(ReplyOwner owner) {
  if (owner != REPLY_OWNER_NONE && current_owner == owner) {
    current_owner = REPLY_OWNER_NONE;
  }
}

ReplyOwner ReplyBuffer_Owner(void) { return current_owner; }
