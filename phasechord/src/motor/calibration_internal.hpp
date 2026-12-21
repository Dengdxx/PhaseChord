/** @file calibration_internal.hpp
 *  @brief calibration.cpp 与各阶段拆分实现共享的内部常量与辅助函数。
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "motor/calibration.hpp"

#if defined(__arm__) && defined(__clang__)
#define PHASECHORD_COLD_CAL __attribute__((minsize))
#define PHASECHORD_COLD_NOINLINE __attribute__((noinline, minsize))
#else
#define PHASECHORD_COLD_CAL
#define PHASECHORD_COLD_NOINLINE
#endif

namespace phasechord::calibration_detail {

inline constexpr int kEncoderBins = PositionEstimatorConfig::correction_size;
inline constexpr int kCountsPerTurn = PositionEstimatorConfig::counts_per_turn;
inline constexpr float kTwoPi = 6.28318530717958647692f;

// 高斯空间核查找表：exp(-0.5 * z²)，z 均匀分布于 [0, 3]（共 64 段、65 点）。
inline constexpr std::array<float, 65> kGaussianLut = {
    1.0f,          0.99890197f,   0.995615111f,  0.990161027f,  0.982575469f,
    0.972907936f,  0.961221141f,  0.947590333f,  0.932102492f,  0.914855401f,
    0.895956621f,  0.875522375f,  0.853676361f,  0.830548506f,  0.806273688f,
    0.78099043f,   0.754839602f,  0.727963126f,  0.700502719f,  0.672598678f,
    0.644388725f,  0.616006927f,  0.587582697f,  0.559239889f,  0.531095991f,
    0.503261427f,  0.47583897f,   0.448923259f,  0.422600443f,  0.396947918f,
    0.372034186f,  0.347918809f,  0.324652467f,  0.3022771f,    0.280826137f,
    0.2603248f,    0.240790474f,  0.222233128f,  0.204655791f,  0.188055056f,
    0.172421624f,  0.157740854f,  0.143993333f,  0.131155443f,  0.119199928f,
    0.108096445f,  0.0978120957f, 0.0883119468f, 0.0795595087f, 0.071517194f,
    0.0641467385f, 0.0574095883f, 0.0512672504f, 0.0456816054f, 0.0406151844f,
    0.0360314087f, 0.0318947934f, 0.0281711181f, 0.0248275643f, 0.0218328225f,
    0.0191571718f, 0.0167725326f, 0.0146524968f, 0.0127723368f, 0.0111089965f,
};

inline float GaussianWeight(float z) {
  if (!(z >= 0.0f && z < 3.0f)) {
    return 0.0f;
  }
  const float scaled = z * (64.0f / 3.0f);
  const auto index = std::min(63U, static_cast<unsigned int>(scaled));
  const float fraction = scaled - static_cast<float>(index);
  return kGaussianLut[index] +
         fraction * (kGaussianLut[index + 1U] - kGaussianLut[index]);
}

// 反向扫转与跨零时网格号可能为负，归一到 [0, size)。
inline int WrapIndex(int grid, int size) {
  const int index = grid % size;
  return index < 0 ? index + size : index;
}

}  // namespace phasechord::calibration_detail
