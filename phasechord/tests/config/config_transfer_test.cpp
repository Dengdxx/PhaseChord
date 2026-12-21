/** @file config_transfer_test.cpp
 *  @brief 配置传输测试：覆盖快照/分块读写/应用流程、版本守卫、预览失效、记录校验和失败回滚。
 */

#include "config/config_transfer.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <iostream>
#include <string>

namespace {

using Record = std::array<std::uint8_t, phasechord::kConfigRecordSize>;

// 应用回调注入：idle 模拟前台空闲，reject_next 让下一次 apply 失败以测试回滚。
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

void Snapshot(phasechord::ConfigTransfer& transfer, unsigned revision,
              const Record& expected) {
  const auto snapshot = Command(transfer, "cfg snapshot");
  assert(snapshot.find("\"version\":" +
                       std::to_string(phasechord::kConfigVersion)) !=
         std::string::npos);
  assert(snapshot.find("\"size\":" +
                       std::to_string(phasechord::kConfigRecordSize)) !=
         std::string::npos);
  assert(snapshot.find("\"revision\":" + std::to_string(revision)) !=
         std::string::npos);
  // 快照以 48 字节分块读回，逐块与期望记录比较。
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
  // 非 cfg 前缀的命令不由配置传输处理。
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
  replacement.outer_loop_mode = phasechord::AxisConfig::kOuterLoopCombined;
  replacement.cascade_position_kp = 3;
  replacement.velocity_kp = .005f;
  replacement.velocity_ki = .01f;
  replacement.velocity_integral_limit_nm = .25f;
  replacement.can_fd = 0;
  replacement.position_filter_hz = 12.5f;
  Record target{};
  phasechord::ConfigEncodeRecord(replacement, target.data());

  Snapshot(transfer, 0, original);
  // 上传只允许在轴空闲时开始。
  idle = false;
  assert(Command(transfer, "cfg begin 0").find("requires idle") != std::string::npos);
  idle = true;
  Ok(transfer, "cfg begin 0");
  assert(Command(transfer, "cfg apply").find("incomplete") != std::string::npos);
  assert(Command(transfer, "cfg write 1 ff").find("offset") != std::string::npos);
  assert(active.can_node_id == 23 && applies == 0);
  // 外部修改使旧快照失效，revision 递增。
  transfer.Changed();
  assert(Command(transfer, "cfg apply").find("missing") != std::string::npos);

  Snapshot(transfer, 1, original);
  assert(Command(transfer, "cfg begin 0").find("preview changed") != std::string::npos);
  Ok(transfer, "cfg begin 1");
  // CRC 或配置校验失败时不得应用候选记录。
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
  // 应用回调拒绝时回滚到旧配置，回滚本身也算一次应用。
  assert(Command(transfer, "cfg apply").find("restored previous configuration") != std::string::npos);
  assert(active.can_node_id == 23 && applies == 2);
  Snapshot(transfer, 2, original);

  Ok(transfer, "cfg begin 2");
  Upload(transfer, target);
  Ok(transfer, "cfg apply");
  assert(active.can_node_id == 24 && active.encoder_correction[255] == 2 && active.cogging[0] == 17000);
  assert(active.outer_loop_mode == replacement.outer_loop_mode &&
         active.cascade_position_kp == 3);
  assert(active.velocity_kp == .005f && active.velocity_ki == .01f &&
         active.velocity_integral_limit_nm == .25f && active.can_fd == 0 &&
         active.position_filter_hz == 12.5f);
  Snapshot(transfer, 3, target);

  // 回滚解码失败时须保留 candidate，不得半脏写 config。
  auto broken = active;
  broken.adc_max_counts = broken.adc_min_counts;
  broken.can_node_id = 99;
  active = broken;
  Record broken_record{};
  phasechord::ConfigEncodeRecord(active, broken_record.data());
  Snapshot(transfer, 3, broken_record);
  Ok(transfer, "cfg begin 3");
  Upload(transfer, target);
  reject_next = true;
  assert(Command(transfer, "cfg apply").find("rollback failed") !=
         std::string::npos);
  assert(active.can_node_id == replacement.can_node_id &&
         active.adc_max_counts == replacement.adc_max_counts);
}
