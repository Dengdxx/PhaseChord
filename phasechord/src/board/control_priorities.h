/** @file control_priorities.h
 *  @brief 定义采样与编码器的 NVIC 优先级，供中断配置和前台临界区共用。
 */
#ifndef G431_CONTROL_PRIORITIES_H
#define G431_CONTROL_PRIORITIES_H

#ifndef PHASECHORD_ENCODER_ASYNC
#define PHASECHORD_ENCODER_ASYNC 1
#endif

enum {
  G431_ENCODER_IRQ_PRIORITY = 1,
  G431_ADC_IRQ_PRIORITY = PHASECHORD_ENCODER_ASYNC ? 2 : 1,
  G431_COMM_IRQ_PRIORITY = 3,
};

#endif
