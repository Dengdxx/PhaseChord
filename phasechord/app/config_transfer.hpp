#pragma once

#include "app/config.hpp"

#include <array>

namespace phasechord {

class ConfigTransfer {
 public:
  bool Handle(const char* line, char* reply, std::size_t capacity, AxisConfig& config,
              bool (*ready)(), bool (*apply)());
  void Changed();

 private:
  enum class Mode { kIdle, kSnapshot, kDefaults, kUpload };
  const char* Apply(AxisConfig& config, bool (*apply)());

  std::array<std::uint8_t, kConfigRecordSize> record_{};
  std::size_t cursor_ = 0;
  std::uint32_t revision_ = 0;
  Mode mode_ = Mode::kIdle;
};

}  // namespace phasechord
