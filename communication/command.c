#include "communication/command.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int word(const char **text, char *out, size_t capacity) {
  while (isspace((unsigned char)**text)) { ++*text; }
  size_t n = 0;
  while (**text && !isspace((unsigned char)**text)) {
    if (n + 1 >= capacity) { return -1; }
    out[n++] = *(*text)++;
  }
  out[n] = 0;
  return (int)n;
}

Command Command_Parse(const char *line) {
  Command c = {0};
  char tokens[6][40];
  unsigned count = 0;
  for (;;) {
    char token[40];
    const int n = word(&line, token, sizeof(token));
    if (n < 0 || (n && count == 6)) { return c; }
    if (!n) { break; }
    memcpy(tokens[count++], token, (size_t)n + 1U);
  }
  if (!count) { return c; }
  struct Entry { const char *name; CommandKind kind; unsigned names, numbers; };
  static const struct Entry entries[] = {
    {"help",COMMAND_HELP,0,0}, {"status",COMMAND_STATUS,0,0}, {"info",COMMAND_INFO,0,0},
    {"zero",COMMAND_ZERO,0,0}, {"stop",COMMAND_STOP,0,0}, {"estop",COMMAND_ESTOP,0,0},
    {"clear",COMMAND_CLEAR,0,0}, {"ping",COMMAND_PING,0,0}, {"save",COMMAND_SAVE,0,0},
    {"load",COMMAND_LOAD,0,0}, {"defaults",COMMAND_DEFAULTS,0,0},
    {"get",COMMAND_GET,1,0}, {"set",COMMAND_SET,1,1}, {"gain",COMMAND_GAIN,1,1},
    {"start",COMMAND_START,1,0}, {"ready",COMMAND_READY,1,0},
    {"iq",COMMAND_IQ,0,1}, {"move",COMMAND_MOVE,0,1},
    {"reference",COMMAND_REFERENCE,0,1}, {"torque_ff",COMMAND_FEEDFORWARD,0,1},
    {"motion",COMMAND_MOTION,0,0}, {"velocity",COMMAND_VELOCITY,0,1}, {"pwm",COMMAND_PWM,0,4},
    {"cal",COMMAND_CALIBRATE,1,0}, {"inject",COMMAND_INJECT,1,0},
    {"trace",COMMAND_TRACE,1,1}, {"table",COMMAND_TABLE,1,1},
  };
  for (unsigned i = 0; i < sizeof(entries)/sizeof(entries[0]); ++i) {
    const struct Entry *e = &entries[i];
    if (strcmp(e->name, tokens[0])) { continue; }
    if (count != 1 + e->names + e->numbers) { return c; }
    if (e->names) { memcpy(c.name, tokens[1], strlen(tokens[1]) + 1U); }
    for (unsigned j = 0; j < e->numbers; ++j) {
      char *end;
      const char *text = tokens[1 + e->names + j];
      c.values[j] = strtof(text, &end);
      if (end == text || *end || !isfinite(c.values[j])) { return (Command){0}; }
    }
    if (e->kind == COMMAND_GAIN) {
      if (c.name[1] || c.name[0] < 'a' || c.name[0] > 'c' || c.values[0] == 0.0f) {
        return (Command){0};
      }
      c.phase = (unsigned)(c.name[0] - 'a');
      c.gain_a_per_count = c.values[0];
    }
    c.kind = e->kind;
    return c;
  }
  return c;
}
