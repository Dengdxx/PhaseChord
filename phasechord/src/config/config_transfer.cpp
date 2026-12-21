/** @file config_transfer.cpp
 *  @brief 实现配置记录的分块传输、预览和应用。
 */

#include "config/config_transfer.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <string_view>

namespace phasechord {
namespace {

// 每块的原始字节数上限；十六进制字段占实际块长的两倍。
constexpr std::size_t kChunkSize = 48;
constexpr char kHex[] = "0123456789abcdef";

// 取下一个以空格或制表符分隔的字段；前导空白被跳过，行尾返回空串。
std::string_view Take(std::string_view& line) {
  const auto first = line.find_first_not_of(" \t");
  if (first == line.npos) { line = {}; return {}; }
  line.remove_prefix(first);
  const auto end = line.find_first_of(" \t");
  const auto token = line.substr(0, end);
  line.remove_prefix(token.size());
  return token;
}

// 只接受十进制数字；溢出 uint32 或含其他字符时返回 false。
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

// 只接受小写 a–f；大写字母按非法字符拒绝，传输端须输出小写十六进制。
int HexDigit(char ch) {
  if (ch >= '0' && ch <= '9') { return ch - '0'; }
  if (ch >= 'a' && ch <= 'f') { return ch - 'a' + 10; }
  return -1;
}

// 在独立栈帧构造并编码默认配置，避免 1044 B 含全零表的常量常驻 Flash .rodata，
// 且与 Apply() 分支互斥，不增加峰值栈深。
#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#endif
void EncodeDefaultRecord(std::uint8_t* record) {
  const AxisConfig defaults;
  ConfigEncodeRecord(defaults, record);
}

}  // namespace

void ConfigTransfer::Changed() {
  ++revision_;
  mode_ = Mode::kIdle;
}

// 先把旧配置编码进 record_ 作为回滚副本，再应用候选配置。
// 若回滚应用也失败，内存中的配置与硬件状态可能不一致。
const char* ConfigTransfer::Apply(AxisConfig& config, bool (*apply)()) {
  AxisConfig candidate;
  if (!ConfigDecodeRecord(record_.data(), record_.size(), candidate)) {
    return "invalid configuration record";
  }
  ConfigEncodeRecord(config, record_.data());
  config = candidate;
  Changed();
  if (apply()) { return nullptr; }
  // 复用栈上 candidate 解码回滚副本，避免回滚解码失败时半脏写 config。
  if (!ConfigDecodeRecord(record_.data(), record_.size(), candidate)) {
    return "configuration application and rollback failed";
  }
  config = candidate;
  if (!apply()) {
    return "configuration application and rollback failed";
  }
  return "configuration application failed; restored previous configuration";
}

bool ConfigTransfer::Handle(const char* request, char* reply, std::size_t capacity,
                            AxisConfig& config, bool (*ready)(), bool (*apply)()) {
  std::string_view line(request);
  if (Take(line) != "cfg") { return false; }
  // 依次取操作、参数与数据；多出的字段一律视为非法，避免静默忽略拼写错误。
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
    // 上传态下即使数据已收齐也拒绝读取快照或默认值，避免覆盖待应用的记录。
    if (mode_ == Mode::kUpload) { return tell("configuration upload in progress; use cfg abort if abandoned"); }
    const bool live = operation == "snapshot";
    if (live) {
      ConfigEncodeRecord(config, record_.data());
    } else {
      EncodeDefaultRecord(record_.data());
    }
    mode_ = live ? Mode::kSnapshot : Mode::kDefaults;
    cursor_ = 0;
    // revision 供客户端在 begin 时回传，确保上传基于未被其他写入改动的预览。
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
    // 必须已完整读完快照且 revision 未变；ready() 保证轴处于可停机重建的空闲状态。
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
    // 先退出上传态：即使应用失败，也必须重新完整上传才能再次尝试。
    mode_ = Mode::kIdle;
    if (!ready()) { return tell("configuration application requires idle"); }
    return tell(Apply(config, apply));
  }
  // read/write 只允许顺序访问：请求偏移必须等于当前游标。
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
  // write 的数据长度必须与本次剩余块一致，短块或长块都拒绝，随后才校验十六进制字符。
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
