/** @file simulated_ram_parameters.cpp
 *  @brief 实现离线模拟板的默认 RAM 参数构造，避免设备层反向依赖 CLI。
 */

#include "device/simulated_ram_parameters.hpp"

#include "cli/config_schema_generated.hpp"

namespace device {

QJsonObject simulatedRamParameters(bool calibrated) {
  QJsonObject result;
  const int v2Count = bench::config_schema::VersionFieldCount(2);
  for (int i = 0; i < v2Count; ++i) {
    result[QString::fromLatin1(bench::config_schema::kFields[i].key)] = 0;
  }
  const double gain = 3.3 / (4096 * .005 * 20);
  const QJsonObject values{{"pwm_hz", 20000},
                           {"deadtime_ns", 200},
                           {"deadline_margin_ns", 2000},
                           {"sample_fraction", .9},
                           {"min_duty", .15},
                           {"pll_filter_hz", 400},
                           {"direction", 1},
                           {"bus_voltage_v", 12},
                           {"current_limit_a", 1},
                           {"trip_current_a", 2},
                           {"pole_pairs", 7},
                           {"phase_resistance_ohm", calibrated ? .8 : 0},
                           {"phase_inductance_h", calibrated ? .001 : 0},
                           {"commutation_calibrated", calibrated ? 1 : 0},
                           {"current_zero_valid_mask", calibrated ? 7 : 0},
                           {"current_bandwidth_hz", 200},
                           {"torque_constant_nm_per_a", .1},
                           {"torque_limit_nm", .1},
                           {"velocity_limit_turns_s", .5},
                           {"position_kp", 1},
                           {"stop_ramp_a_s", 1},
                           {"command_timeout_ms", 500},
                           {"offset_a", 2048},
                           {"offset_b", 2048},
                           {"offset_c", 2048},
                           {"gain_a", gain},
                           {"gain_b", gain},
                           {"gain_c", gain},
                           {"calibration_voltage_v", .6},
                           {"calibration_current_a", .5},
                           {"calibration_speed_turns_s", .2},
                           {"calibration_settle_s", .1},
                           {"deadtime_blend_a", .1},
                           {"can_node_id", 1},
                           {"can_fd", 1},
                           {"adc_min_counts", 1},
                           {"adc_max_counts", 4094},
                           {"friction_blend_turns_s", .01},
                           {"viscous_nm_s_per_turn", 0}};
  for (auto it = values.begin(); it != values.end(); ++it) {
    result[it.key()] = it.value();
  }
  return result;
}

}  // namespace device
