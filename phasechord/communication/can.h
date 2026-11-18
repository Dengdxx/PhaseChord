#ifndef PHASECHORD_CAN_H
#define PHASECHORD_CAN_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
bool Can_Init(unsigned node);
void Can_Poll(void);
uint32_t Can_Errors(void);
bool Axis_CanCommand(uint8_t opcode, float value);
void Axis_CanFeedback(uint8_t data[8]);
#ifdef __cplusplus
}
#endif
#endif
