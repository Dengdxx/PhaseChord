/** @file config_flash.h
 *  @brief 板载 Flash 配置页的访问和故障处理接口。
 */

#ifndef PHASECHORD_CONFIG_FLASH_H
#define PHASECHORD_CONFIG_FLASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 配置 Flash I/O 回调。page 为 0 或 1，对应物理页 62、63；页内偏移和长度
   均以字节计，context 可为 NULL。从前台在桥输出关闭且采集已经暂停或尚未启动
   时调用，避免 Flash 访问阻塞控制环。记录布局和提交顺序见 docs/config-format.md。 */

/* 读取页内字节。length 非零时 data 须能写入至少 length 字节。读取期间禁用
   Flash 数据缓存，每读一字短暂屏蔽可屏蔽中断。范围无效或遇到 ECC 双位错误
   时返回 false，缓冲区可能只填了一部分。 */
bool ConfigFlash_Read(void *context, unsigned page, size_t offset, void *data, size_t length);
/* 擦除整页。返回 false 时页内容和 Flash 锁状态都可能无法确认。 */
bool ConfigFlash_Erase(void *context, unsigned page);
/* 编程一个 8 字节双字。offset 须按 8 字节对齐，整个双字须在页内；每次擦除后
   同一双字只写一次。返回 false 时该双字仍可能已被部分或全部编程，且 Flash 可能未上锁。 */
bool ConfigFlash_Program(void *context, unsigned page, size_t offset, uint64_t value);

/* 供 NMI_Handler 首先调用。配置页读取中遇到 ECC 双位错误且无时钟安全故障时，
   标记本次读取失败、清除 ECC 标志并返回 true；否则返回 false，由调用方处置。 */
bool ConfigFlash_HandleNmi(void);

#ifdef __cplusplus
}
#endif

#endif
