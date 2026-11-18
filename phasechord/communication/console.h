#ifndef PHASECHORD_CONSOLE_H
#define PHASECHORD_CONSOLE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void Console_Init(void);
void Console_Poll(void);
uint32_t Console_RxErrors(void);
/* Implemented by the application; parsing and formatting run in foreground. */
void Axis_Command(const char *line, char *reply, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
