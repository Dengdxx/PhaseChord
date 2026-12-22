/** @file command.c
 *  @brief 串口文本命令的解析和参数检查。
 */

#include "communication/command.h"

#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "board/control_history.h"
#include "communication/stream_wire.h"

/* 从 *text 跳过分隔空白取一个词到 out，返回长度；容量不足返回 -1，行尾返回 0。
 * 成功时 *text 停在词后或行尾，容量不足时停在该词首个放不下的字符。 */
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

/* 数字必须被完整消费且有限；"1x"、溢出成 inf 或 "nan" 都会被拒绝。 */
static bool number(const char* text, float* value) {
  char* end;
  *value = strtof(text, &end);
  return end != text && !*end && isfinite(*value);
}

static bool parse_ref_ff(const char* text, uint8_t* out) {
  if (!strcmp(text, "ff=1") || !strcmp(text, "1")) {
    *out = 1U;
    return true;
  }
  if (!strcmp(text, "ff=0") || !strcmp(text, "0")) {
    *out = 0U;
    return true;
  }
  return false;
}

static Command parse_ref(const char tokens[][40], unsigned count) {
  Command empty = {0};
  Command c = {0};
  if (count == 2U && !strcmp(tokens[1], "stop")) {
    c.kind = COMMAND_REF_STOP;
    return c;
  }
  if (count == 3U && !strcmp(tokens[1], "ff")) {
    if (!parse_ref_ff(tokens[2], &c.ref_ff)) {
      return empty;
    }
    c.kind = COMMAND_REF_FF;
    return c;
  }
  if (count < 5U) {
    return empty;
  }
  if (!strcmp(tokens[1], "sine")) {
    c.ref_kind = COMMAND_REF_KIND_SINE;
  } else if (!strcmp(tokens[1], "tri")) {
    c.ref_kind = COMMAND_REF_KIND_TRIANGLE;
  } else if (!strcmp(tokens[1], "chirp")) {
    c.ref_kind = COMMAND_REF_KIND_CHIRP;
  } else {
    return empty;
  }
  if (!strcmp(tokens[2], "pos")) {
    c.ref_mode = COMMAND_REF_MODE_POS;
  } else if (!strcmp(tokens[2], "vel")) {
    c.ref_mode = COMMAND_REF_MODE_VEL;
  } else {
    return empty;
  }
  const unsigned numbers = (c.ref_kind == COMMAND_REF_KIND_CHIRP ? 4U : 2U) +
                           (c.ref_mode == COMMAND_REF_MODE_VEL ? 1U : 0U);
  if (count != 3U + numbers && count != 4U + numbers) {
    return empty;
  }
  for (unsigned j = 0; j < numbers; ++j) {
    if (!number(tokens[3U + j], &c.values[j])) {
      return empty;
    }
  }
  c.ref_ff = 1U;
  if (count == 4U + numbers && !parse_ref_ff(tokens[3U + numbers], &c.ref_ff)) {
    return empty;
  }
  c.kind = COMMAND_REF;
  return c;
}

static Command parse_audio(const char tokens[][40], unsigned count) {
  Command c = {0};
  if (count == 2U && !strcmp(tokens[1], "stop")) {
    c.kind = COMMAND_AUDIO_STOP;
    return c;
  }
  if (count == 2U && !strcmp(tokens[1], "status")) {
    c.kind = COMMAND_AUDIO_STATUS;
    return c;
  }
  if (count >= 4U && count <= 6U && !strcmp(tokens[1], "start")) {
    if (!number(tokens[2], &c.values[0]) || !number(tokens[3], &c.values[1])) {
      return (Command){0};
    }
    c.name[0] = 'q';
    c.name[1] = '\0';
    c.values[2] = 150.0f;
    if (count >= 5U) {
      if (strcmp(tokens[4], "q") != 0 && strcmp(tokens[4], "d") != 0) {
        return (Command){0};
      }
      c.name[0] = tokens[4][0];
    }
    if (count == 6U && !number(tokens[5], &c.values[2])) {
      return (Command){0};
    }
    c.kind = COMMAND_AUDIO_START;
    return c;
  }
  return c;
}

static Command parse_history(const char tokens[][40], unsigned count) {
  Command c = {0};
  if (count == 2U &&
      (!strcmp(tokens[1], "status") || !strcmp(tokens[1], "reset"))) {
    memcpy(c.name, tokens[1], strlen(tokens[1]) + 1U);
    c.kind = COMMAND_HISTORY;
    return c;
  }
  if ((count == 3U || count == 4U) && !strcmp(tokens[1], "read")) {
    float offset = 0.0f;
    float read_count = (float)CONTROL_HISTORY_MAX_READ_COUNT;
    if (!number(tokens[2], &offset) || offset < 0.0f || offset > 65535.0f ||
        floorf(offset) != offset) {
      return c;
    }
    if (count == 4U) {
      if (!number(tokens[3], &read_count) || read_count < 1.0f ||
          read_count > (float)CONTROL_HISTORY_MAX_READ_COUNT ||
          floorf(read_count) != read_count) {
        return c;
      }
    }
    memcpy(c.name, "read", 5U);
    c.values[0] = offset;
    c.values[1] = read_count;
    c.kind = COMMAND_HISTORY;
    return c;
  }
  return c;
}

Command Command_Parse(const char *line) {
  Command c = {0};
  /* 固定 9 个词、每词最多 39 字符：兼容 ref 扫频命令，限制前台解析的栈占用。 */
  char tokens[9][40];
  unsigned count = 0;
  for (;;) {
    char token[40];
    const int n = word(&line, token, sizeof(token));
    if (n < 0 || (n && count == 9)) {
      return c;
    }
    if (!n) { break; }
    memcpy(tokens[count++], token, (size_t)n + 1U);
  }
  if (!count) { return c; }
  if (!strcmp(tokens[0], "ref")) {
    return parse_ref(tokens, count);
  }
  if (!strcmp(tokens[0], "audio")) {
    return parse_audio(tokens, count);
  }
  if (!strcmp(tokens[0], "history")) {
    return parse_history(tokens, count);
  }
  /* tone 的常规形式是四个数值，stop 和 play 两种名称形式命令表表达不了，
   * 单独识别。*/
  if (count == 2 && !strcmp(tokens[0], "tone") && !strcmp(tokens[1], "stop")) {
    c.kind = COMMAND_TONE_STOP;
    return c;
  }
  if (count == 4 && !strcmp(tokens[0], "tone") && !strcmp(tokens[1], "play")) {
    if (!number(tokens[3], &c.values[0])) {
      return (Command){0};
    }
    memcpy(c.name, tokens[2], strlen(tokens[2]) + 1U);
    c.kind = COMMAND_TONE_PLAY;
    return c;
  }
  /* 命令表表达不了数值后的名称；去掉该词后按 stream on <Hz> 解析。 */
  if (count == 4 && !strcmp(tokens[0], "stream") &&
      !strcmp(tokens[3], "torque_ff")) {
    c.stream_torque_ff = 1U;
    count = 3;
  }
  struct Entry { const char *name; CommandKind kind; unsigned names, numbers; };
  /* 命令表：names 为名称参数个数，numbers 为随后的数值参数个数；
   * 个数必须完全相等，缺参或多参都算无效。名称按大小写精确匹配。 */
  static const struct Entry entries[] = {
      {"help", COMMAND_HELP, 0, 0},
      {"status", COMMAND_STATUS, 0, 0},
      {"info", COMMAND_INFO, 0, 0},
      {"zero", COMMAND_ZERO, 0, 0},
      {"stop", COMMAND_STOP, 0, 0},
      {"estop", COMMAND_ESTOP, 0, 0},
      {"clear", COMMAND_CLEAR, 0, 0},
      {"ping", COMMAND_PING, 0, 0},
      {"save", COMMAND_SAVE, 0, 0},
      {"load", COMMAND_LOAD, 0, 0},
      {"defaults", COMMAND_DEFAULTS, 0, 0},
      {"get", COMMAND_GET, 1, 0},
      {"set", COMMAND_SET, 1, 1},
      {"start", COMMAND_START, 1, 0},
      {"ready", COMMAND_READY, 1, 0},
      {"iq", COMMAND_IQ, 0, 1},
      {"move", COMMAND_MOVE, 0, 1},
      {"reference", COMMAND_REFERENCE, 0, 1},
      {"torque_ff", COMMAND_FEEDFORWARD, 0, 1},
      {"motion", COMMAND_MOTION, 0, 0},
      {"velocity", COMMAND_VELOCITY, 0, 1},
      {"pwm", COMMAND_PWM, 0, 4},
      {"cal", COMMAND_CALIBRATE, 1, 0},
      {"inject", COMMAND_INJECT, 1, 0},
      {"timing", COMMAND_TIMING, 1, 0},
      {"crash", COMMAND_CRASH, 1, 0},
      {"can_errors", COMMAND_CAN_ERRORS, 0, 0},
      {"telemetry", COMMAND_TELEMETRY, 1, 0},
      {"open_loop", COMMAND_OPEN_LOOP, 0, 2},
      {"stream", COMMAND_STREAM, 1, 0},
      {"stream", COMMAND_STREAM, 1, 1},
      {"tone", COMMAND_TONE, 0, 4},
      {"impedance", COMMAND_IMPEDANCE, 0, 5},
  };
  for (unsigned i = 0; i < sizeof(entries)/sizeof(entries[0]); ++i) {
    const struct Entry *e = &entries[i];
    if (strcmp(e->name, tokens[0])) { continue; }
    if (count != 1 + e->names + e->numbers) {
      continue;
    }
    if (e->names) { memcpy(c.name, tokens[1], strlen(tokens[1]) + 1U); }
    for (unsigned j = 0; j < e->numbers; ++j) {
      if (!number(tokens[1 + e->names + j], &c.values[j])) {
        return (Command){0};
      }
    }
    if (e->kind == COMMAND_TIMING && strcmp(c.name, "status") &&
        strcmp(c.name, "reset")) {
      return (Command){0};
    }
    if (e->kind == COMMAND_CRASH && strcmp(c.name, "status") &&
        strcmp(c.name, "clear")) {
      return (Command){0};
    }
    if (e->kind == COMMAND_TELEMETRY && strcmp(c.name, "status") &&
        strcmp(c.name, "on") && strcmp(c.name, "off")) {
      return (Command){0};
    }
    if (e->kind == COMMAND_STREAM) {
      if (e->numbers == 0U) {
        if (strcmp(c.name, "status") && strcmp(c.name, "on") &&
            strcmp(c.name, "off")) {
          return (Command){0};
        }
      } else {
        if (strcmp(c.name, "on") || c.values[0] < (float)STREAM_MIN_HZ ||
            c.values[0] > (float)STREAM_MAX_HZ ||
            floorf(c.values[0]) != c.values[0]) {
          return (Command){0};
        }
      }
    }
    c.kind = e->kind;
    return c;
  }
  return c;
}
