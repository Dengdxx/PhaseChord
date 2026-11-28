/** @file control_profile.c
 *  @brief 聚合完整电流快环的分段最大 DWT 耗时，排除空闲和缺段帧。
 */

#include "board/control_profile.h"

ControlProfile_Frame control_profile_frame;
static ControlProfile_Snapshot accumulated;

static void RecordMax(uint32_t* maximum, uint32_t value) {
  if (value > *maximum) {
    *maximum = value;
  }
}

void ControlProfile_Accumulate(ControlProfile_Snapshot* stats,
                               const ControlProfile_Frame* frame) {
  const uint32_t required =
      (1u << CONTROL_PROFILE_IRQ_ENTRY) | (1u << CONTROL_PROFILE_SPI_READY) |
      (1u << CONTROL_PROFILE_ESTIMATOR_DONE) |
      (1u << CONTROL_PROFILE_CURRENT_DONE) |
      (1u << CONTROL_PROFILE_PWM_COMMITTED) | (1u << CONTROL_PROFILE_IRQ_END);
  ++stats->frames;
  stats->last_cycle = frame->cycle;
  stats->last_valid_mask = frame->valid_mask;
  if ((frame->valid_mask & required) != required) {
    ++stats->discarded_frames;
    return;
  }

  ++stats->current_frames;
  for (unsigned stage = CONTROL_PROFILE_SPI_READY;
       stage <= CONTROL_PROFILE_PWM_COMMITTED; ++stage) {
    RecordMax(&stats->max_segment_cycles[stage],
              frame->ticks[stage] - frame->ticks[stage - 1]);
  }
  uint32_t tail_start = frame->ticks[CONTROL_PROFILE_PWM_COMMITTED];
  if ((frame->valid_mask & (1u << CONTROL_PROFILE_OUTER_DONE)) != 0) {
    RecordMax(&stats->max_segment_cycles[CONTROL_PROFILE_OUTER_DONE],
              frame->ticks[CONTROL_PROFILE_OUTER_DONE] - tail_start);
    tail_start = frame->ticks[CONTROL_PROFILE_OUTER_DONE];
  }
  RecordMax(&stats->max_segment_cycles[CONTROL_PROFILE_IRQ_END],
            frame->ticks[CONTROL_PROFILE_IRQ_END] - tail_start);
  RecordMax(&stats->max_to_pwm_cycles,
            frame->ticks[CONTROL_PROFILE_PWM_COMMITTED] -
                frame->ticks[CONTROL_PROFILE_IRQ_ENTRY]);
  RecordMax(&stats->max_irq_cycles,
            frame->ticks[CONTROL_PROFILE_IRQ_END] -
                frame->ticks[CONTROL_PROFILE_IRQ_ENTRY]);
}

void ControlProfile_ResetStats(ControlProfile_Snapshot* stats) {
  *stats = (ControlProfile_Snapshot){0};
}

void ControlProfile_GetSnapshot(ControlProfile_Snapshot* snapshot) {
  *snapshot = accumulated;
}

void ControlProfile_Reset(void) {
  ControlProfile_ResetStats(&accumulated);
  control_profile_frame = (ControlProfile_Frame){0};
}

void ControlProfile_Finish(void) {
  ControlProfile_Accumulate(&accumulated, &control_profile_frame);
  control_profile_frame.valid_mask = 0;
}
