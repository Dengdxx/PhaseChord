/** @file crash_record_test.c
 *  @brief 覆盖跨复位异常记录的写入、校验、复位分类、CRC 防篡改与清除逻辑。
 */

#include "board/crash_record.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

_Static_assert(sizeof(CrashRecord) == 128u, "CrashRecord 须保持 128 字节");

static void TestResetDecodingAndRamPreservation(void) {
  assert(CrashRecord_DecodeRccCsr(0u) == 0u);
  assert(!CrashRecord_ResetPreservesRam(0u));
  assert(strcmp(CrashRecord_PrimaryResetName(0u), "unknown") == 0);

  const uint32_t csr_obl = 1u << 25;
  const uint32_t csr_pin = 1u << 26;
  const uint32_t csr_bor = 1u << 27;
  const uint32_t csr_soft = 1u << 28;
  const uint32_t csr_iwdg = 1u << 29;
  const uint32_t csr_wwdg = 1u << 30;
  const uint32_t csr_lpwr = 1u << 31;

  assert(CrashRecord_DecodeRccCsr(csr_obl) == CRASH_RESET_OBL);
  assert(CrashRecord_DecodeRccCsr(csr_pin) == CRASH_RESET_PIN);
  assert(CrashRecord_DecodeRccCsr(csr_bor) == CRASH_RESET_BOR);
  assert(CrashRecord_DecodeRccCsr(csr_soft) == CRASH_RESET_SOFT);
  assert(CrashRecord_DecodeRccCsr(csr_iwdg) == CRASH_RESET_IWDG);
  assert(CrashRecord_DecodeRccCsr(csr_wwdg) == CRASH_RESET_WWDG);
  assert(CrashRecord_DecodeRccCsr(csr_lpwr) == CRASH_RESET_LPWR);

  assert(CrashRecord_ResetPreservesRam(CRASH_RESET_OBL));
  assert(CrashRecord_ResetPreservesRam(CRASH_RESET_PIN));
  assert(CrashRecord_ResetPreservesRam(CRASH_RESET_SOFT));
  assert(CrashRecord_ResetPreservesRam(CRASH_RESET_IWDG));
  assert(CrashRecord_ResetPreservesRam(CRASH_RESET_WWDG));
  assert(CrashRecord_ResetPreservesRam(CRASH_RESET_SOFT | CRASH_RESET_PIN));
  assert(CrashRecord_ResetPreservesRam(CRASH_RESET_IWDG | CRASH_RESET_PIN));

  assert(!CrashRecord_ResetPreservesRam(CRASH_RESET_BOR));
  assert(!CrashRecord_ResetPreservesRam(CRASH_RESET_BOR | CRASH_RESET_PIN));
  assert(!CrashRecord_ResetPreservesRam(CRASH_RESET_LPWR));
  assert(!CrashRecord_ResetPreservesRam(CRASH_RESET_LPWR | CRASH_RESET_SOFT));

  assert(strcmp(CrashRecord_PrimaryResetName(CRASH_RESET_BOR | CRASH_RESET_PIN),
                "bor") == 0);
  assert(
      strcmp(CrashRecord_PrimaryResetName(CRASH_RESET_LPWR | CRASH_RESET_PIN),
             "lpwr") == 0);
  assert(
      strcmp(CrashRecord_PrimaryResetName(CRASH_RESET_IWDG | CRASH_RESET_PIN),
             "iwdg") == 0);
  assert(
      strcmp(CrashRecord_PrimaryResetName(CRASH_RESET_WWDG | CRASH_RESET_PIN),
             "wwdg") == 0);
  assert(
      strcmp(CrashRecord_PrimaryResetName(CRASH_RESET_SOFT | CRASH_RESET_PIN),
             "soft") == 0);
  assert(strcmp(CrashRecord_PrimaryResetName(CRASH_RESET_OBL), "obl") == 0);
  assert(strcmp(CrashRecord_PrimaryResetName(CRASH_RESET_PIN), "pin") == 0);
}

static void TestStoreValidateAndBootRecovery(void) {
  CrashRecord storage;
  memset(&storage, 0xa5, sizeof(storage));

  const CrashKind kinds[] = {
      CRASH_KIND_NMI,       CRASH_KIND_HARD_FAULT,  CRASH_KIND_MEM_MANAGE,
      CRASH_KIND_BUS_FAULT, CRASH_KIND_USAGE_FAULT, CRASH_KIND_ERROR_HANDLER,
  };
  const char* expected_names[] = {
      "nmi",       "hard_fault",  "mem_manage",
      "bus_fault", "usage_fault", "error_handler",
  };
  assert(strcmp(CrashRecord_KindName(CRASH_KIND_NONE), "none") == 0);
  assert(strcmp(CrashRecord_KindName((CrashKind)99), "unknown") == 0);

  const uint32_t frame[8] = {
      0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u,
      0x55555555u, 0x08001235u, 0x08004568u, 0x61000000u,
  };
  const CrashFaultRegs regs = {
      0x00020000u, 0x40000000u, 0x00000001u, 0x20007f00u,
      0xe000ed38u, 0x00000008u, 0x00070008u,
  };

  for (size_t i = 0u; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
    assert(strcmp(CrashRecord_KindName(kinds[i]), expected_names[i]) == 0);
    CrashRecord_Store(&storage, kinds[i], frame, 0x20005700u, 0xfffffff9u,
                      0x08009999u, &regs, CRASH_RESET_PIN, 0x0000c222u,
                      0x00000222u, true, "abcdef012345", "Release");
    assert(CrashRecord_Validate(&storage));
    assert(storage.kind == (uint32_t)kinds[i]);
    assert(storage.frame_valid == 1u);
    assert(storage.pc == 0x08004568u);
    assert(storage.lr == 0x08001235u);
    assert(storage.xpsr == 0x61000000u);
    assert(storage.sp == 0x20005700u);
    assert(storage.exc_return == 0xfffffff9u);
    assert(storage.outputs_disabled == 1u);
    assert(storage.bdtr_before == 0x0000c222u);
    assert(storage.bdtr_after == 0x00000222u);
    assert(strcmp(storage.build_revision, "abcdef012345") == 0);
    assert(strcmp(storage.build_type, "Release") == 0);
  }

  /* 测试无栈帧回退路径、身份截断与空指针兜底。 */
  CrashRecord_Store(&storage, CRASH_KIND_ERROR_HANDLER, NULL, 0x200057e0u, 0u,
                    0x08007777u, &regs, CRASH_RESET_SOFT, 0x00008000u,
                    0x00000000u, true, "0123456789abcdef0123456789abcdef",
                    NULL);
  assert(CrashRecord_Validate(&storage));
  assert(storage.frame_valid == 0u);
  assert(storage.pc == 0u);
  assert(storage.lr == 0x08007777u);
  assert(storage.xpsr == 0u);
  assert(storage.build_revision[CRASH_IDENTITY_SIZE - 1u] == '\0');
  assert(strlen(storage.build_revision) == CRASH_IDENTITY_SIZE - 1u);
  assert(strcmp(storage.build_type, "unknown") == 0);

  /* 支持保留 RAM 的复位：保留记录并返回 valid=true。 */
  const uint32_t warm_csrs[] = {1u << 25, 1u << 26, 1u << 28, 1u << 29,
                                1u << 30};
  for (size_t i = 0u; i < sizeof(warm_csrs) / sizeof(warm_csrs[0]); ++i) {
    uint32_t flags = 0u;
    bool valid = false;
    CrashRecord_BootInit(&storage, warm_csrs[i], &flags, &valid);
    assert(valid);
    assert(CrashRecord_ResetPreservesRam(flags));
    assert(CrashRecord_Validate(&storage));
  }

  /* 单比特篡改魔数、版本、字段或 CRC 均须拒绝并清空。 */
  const size_t flip_offsets[] = {
      offsetof(CrashRecord, magic),
      offsetof(CrashRecord, format_version),
      offsetof(CrashRecord, pc),
      offsetof(CrashRecord, regs) + offsetof(CrashFaultRegs, cfsr),
      offsetof(CrashRecord, build_revision),
      offsetof(CrashRecord, crc32),
  };
  for (size_t i = 0u; i < sizeof(flip_offsets) / sizeof(flip_offsets[0]); ++i) {
    CrashRecord corrupted = storage;
    uint8_t* bytes = (uint8_t*)&corrupted;
    bytes[flip_offsets[i]] ^= 1u;
    assert(!CrashRecord_Validate(&corrupted));
    uint32_t flags = 0u;
    bool valid = true;
    CrashRecord_BootInit(&corrupted, 1u << 28, &flags, &valid);
    assert(!valid);
    assert(corrupted.magic == 0u);
  }

  /* 清除后经温复位保持无效。 */
  CrashRecord_Clear(&storage);
  assert(!CrashRecord_Validate(&storage));
  uint32_t flags = 0u;
  bool valid = true;
  CrashRecord_BootInit(&storage, 1u << 26, &flags, &valid);
  assert(!valid);

  /* BOR / LPWR / 无标志复位须主动清空本来有效的 RAM 记录。 */
  const uint32_t cold_csrs[] = {0u, (1u << 27), (1u << 27) | (1u << 26),
                                (1u << 31), (1u << 31) | (1u << 28)};
  for (size_t i = 0u; i < sizeof(cold_csrs) / sizeof(cold_csrs[0]); ++i) {
    CrashRecord_Store(&storage, CRASH_KIND_HARD_FAULT, frame, 0x20005700u,
                      0xfffffff9u, 0u, &regs, CRASH_RESET_PIN, 0u, 0u, true,
                      "abc", "Debug");
    assert(CrashRecord_Validate(&storage));
    valid = true;
    CrashRecord_BootInit(&storage, cold_csrs[i], &flags, &valid);
    assert(!valid);
    assert(!CrashRecord_ResetPreservesRam(flags));
    assert(storage.magic == 0u);
  }
}

int main(void) {
  TestResetDecodingAndRamPreservation();
  TestStoreValidateAndBootRecovery();
  return 0;
}
