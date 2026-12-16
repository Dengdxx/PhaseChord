/** @file crash_record.h
 *  @brief 定义跨复位异常记录的数据结构、复位原因解码与只读查询接口。
 */

#ifndef PHASECHORD_CRASH_RECORD_H
#define PHASECHORD_CRASH_RECORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CRASH_RECORD_MAGIC 0x48535243u
#define CRASH_RECORD_VERSION 1u
#define CRASH_IDENTITY_SIZE 24u

typedef enum {
  CRASH_KIND_NONE = 0,
  CRASH_KIND_NMI = 1,
  CRASH_KIND_HARD_FAULT = 2,
  CRASH_KIND_MEM_MANAGE = 3,
  CRASH_KIND_BUS_FAULT = 4,
  CRASH_KIND_USAGE_FAULT = 5,
  CRASH_KIND_ERROR_HANDLER = 6,
} CrashKind;

enum {
  CRASH_RESET_OBL = 1u << 0,
  CRASH_RESET_PIN = 1u << 1,
  CRASH_RESET_BOR = 1u << 2,
  CRASH_RESET_SOFT = 1u << 3,
  CRASH_RESET_IWDG = 1u << 4,
  CRASH_RESET_WWDG = 1u << 5,
  CRASH_RESET_LPWR = 1u << 6,
};

typedef struct {
  uint32_t cfsr;
  uint32_t hfsr;
  uint32_t dfsr;
  uint32_t mmfar;
  uint32_t bfar;
  uint32_t afsr;
  uint32_t shcsr;
} CrashFaultRegs;

/* 保存在 .noinit RAM 中的跨复位异常现场（128 字节，4
 * 字节对齐）；不承诺断电保留。 */
typedef struct {
  uint32_t magic;
  uint32_t format_version;
  uint32_t kind;
  uint32_t pc;
  uint32_t lr;
  uint32_t xpsr;
  uint32_t sp;
  uint32_t exc_return;
  CrashFaultRegs regs;
  uint32_t reset_flags_at_crash;
  uint32_t bdtr_before;
  uint32_t bdtr_after;
  uint8_t outputs_disabled;
  uint8_t frame_valid;
  uint16_t reserved;
  char build_revision[CRASH_IDENTITY_SIZE];
  char build_type[CRASH_IDENTITY_SIZE];
  uint32_t crc32;
} CrashRecord;

typedef struct {
  uint32_t boot_reset_flags;
  bool ram_preserved;
  bool valid;
  CrashRecord record;
} CrashSnapshot;

/* 判断本次启动的复位原因是否保留非断电 SRAM 内容；断电/BOR 与低功耗复位返回
 * false。 */
static inline bool CrashRecord_ResetPreservesRam(uint32_t flags) {
  return (flags & (CRASH_RESET_BOR | CRASH_RESET_LPWR)) == 0u &&
         (flags & (CRASH_RESET_OBL | CRASH_RESET_PIN | CRASH_RESET_SOFT |
                   CRASH_RESET_IWDG | CRASH_RESET_WWDG)) != 0u;
}

/* 返回异常类型对应的只读名称字符串。 */
static inline const char* CrashRecord_KindName(CrashKind kind) {
  switch (kind) {
    case CRASH_KIND_NONE:
      return "none";
    case CRASH_KIND_NMI:
      return "nmi";
    case CRASH_KIND_HARD_FAULT:
      return "hard_fault";
    case CRASH_KIND_MEM_MANAGE:
      return "mem_manage";
    case CRASH_KIND_BUS_FAULT:
      return "bus_fault";
    case CRASH_KIND_USAGE_FAULT:
      return "usage_fault";
    case CRASH_KIND_ERROR_HANDLER:
      return "error_handler";
  }
  return "unknown";
}

/* 按严重性与确定性优先级返回主复位原因名称。 */
static inline const char* CrashRecord_PrimaryResetName(uint32_t flags) {
  if ((flags & CRASH_RESET_BOR) != 0u) {
    return "bor";
  }
  if ((flags & CRASH_RESET_LPWR) != 0u) {
    return "lpwr";
  }
  if ((flags & CRASH_RESET_IWDG) != 0u) {
    return "iwdg";
  }
  if ((flags & CRASH_RESET_WWDG) != 0u) {
    return "wwdg";
  }
  if ((flags & CRASH_RESET_SOFT) != 0u) {
    return "soft";
  }
  if ((flags & CRASH_RESET_OBL) != 0u) {
    return "obl";
  }
  if ((flags & CRASH_RESET_PIN) != 0u) {
    return "pin";
  }
  return "unknown";
}

/* 将 STM32G4 RCC->CSR 的高 7 个复位标志位解码为 CRASH_RESET_* 位掩码。 */
uint32_t CrashRecord_DecodeRccCsr(uint32_t rcc_csr);

/* 计算记录除末尾 crc32 字段外所有字节的 CRC-32/ISO-HDLC；record 须非空。 */
uint32_t CrashRecord_ComputeCrc(const CrashRecord* record);

/* 校验魔数、版本、异常类型、字符串 NUL 终止与 CRC-32；空指针或校验失败返回
 * false。 */
bool CrashRecord_Validate(const CrashRecord* record);

/* 上电初始化：解码复位标志，在断电/BOR/LPWR 或记录损坏时清空 storage，
   在非断电复位且校验通过时保留记录。storage、boot_reset_flags_out 与 valid_out
   须非空。 */
void CrashRecord_BootInit(CrashRecord* storage, uint32_t rcc_csr,
                          uint32_t* boot_reset_flags_out, bool* valid_out);

/* 写入异常记录到 storage；stacked_frame 为空时 frame_valid 置 0 并保留
   fallback_lr。 先清零 magic 再最后写入
   magic，避免中途复位留下伪有效记录。storage 须非空。 */
void CrashRecord_Store(CrashRecord* storage, CrashKind kind,
                       const uint32_t* stacked_frame, uint32_t sp,
                       uint32_t exc_return, uint32_t fallback_lr,
                       const CrashFaultRegs* regs,
                       uint32_t reset_flags_at_crash, uint32_t bdtr_before,
                       uint32_t bdtr_after, bool outputs_disabled,
                       const char* build_revision, const char* build_type);

/* 清零整块记录存储；storage 为空时无操作。 */
void CrashRecord_Clear(CrashRecord* storage);

/* 目标板接口：读取并清除 RCC->CSR、启用可配置故障并初始化 .noinit 记录。 */
void CrashRecord_TargetBootInit(void);

/* 目标板接口：获取启动复位信息与最近有效异常快照；out 须非空。 */
void CrashRecord_GetSnapshot(CrashSnapshot* out);

/* 目标板接口：在临界区内清除已保存的跨复位异常记录。 */
void CrashRecord_ClearSaved(void);

/* 目标板接口：在 TIM1 时钟已开启时立即清 MOE/AOE 并返回修改前的 BDTR 值。 */
uint32_t CrashRecord_DisableTim1Raw(void);

/* 目标板接口：CPU 异常入口，关桥并写入异常记录后安全停机不返回。 */
void CrashRecord_OnCpuFault(uint32_t kind, uint32_t sp, uint32_t exc_return,
                            uint32_t bdtr_before);

/* 目标板接口：软件致命错误（Error_Handler）入口，关桥并写入记录后返回调用方停机。
 */
void CrashRecord_OnSoftwareFault(CrashKind kind, uint32_t caller_lr,
                                 uint32_t bdtr_before);

#ifdef __cplusplus
}
#endif

#endif
