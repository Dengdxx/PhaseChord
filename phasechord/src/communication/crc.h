/** @file crc.h
 *  @brief 跨模块共享的 CRC-16/CCITT-FALSE 与 CRC-32/ISO-HDLC 计算原语。
 */

#ifndef PHASECHORD_COMMUNICATION_CRC_H
#define PHASECHORD_COMMUNICATION_CRC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 计算载荷的 CRC-16/CCITT-FALSE（多项式 0x1021，初值 0xffff，4 位查表）。 */
static inline uint16_t PhaseChord_Crc16CcittFalse(const uint8_t* data,
                                                  size_t size) {
  static const uint16_t kNibbleTable[16] = {
      0x0000U, 0x1021U, 0x2042U, 0x3063U, 0x4084U, 0x50a5U, 0x60c6U, 0x70e7U,
      0x8108U, 0x9129U, 0xa14aU, 0xb16bU, 0xc18cU, 0xd1adU, 0xe1ceU, 0xf1efU,
  };
  uint16_t crc = 0xffffU;
  for (size_t i = 0U; i < size; ++i) {
    const uint8_t byte = data[i];
    crc = (uint16_t)((crc << 4U) ^
                     kNibbleTable[((crc >> 12U) ^ (byte >> 4U)) & 0x0fU]);
    crc = (uint16_t)((crc << 4U) ^
                     kNibbleTable[((crc >> 12U) ^ (byte & 0x0fU)) & 0x0fU]);
  }
  return crc;
}

/** 增量更新 CRC-32/ISO-HDLC（反射多项式
 * 0xEDB88320），调用方负责初值与最终取反。 */
static inline uint32_t PhaseChord_Crc32Update(uint32_t crc, const uint8_t* data,
                                              size_t size) {
  for (size_t i = 0U; i < size; ++i) {
    crc ^= data[i];
    for (unsigned bit = 0U; bit < 8U; ++bit) {
      crc = (crc >> 1U) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
  }
  return crc;
}

/** 计算单段数据的 CRC-32/ISO-HDLC 校验值。 */
static inline uint32_t PhaseChord_Crc32(const uint8_t* data, size_t size) {
  return ~PhaseChord_Crc32Update(0xffffffffU, data, size);
}

#ifdef __cplusplus
}
#endif

#endif
