/** @file crash_record.c
 *  @brief 实现跨复位异常记录的校验、CRC 计算、写入与启动期恢复。
 */

#include "board/crash_record.h"

#include <string.h>

_Static_assert(sizeof(CrashRecord) == 128u,
               "CrashRecord 须保持 128 字节紧凑布局");

static void CopyIdentity(char* dst, const char* src) {
  const char* text = src ? src : "unknown";
  size_t i = 0u;
  for (; i + 1u < CRASH_IDENTITY_SIZE && text[i] != '\0'; ++i) {
    dst[i] = text[i];
  }
  for (; i < CRASH_IDENTITY_SIZE; ++i) {
    dst[i] = '\0';
  }
}

uint32_t CrashRecord_DecodeRccCsr(uint32_t rcc_csr) {
  uint32_t flags = 0u;
  if ((rcc_csr & (1u << 25)) != 0u) {
    flags |= CRASH_RESET_OBL;
  }
  if ((rcc_csr & (1u << 26)) != 0u) {
    flags |= CRASH_RESET_PIN;
  }
  if ((rcc_csr & (1u << 27)) != 0u) {
    flags |= CRASH_RESET_BOR;
  }
  if ((rcc_csr & (1u << 28)) != 0u) {
    flags |= CRASH_RESET_SOFT;
  }
  if ((rcc_csr & (1u << 29)) != 0u) {
    flags |= CRASH_RESET_IWDG;
  }
  if ((rcc_csr & (1u << 30)) != 0u) {
    flags |= CRASH_RESET_WWDG;
  }
  if ((rcc_csr & (1u << 31)) != 0u) {
    flags |= CRASH_RESET_LPWR;
  }
  return flags;
}

uint32_t CrashRecord_ComputeCrc(const CrashRecord* record) {
  const uint8_t* bytes = (const uint8_t*)record;
  const size_t length = offsetof(CrashRecord, crc32);
  uint32_t crc = 0xffffffffu;
  for (size_t i = 0u; i < length; ++i) {
    crc ^= bytes[i];
    for (unsigned bit = 0u; bit < 8u; ++bit) {
      crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
  }
  return ~crc;
}

bool CrashRecord_Validate(const CrashRecord* record) {
  if (!record || record->magic != CRASH_RECORD_MAGIC ||
      record->format_version != CRASH_RECORD_VERSION) {
    return false;
  }
  if (record->kind < (uint32_t)CRASH_KIND_NMI ||
      record->kind > (uint32_t)CRASH_KIND_ERROR_HANDLER) {
    return false;
  }
  if (!memchr(record->build_revision, '\0', CRASH_IDENTITY_SIZE) ||
      !memchr(record->build_type, '\0', CRASH_IDENTITY_SIZE)) {
    return false;
  }
  return record->crc32 == CrashRecord_ComputeCrc(record);
}

void CrashRecord_BootInit(CrashRecord* storage, uint32_t rcc_csr,
                          uint32_t* boot_reset_flags_out, bool* valid_out) {
  const uint32_t flags = CrashRecord_DecodeRccCsr(rcc_csr);
  if (boot_reset_flags_out) {
    *boot_reset_flags_out = flags;
  }
  if (!storage) {
    if (valid_out) {
      *valid_out = false;
    }
    return;
  }
  if (!CrashRecord_ResetPreservesRam(flags) || !CrashRecord_Validate(storage)) {
    CrashRecord_Clear(storage);
    if (valid_out) {
      *valid_out = false;
    }
    return;
  }
  if (valid_out) {
    *valid_out = true;
  }
}

void CrashRecord_Store(CrashRecord* storage, CrashKind kind,
                       const uint32_t* stacked_frame, uint32_t sp,
                       uint32_t exc_return, uint32_t fallback_lr,
                       const CrashFaultRegs* regs,
                       uint32_t reset_flags_at_crash, uint32_t bdtr_before,
                       uint32_t bdtr_after, bool outputs_disabled,
                       const char* build_revision, const char* build_type) {
  if (!storage) {
    return;
  }
  /* 先清魔数再写体，防止记录写入途中再次复位产生伪有效数据。 */
  *(volatile uint32_t*)&storage->magic = 0u;

  CrashRecord tmp;
  memset(&tmp, 0, sizeof(tmp));
  tmp.magic = CRASH_RECORD_MAGIC;
  tmp.format_version = CRASH_RECORD_VERSION;
  tmp.kind = (uint32_t)kind;
  tmp.sp = sp;
  tmp.exc_return = exc_return;
  if (stacked_frame) {
    tmp.lr = stacked_frame[5];
    tmp.pc = stacked_frame[6];
    tmp.xpsr = stacked_frame[7];
    tmp.frame_valid = 1u;
  } else {
    tmp.pc = 0u;
    tmp.lr = fallback_lr;
    tmp.xpsr = 0u;
    tmp.frame_valid = 0u;
  }
  if (regs) {
    tmp.regs = *regs;
  }
  tmp.reset_flags_at_crash = reset_flags_at_crash;
  tmp.bdtr_before = bdtr_before;
  tmp.bdtr_after = bdtr_after;
  tmp.outputs_disabled = outputs_disabled ? 1u : 0u;
  CopyIdentity(tmp.build_revision, build_revision);
  CopyIdentity(tmp.build_type, build_type);
  tmp.crc32 = CrashRecord_ComputeCrc(&tmp);

  memcpy((uint8_t*)storage + sizeof(uint32_t),
         (const uint8_t*)&tmp + sizeof(uint32_t),
         sizeof(CrashRecord) - sizeof(uint32_t));
  *(volatile uint32_t*)&storage->magic = CRASH_RECORD_MAGIC;
}

void CrashRecord_Clear(CrashRecord* storage) {
  if (storage) {
    memset(storage, 0, sizeof(*storage));
  }
}
