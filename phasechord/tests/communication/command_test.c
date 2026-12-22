/** @file command_test.c
 *  @brief 文本命令语法与边界校验测试。
 */

/* 命令解析测试：覆盖分词、参数个数、有限数值、增益相序与非法输入拒绝。 */
#include "communication/command.h"
#include <assert.h>
#include <math.h>
#include <string.h>

int main(void) {
  assert(Command_Parse("start impedance").kind == COMMAND_START);
  assert(Command_Parse("ready impedance").kind == COMMAND_READY);
  const Command imp_zero = Command_Parse("impedance 0 0 0 0 0");
  assert(imp_zero.kind == COMMAND_IMPEDANCE && imp_zero.values[0] == 0.0f &&
         imp_zero.values[1] == 0.0f && imp_zero.values[2] == 0.0f &&
         imp_zero.values[3] == 0.0f && imp_zero.values[4] == 0.0f);
  const Command imp = Command_Parse("impedance -1.5 12.25 0.65 0.012 -0.04");
  assert(imp.kind == COMMAND_IMPEDANCE && fabsf(imp.values[0] + 1.5f) < 1e-6f &&
         fabsf(imp.values[1] - 12.25f) < 1e-6f &&
         fabsf(imp.values[2] - 0.65f) < 1e-6f &&
         fabsf(imp.values[3] - 0.012f) < 1e-6f &&
         fabsf(imp.values[4] + 0.04f) < 1e-6f);
  /* 前后空白与行尾 CRLF 不参与分词。 */
  assert(Command_Parse(" status \r\n").kind == COMMAND_STATUS);
  assert(Command_Parse("zero").kind == COMMAND_ZERO);
  assert(Command_Parse("stop").kind == COMMAND_STOP);
  assert(Command_Parse("gain a 0.00805664").kind == COMMAND_INVALID);
  assert(Command_Parse("gain c -0.0081").kind == COMMAND_INVALID);
  assert(Command_Parse("table encoder 0").kind == COMMAND_INVALID);
  assert(Command_Parse("table cogging 255").kind == COMMAND_INVALID);
  assert(Command_Parse("reference -2.5").kind == COMMAND_REFERENCE);
  assert(Command_Parse("torque_ff nan").kind == COMMAND_INVALID);
  assert(Command_Parse("torque_ff -0.1").kind == COMMAND_FEEDFORWARD);
  assert(Command_Parse("motion").kind == COMMAND_MOTION);
  assert(Command_Parse("trace arm 400").kind == COMMAND_INVALID);
  assert(Command_Parse("trace start 400").kind == COMMAND_INVALID);
  assert(Command_Parse("trace start_adc 400").kind == COMMAND_INVALID);
  assert(Command_Parse("trace stop").kind == COMMAND_INVALID);
  assert(Command_Parse("trace get 0").kind == COMMAND_INVALID);
  const Command ready = Command_Parse("ready commutation");
  assert(ready.kind == COMMAND_READY && strcmp(ready.name, "commutation") == 0);
  const Command timing_status = Command_Parse(" timing status \r\n");
  assert(timing_status.kind == COMMAND_TIMING &&
         strcmp(timing_status.name, "status") == 0);
  const Command timing_reset = Command_Parse("timing reset");
  assert(timing_reset.kind == COMMAND_TIMING &&
         strcmp(timing_reset.name, "reset") == 0);
  assert(Command_Parse("timing").kind == COMMAND_INVALID);
  assert(Command_Parse("timing start").kind == COMMAND_INVALID);
  assert(Command_Parse("timing reset extra").kind == COMMAND_INVALID);
  assert(strcmp(Command_Parse("telemetry status").name, "status") == 0);
  assert(Command_Parse("telemetry status").kind == COMMAND_TELEMETRY);
  assert(Command_Parse("telemetry on").kind == COMMAND_TELEMETRY);
  assert(Command_Parse("telemetry off").kind == COMMAND_TELEMETRY);
  assert(Command_Parse("telemetry").kind == COMMAND_INVALID);
  assert(Command_Parse("telemetry pause").kind == COMMAND_INVALID);
  assert(Command_Parse("telemetry on extra").kind == COMMAND_INVALID);
  assert(Command_Parse("start open_loop").kind == COMMAND_START);
  assert(strcmp(Command_Parse("ready open_loop").name, "open_loop") == 0);
  const Command ol = Command_Parse("open_loop 1.5 -42.0");
  assert(ol.kind == COMMAND_OPEN_LOOP && fabsf(ol.values[0] - 1.5f) < 1e-6f &&
         fabsf(ol.values[1] + 42.0f) < 1e-6f);
  const Command ol_neg = Command_Parse("open_loop -1.5 0");
  assert(ol_neg.kind == COMMAND_OPEN_LOOP &&
         fabsf(ol_neg.values[0] + 1.5f) < 1e-6f && ol_neg.values[1] == 0.0f);
  const Command ol_zero = Command_Parse("open_loop 0 0");
  assert(ol_zero.kind == COMMAND_OPEN_LOOP && ol_zero.values[0] == 0.0f &&
         ol_zero.values[1] == 0.0f);
  /* stream 命令支持无数值的 status/on/off 以及带 [1, 500] 整数频率的 on。 */
  const Command stream_status = Command_Parse("stream status");
  assert(stream_status.kind == COMMAND_STREAM &&
         strcmp(stream_status.name, "status") == 0);
  const Command stream_on_default = Command_Parse("stream on");
  assert(stream_on_default.kind == COMMAND_STREAM &&
         strcmp(stream_on_default.name, "on") == 0 &&
         stream_on_default.values[0] == 0.0f);
  const Command stream_off = Command_Parse("stream off");
  assert(stream_off.kind == COMMAND_STREAM &&
         strcmp(stream_off.name, "off") == 0);
  const char* stream_cmds[] = {"stream on 1", "stream on 200", "stream on 500"};
  const float stream_hz[] = {1.0f, 200.0f, 500.0f};
  for (unsigned i = 0; i < 3U; ++i) {
    const Command parsed = Command_Parse(stream_cmds[i]);
    assert(parsed.kind == COMMAND_STREAM && strcmp(parsed.name, "on") == 0 &&
           parsed.values[0] == stream_hz[i] && !parsed.stream_torque_ff);
  }
  const Command stream_torque = Command_Parse("stream on 500 torque_ff");
  assert(stream_torque.kind == COMMAND_STREAM &&
         strcmp(stream_torque.name, "on") == 0 &&
         stream_torque.values[0] == 500.0f && stream_torque.stream_torque_ff);
  const Command tone = Command_Parse("tone 0 1000 0.5 200");
  assert(tone.kind == COMMAND_TONE && tone.values[0] == 0.0f &&
         tone.values[1] == 1000.0f && tone.values[2] == 0.5f &&
         tone.values[3] == 200.0f);
  assert(Command_Parse(" tone stop \r\n").kind == COMMAND_TONE_STOP);
  /* tone 只有四个数值或单独的 stop 两种形式。 */
  assert(Command_Parse("tone").kind == COMMAND_INVALID);
  assert(Command_Parse("tone 0 1000 0.5").kind == COMMAND_INVALID);
  assert(Command_Parse("tone 0 1000 0.5 200 1").kind == COMMAND_INVALID);
  assert(Command_Parse("tone stop 0").kind == COMMAND_INVALID);
  assert(Command_Parse("tone start").kind == COMMAND_INVALID);
  const Command play = Command_Parse("tone play startup 0.4");
  assert(play.kind == COMMAND_TONE_PLAY && strcmp(play.name, "startup") == 0 &&
         play.values[0] == 0.4f);
  assert(Command_Parse("tone play startup").kind == COMMAND_INVALID);
  assert(Command_Parse("tone play startup 0.4 1").kind == COMMAND_INVALID);
  assert(Command_Parse("tone play startup x").kind == COMMAND_INVALID);
  assert(Command_Parse("tone play startup inf").kind == COMMAND_INVALID);
  assert(Command_Parse("tone 0 1000 nan 200").kind == COMMAND_INVALID);
  /* 非法类别：未知/空命令、缺参、多参、非有限/溢出数值和尾随字符。 */
  const char* invalid[] = {"",
                           "start",
                           "ready",
                           "ready current extra",
                           "zero extra",
                           "set",
                           "set gain_a",
                           "set gain_a nan",
                           "set gain_b inf",
                           "set gain_a 1e40",
                           "set gain_a 1 x",
                           "set gain_a 0.1x",
                           "table encoder 0",
                           "gain a 0.0081",
                           "open_loop",
                           "open_loop 1.5",
                           "open_loop 1.5 10 20",
                           "open_loop nan 10",
                           "open_loop 1.5 inf",
                           "open_loop 1.5 10x",
                           "impedance",
                           "impedance 0 0 0 0",
                           "impedance 0 0 0 0 0 0",
                           "impedance nan 0 0 0 0",
                           "impedance 0 inf 0 0 0",
                           "impedance 0 0 0 0 1x",
                           "stream",
                           "stream pause",
                           "stream status extra",
                           "stream status 200",
                           "stream off 200",
                           "stream on 0",
                           "stream on -1",
                           "stream on 501",
                           "stream on 200.5",
                           "stream on nan",
                           "stream on inf",
                           "stream on 10x",
                           "stream on torque_ff",
                           "stream on 501 torque_ff",
                           "stream on 200 iq",
                           "stream off 200 torque_ff",
                           "ref",
                           "ref stop extra",
                           "ref ff",
                           "ref ff 2",
                           "ref ff ff=2",
                           "ref step pos 0.5 0.5 ff=1",
                           "ref sine torque 0.5 0.5 ff=1",
                           "ref sine pos 0.5",
                           "ref sine pos 0.5 0.5 ff=1 extra",
                           "ref sine vel 2 0.5",
                           "ref sine vel 2 0.5 1 ff=2",
                           "ref chirp pos 0.2 0.2 3",
                           "ref chirp vel 2 0.2 3 10 0 1 extra"};
  for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
    assert(Command_Parse(invalid[i]).kind == COMMAND_INVALID);
  }
  const Command ref_sine_pos = Command_Parse("ref sine pos 0.5 0.25 ff=1");
  assert(ref_sine_pos.kind == COMMAND_REF &&
         ref_sine_pos.ref_kind == COMMAND_REF_KIND_SINE &&
         ref_sine_pos.ref_mode == COMMAND_REF_MODE_POS &&
         fabsf(ref_sine_pos.values[0] - 0.5f) < 1e-6f &&
         fabsf(ref_sine_pos.values[1] - 0.25f) < 1e-6f &&
         ref_sine_pos.ref_ff == 1U);
  const Command ref_tri_vel = Command_Parse("ref tri vel 3 0.8 -1.5 ff=0");
  assert(ref_tri_vel.kind == COMMAND_REF &&
         ref_tri_vel.ref_kind == COMMAND_REF_KIND_TRIANGLE &&
         ref_tri_vel.ref_mode == COMMAND_REF_MODE_VEL &&
         fabsf(ref_tri_vel.values[0] - 3.0f) < 1e-6f &&
         fabsf(ref_tri_vel.values[1] - 0.8f) < 1e-6f &&
         fabsf(ref_tri_vel.values[2] + 1.5f) < 1e-6f &&
         ref_tri_vel.ref_ff == 0U);
  const Command ref_chirp_vel =
      Command_Parse("ref chirp vel 2.5 0.2 3 10 1.2 ff=1");
  assert(ref_chirp_vel.kind == COMMAND_REF &&
         ref_chirp_vel.ref_kind == COMMAND_REF_KIND_CHIRP &&
         ref_chirp_vel.ref_mode == COMMAND_REF_MODE_VEL &&
         fabsf(ref_chirp_vel.values[0] - 2.5f) < 1e-6f &&
         fabsf(ref_chirp_vel.values[1] - 0.2f) < 1e-6f &&
         fabsf(ref_chirp_vel.values[2] - 3.0f) < 1e-6f &&
         fabsf(ref_chirp_vel.values[3] - 10.0f) < 1e-6f &&
         fabsf(ref_chirp_vel.values[4] - 1.2f) < 1e-6f &&
         ref_chirp_vel.ref_ff == 1U);
  const Command ref_chirp_pos_default_ff =
      Command_Parse("ref chirp pos 0.12 0.2 3 10");
  assert(ref_chirp_pos_default_ff.kind == COMMAND_REF &&
         ref_chirp_pos_default_ff.ref_kind == COMMAND_REF_KIND_CHIRP &&
         ref_chirp_pos_default_ff.ref_mode == COMMAND_REF_MODE_POS &&
         ref_chirp_pos_default_ff.ref_ff == 1U);
  const Command ref_ff0 = Command_Parse("ref ff 0");
  const Command ref_ff1 = Command_Parse("ref ff ff=1");
  assert(ref_ff0.kind == COMMAND_REF_FF && ref_ff0.ref_ff == 0U);
  assert(ref_ff1.kind == COMMAND_REF_FF && ref_ff1.ref_ff == 1U);
  assert(Command_Parse("ref stop").kind == COMMAND_REF_STOP);

  /* audio start|stop|status 与 ready audio 命令解析。 */
  assert(strcmp(Command_Parse("ready audio").name, "audio") == 0);
  assert(Command_Parse("audio stop").kind == COMMAND_AUDIO_STOP);
  assert(Command_Parse("audio status").kind == COMMAND_AUDIO_STATUS);
  const Command a1 = Command_Parse("audio start 16000 0.45");
  assert(a1.kind == COMMAND_AUDIO_START && a1.values[0] == 16000.0f &&
         fabsf(a1.values[1] - 0.45f) < 1e-6f && strcmp(a1.name, "q") == 0 &&
         a1.values[2] == 150.0f);
  const Command a2 = Command_Parse("audio start 12000 0.6 d 220");
  assert(a2.kind == COMMAND_AUDIO_START && a2.values[0] == 12000.0f &&
         fabsf(a2.values[1] - 0.6f) < 1e-6f && strcmp(a2.name, "d") == 0 &&
         a2.values[2] == 220.0f);
  const char* bad_audio[] = {"audio",
                             "audio pause",
                             "audio stop 1",
                             "audio status extra",
                             "audio start 16000",
                             "audio start 16000 0.5 x",
                             "audio start 16000 0.5 q nan",
                             "audio start 16000 0.5 d 200 extra"};
  for (unsigned i = 0; i < sizeof(bad_audio) / sizeof(bad_audio[0]); ++i) {
    assert(Command_Parse(bad_audio[i]).kind == COMMAND_INVALID);
  }

  assert(Command_Parse("can_errors").kind == COMMAND_CAN_ERRORS);
  assert(Command_Parse("can_errors reset").kind == COMMAND_INVALID);

  /* crash status|clear 命令解析。 */
  const Command crash_status = Command_Parse("crash status");
  assert(crash_status.kind == COMMAND_CRASH &&
         strcmp(crash_status.name, "status") == 0);
  const Command crash_clear = Command_Parse(" crash clear \r\n");
  assert(crash_clear.kind == COMMAND_CRASH &&
         strcmp(crash_clear.name, "clear") == 0);
  assert(Command_Parse("crash").kind == COMMAND_INVALID);
  assert(Command_Parse("crash reset").kind == COMMAND_INVALID);
  assert(Command_Parse("crash status 1").kind == COMMAND_INVALID);

  /* history status|read|reset 命令解析。 */
  const Command h_status = Command_Parse("history status");
  assert(h_status.kind == COMMAND_HISTORY &&
         strcmp(h_status.name, "status") == 0);
  const Command h_reset = Command_Parse(" history reset \n");
  assert(h_reset.kind == COMMAND_HISTORY && strcmp(h_reset.name, "reset") == 0);
  const Command h_read_def = Command_Parse("history read 0");
  assert(h_read_def.kind == COMMAND_HISTORY &&
         strcmp(h_read_def.name, "read") == 0 && h_read_def.values[0] == 0.0f &&
         h_read_def.values[1] == 6.0f);
  const Command h_read_slice = Command_Parse("history read 12 4");
  assert(h_read_slice.kind == COMMAND_HISTORY &&
         strcmp(h_read_slice.name, "read") == 0 &&
         h_read_slice.values[0] == 12.0f && h_read_slice.values[1] == 4.0f);
  const Command h_read_max = Command_Parse("history read 0 6");
  assert(h_read_max.kind == COMMAND_HISTORY &&
         strcmp(h_read_max.name, "read") == 0 && h_read_max.values[0] == 0.0f &&
         h_read_max.values[1] == 6.0f);
  const char* bad_history[] = {
      "history",          "history clear",    "history status 1",
      "history read",     "history read -1",  "history read 0 0",
      "history read 0 7", "history read 1.5", "history read 0 2 3",
      "history read abc",
  };
  for (unsigned i = 0; i < sizeof(bad_history) / sizeof(bad_history[0]); ++i) {
    assert(Command_Parse(bad_history[i]).kind == COMMAND_INVALID);
  }
  return 0;
}
