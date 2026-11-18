#include "app/config_transfer.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <iostream>
#include <string>

namespace {

using Record = std::array<std::uint8_t, phasechord::kConfigRecordSize>;

phasechord::AxisConfig active;
bool idle = true;
unsigned applies = 0;
bool reject_next = false;

bool Ready() { return idle; }

bool Apply() {
  ++applies;
  const bool accept = !reject_next;
  reject_next = false;
  return accept;
}

std::string Command(phasechord::ConfigTransfer& transfer, const std::string& request) {
  char reply[180];
  assert(transfer.Handle(request.c_str(), reply, sizeof(reply), active, Ready, Apply));
  return reply;
}

void Ok(phasechord::ConfigTransfer& transfer, const std::string& request) {
  assert(Command(transfer, request).find("\"ok\":true") != std::string::npos);
}

std::string Hex(const std::uint8_t* data, std::size_t count) {
  std::string result;
  constexpr char digits[] = "0123456789abcdef";
  for (std::size_t i = 0; i < count; ++i) {
    result.push_back(digits[data[i] >> 4]);
    result.push_back(digits[data[i] & 15]);
  }
  return result;
}

void Snapshot(phasechord::ConfigTransfer& transfer, unsigned revision, const Record& expected) {
  assert(Command(transfer, "cfg snapshot").find("\"revision\":" + std::to_string(revision)) != std::string::npos);
  for (std::size_t offset = 0; offset < expected.size(); offset += 48) {
    const auto chunk = Hex(expected.data() + offset, std::min<std::size_t>(48, expected.size() - offset));
    assert(Command(transfer, "cfg read " + std::to_string(offset)).find(chunk) != std::string::npos);
  }
}

void Upload(phasechord::ConfigTransfer& transfer, const Record& record) {
  for (std::size_t offset = 0; offset < record.size(); offset += 48) {
    Ok(transfer, "cfg write " + std::to_string(offset) + " " +
       Hex(record.data() + offset, std::min<std::size_t>(48, record.size() - offset)));
  }
}

}  // namespace

int main() {
  phasechord::ConfigTransfer transfer;
  char reply[100];
  assert(!transfer.Handle("set can_node_id 2", reply, sizeof(reply), active, Ready, Apply));
  active.can_node_id = 23;
  active.encoder_correction[255] = -17;
  active.cogging[0] = -27000;
  Record original{};
  phasechord::ConfigEncodeRecord(active, original.data());
  auto replacement = active;
  replacement.can_node_id = 24;
  replacement.encoder_correction[255] = 2;
  replacement.cogging[0] = 17000;
  Record target{};
  phasechord::ConfigEncodeRecord(replacement, target.data());

  Snapshot(transfer, 0, original);
  idle = false;
  assert(Command(transfer, "cfg begin 0").find("requires idle") != std::string::npos);
  idle = true;
  Ok(transfer, "cfg begin 0");
  assert(Command(transfer, "cfg apply").find("incomplete") != std::string::npos);
  assert(Command(transfer, "cfg write 1 ff").find("offset") != std::string::npos);
  assert(active.can_node_id == 23 && applies == 0);
  transfer.Changed();
  assert(Command(transfer, "cfg apply").find("missing") != std::string::npos);

  Snapshot(transfer, 1, original);
  assert(Command(transfer, "cfg begin 0").find("preview changed") != std::string::npos);
  Ok(transfer, "cfg begin 1");
  auto corrupt = target;
  corrupt.back() ^= 1;
  Upload(transfer, corrupt);
  assert(Command(transfer, "cfg apply").find("invalid configuration record") != std::string::npos);
  assert(active.can_node_id == 23 && applies == 0);

  Snapshot(transfer, 1, original);
  Ok(transfer, "cfg begin 1");
  auto invalid = replacement;
  invalid.adc_max_counts = invalid.adc_min_counts;
  Record bad_range{};
  phasechord::ConfigEncodeRecord(invalid, bad_range.data());
  Upload(transfer, bad_range);
  assert(Command(transfer, "cfg apply").find("invalid configuration record") != std::string::npos);
  assert(active.can_node_id == 23 && applies == 0);

  Snapshot(transfer, 1, original);
  Ok(transfer, "cfg begin 1");
  Upload(transfer, target);
  idle = false;
  assert(Command(transfer, "cfg apply").find("requires idle") != std::string::npos);
  assert(active.can_node_id == 23 && applies == 0);
  idle = true;

  Snapshot(transfer, 1, original);
  Ok(transfer, "cfg begin 1");
  Upload(transfer, target);
  reject_next = true;
  assert(Command(transfer, "cfg apply").find("restored previous configuration") != std::string::npos);
  assert(active.can_node_id == 23 && applies == 2);
  Snapshot(transfer, 2, original);

  Ok(transfer, "cfg begin 2");
  Upload(transfer, target);
  Ok(transfer, "cfg apply");
  assert(active.can_node_id == 24 && active.encoder_correction[255] == 2 && active.cogging[0] == 17000);
  Snapshot(transfer, 3, target);
}
