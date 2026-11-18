#include "app/config_transfer.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <string_view>

namespace phasechord {
namespace {

constexpr std::size_t kChunkSize = 48;
constexpr char kHex[] = "0123456789abcdef";

std::string_view Take(std::string_view& line) {
  const auto first = line.find_first_not_of(" \t");
  if (first == line.npos) { line = {}; return {}; }
  line.remove_prefix(first);
  const auto end = line.find_first_of(" \t");
  const auto token = line.substr(0, end);
  line.remove_prefix(token.size());
  return token;
}

bool Unsigned(std::string_view token, std::uint32_t& value) {
  if (token.empty()) { return false; }
  value = 0;
  for (const char digit : token) {
    if (digit < '0' || digit > '9') { return false; }
    const auto next = static_cast<unsigned>(digit - '0');
    if (value > (std::numeric_limits<std::uint32_t>::max() - next) / 10) { return false; }
    value = value * 10 + next;
  }
  return true;
}

int HexDigit(char ch) {
  if (ch >= '0' && ch <= '9') { return ch - '0'; }
  if (ch >= 'a' && ch <= 'f') { return ch - 'a' + 10; }
  return -1;
}

}  // namespace

void ConfigTransfer::Changed() {
  ++revision_;
  mode_ = Mode::kIdle;
}

const char* ConfigTransfer::Apply(AxisConfig& config, bool (*apply)()) {
  AxisConfig candidate;
  if (!ConfigDecodeRecord(record_.data(), candidate)) { return "invalid configuration record"; }
  ConfigEncodeRecord(config, record_.data());
  config = candidate;
  Changed();
  if (apply()) { return nullptr; }
  if (!ConfigDecodeRecord(record_.data(), config) || !apply()) {
    return "configuration application and rollback failed";
  }
  return "configuration application failed; restored previous configuration";
}

bool ConfigTransfer::Handle(const char* request, char* reply, std::size_t capacity,
                            AxisConfig& config, bool (*ready)(), bool (*apply)()) {
  std::string_view line(request);
  if (Take(line) != "cfg") { return false; }
  const auto operation = Take(line);
  const auto argument = Take(line);
  const auto data = Take(line);
  const bool extra = !Take(line).empty();
  const auto tell = [&](const char* error) {
    if (error) {
      std::snprintf(reply, capacity, "{\"ok\":false,\"error\":\"%s\"}\n", error);
    } else {
      std::snprintf(reply, capacity, "{\"ok\":true}\n");
    }
    return true;
  };
  if (extra) { return tell("invalid configuration transfer command"); }

  if ((operation == "snapshot" || operation == "defaults") && argument.empty()) {
    if (mode_ == Mode::kUpload) { return tell("configuration upload in progress; use cfg abort if abandoned"); }
    static constexpr AxisConfig defaults;
    const bool live = operation == "snapshot";
    ConfigEncodeRecord(live ? config : defaults, record_.data());
    mode_ = live ? Mode::kSnapshot : Mode::kDefaults;
    cursor_ = 0;
    std::snprintf(reply, capacity,
                  "{\"ok\":true,\"version\":%lu,\"size\":%zu,\"chunk\":%zu,\"revision\":%lu}\n",
                  static_cast<unsigned long>(kConfigVersion), record_.size(), kChunkSize,
                  static_cast<unsigned long>(revision_));
    return true;
  }
  if (operation == "abort" && argument.empty()) {
    mode_ = Mode::kIdle;
    return tell(nullptr);
  }

  std::uint32_t number;
  if (operation == "begin" && data.empty() && Unsigned(argument, number)) {
    if (mode_ != Mode::kSnapshot || cursor_ != record_.size() || number != revision_) {
      return tell("configuration preview changed; read a fresh snapshot");
    }
    if (!ready()) { return tell("configuration upload requires idle"); }
    mode_ = Mode::kUpload;
    cursor_ = 0;
    return tell(nullptr);
  }
  if (operation == "apply" && argument.empty()) {
    if (mode_ != Mode::kUpload || cursor_ != record_.size()) {
      return tell("configuration upload missing or incomplete");
    }
    mode_ = Mode::kIdle;
    if (!ready()) { return tell("configuration application requires idle"); }
    return tell(Apply(config, apply));
  }
  if (!Unsigned(argument, number) || number != cursor_ || number >= record_.size()) {
    return tell("unexpected configuration chunk offset");
  }
  const auto count = std::min(kChunkSize, record_.size() - cursor_);
  if (operation == "read" && data.empty() &&
      (mode_ == Mode::kSnapshot || mode_ == Mode::kDefaults)) {
    char hex[kChunkSize * 2 + 1];
    for (std::size_t i = 0; i < count; ++i) {
      const auto byte = record_[cursor_ + i];
      hex[2 * i] = kHex[byte >> 4];
      hex[2 * i + 1] = kHex[byte & 15];
    }
    hex[2 * count] = '\0';
    std::snprintf(reply, capacity, "{\"ok\":true,\"offset\":%zu,\"data\":\"%s\"}\n", cursor_, hex);
    cursor_ += count;
    return true;
  }
  if (operation != "write" || mode_ != Mode::kUpload || data.size() != 2 * count) {
    return tell("invalid configuration chunk");
  }
  for (std::size_t i = 0; i < count; ++i) {
    const auto high = HexDigit(data[2 * i]);
    const auto low = HexDigit(data[2 * i + 1]);
    if (high < 0 || low < 0) { return tell("invalid hexadecimal configuration data"); }
    record_[cursor_ + i] = static_cast<std::uint8_t>((high << 4) | low);
  }
  cursor_ += count;
  return tell(nullptr);
}

}  // namespace phasechord
