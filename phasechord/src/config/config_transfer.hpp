/** @file config_transfer.hpp
 *  @brief 定义固件配置传输会话及其分块读写接口。
 */

#pragma once

#include "config/config.hpp"

#include <array>

namespace phasechord {

// 通过 UART 分块读写 v2 配置记录。上传前须读完 snapshot 并以其 revision 执行 begin，
// 再按偏移逐块 write，最后 apply。defaults 供读取默认配置。所有方法均在前台命令上下文调用。
class ConfigTransfer {
 public:
  // 处理以 NUL 结尾的一行命令，行内容不含 CR/LF。reply 须有 capacity 字节并能容纳完整 JSON 回复。
  // ready 在 begin 和 apply 时确认当前可重配；apply 须将 config 应用到系统，成功时返回 true。
  // 首字段不是 cfg 时返回 false。已处理的命令返回 true，是否成功由 JSON 的 ok 字段表示。
  // 应用失败时尝试用旧记录回滚，回滚失败在 JSON 中另行报告。
  bool Handle(const char* line, char* reply, std::size_t capacity, AxisConfig& config,
              bool (*ready)(), bool (*apply)());
  // 外部重配时调用，例如 set、校零或标定写回，递增 revision 并丢弃传输。
  // cfg apply 解码成功后、调用应用回调前会自行递增 revision。
  void Changed();

 private:
  // kIdle 无传输；kSnapshot/kDefaults 正在向外提供记录；kUpload 正在接收记录。
  enum class Mode { kIdle, kSnapshot, kDefaults, kUpload };
  // 解码暂存记录并应用。成功返回 nullptr，失败返回静态错误文本。
  const char* Apply(AxisConfig& config, bool (*apply)());

  // 快照或默认值编码后的待读记录，上传期间则保存已收到的字节。
  std::array<std::uint8_t, kConfigRecordSize> record_{};
  // 下一个 read/write 的字节偏移；协议只允许从 0 开始按块顺序访问。
  std::size_t cursor_ = 0;
  // 配置代次，用于判断预览后配置是否被修改。
  std::uint32_t revision_ = 0;
  Mode mode_ = Mode::kIdle;
};

}  // namespace phasechord
