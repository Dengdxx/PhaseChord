#ifndef PHASECHORD_CONFIG_FLASH_H
#define PHASECHORD_CONFIG_FLASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Erase/program callers keep outputs off and acquisition paused. */
bool ConfigFlash_Read(void *context, unsigned page, size_t offset, void *data, size_t length);
bool ConfigFlash_Erase(void *context, unsigned page);
bool ConfigFlash_Program(void *context, unsigned page, size_t offset, uint64_t value);

/* Returns true only for an ECC double error from the active config read. */
bool ConfigFlash_HandleNmi(void);

#ifdef __cplusplus
}
#endif

#endif
