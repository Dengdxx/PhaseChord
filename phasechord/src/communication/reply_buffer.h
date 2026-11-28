/** @file reply_buffer.h
 *  @brief 串口与 CAN 管理通道共用的前台回复缓冲区。
 */

#ifndef PHASECHORD_REPLY_BUFFER_H
#define PHASECHORD_REPLY_BUFFER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { PHASECHORD_REPLY_CAPACITY = 1536 };

typedef enum {
  REPLY_OWNER_NONE = 0,
  REPLY_OWNER_CONSOLE = 1,
  REPLY_OWNER_CAN = 2
} ReplyOwner;

/* 申请共用前台回复缓冲。须仅在前台轮询上下文调用，禁止在中断内调用。
 * 缓冲空闲或已归属 owner 时返回可写指针（容量为 PHASECHORD_REPLY_CAPACITY
 * 字节）； 已被另一方持有或 owner 为 REPLY_OWNER_NONE 时返回 NULL。 */
char* ReplyBuffer_Acquire(ReplyOwner owner);

/* 释放共用前台回复缓冲。须仅在前台轮询上下文调用，禁止在中断内调用。
 * 仅当当前归属与 owner 一致时释放；否则无动作。 */
void ReplyBuffer_Release(ReplyOwner owner);

/* 查询当前持有共用前台回复缓冲的一方；空闲时返回 REPLY_OWNER_NONE。 */
ReplyOwner ReplyBuffer_Owner(void);

#ifdef __cplusplus
}
#endif

#endif
