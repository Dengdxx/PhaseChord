#ifndef PHASECHORD_COMMAND_H
#define PHASECHORD_COMMAND_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  COMMAND_INVALID,
  COMMAND_HELP,
  COMMAND_STATUS,
  COMMAND_ZERO,
  COMMAND_GAIN,
  COMMAND_STOP, COMMAND_ESTOP, COMMAND_CLEAR, COMMAND_PING, COMMAND_INFO,
  COMMAND_GET, COMMAND_SET, COMMAND_SAVE, COMMAND_LOAD, COMMAND_DEFAULTS,
  COMMAND_START, COMMAND_IQ, COMMAND_MOVE, COMMAND_VELOCITY, COMMAND_PWM,
  COMMAND_CALIBRATE, COMMAND_INJECT, COMMAND_TRACE, COMMAND_TABLE,
  COMMAND_REFERENCE, COMMAND_FEEDFORWARD, COMMAND_MOTION, COMMAND_READY
} CommandKind;

typedef struct {
  CommandKind kind;
  unsigned phase;
  float gain_a_per_count;
  char name[40];
  float values[4];
} Command;

/* Foreground only. Rejects trailing tokens and non-finite numeric values. */
Command Command_Parse(const char *line);

#ifdef __cplusplus
}
#endif
#endif
