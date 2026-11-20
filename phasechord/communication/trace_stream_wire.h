/** @file trace_stream_wire.h
 *  @brief 实时录波的串口帧格式及 CRC。
 */

#ifndef PHASECHORD_TRACE_STREAM_WIRE_H
#define PHASECHORD_TRACE_STREAM_WIRE_H

#include <stddef.h>
#include <stdint.h>

/* 串口录波帧为 @、88 个 Base64 字符及 LF。解码后的前 64 字节是小端样本，
 * 后 2 字节是小端 CRC-16/CCITT-FALSE，不计帧头和换行。 */
enum {
  TRACE_STREAM_PAYLOAD_SIZE = 64,
  TRACE_STREAM_ENCODED_SIZE = 88,
  TRACE_STREAM_FRAME_SIZE = 90
};

static inline uint16_t TraceStream_Crc16(const uint8_t* data, size_t size) {
  uint16_t crc = 0xffffU;
  for (size_t index = 0; index < size; ++index) {
    crc ^= (uint16_t)((uint16_t)data[index] << 8U);
    for (unsigned bit = 0; bit < 8U; ++bit) {
      const uint16_t polynomial = (crc & 0x8000U) ? 0x1021U : 0U;
      crc = (uint16_t)((crc << 1U) ^ polynomial);
    }
  }
  return crc;
}

#endif
