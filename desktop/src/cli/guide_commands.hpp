/** @file guide_commands.hpp
 *  @brief 目录型 CLI 的单项会话命令，不提升专家命令的实板结论。
 */
#pragma once

#include "cli.hpp"

namespace bench {
/** args 须由目录命令 parser 解析；console 仅在显式预检/实机执行/恢复时打开。
 *  plan/list 离线且不写文件；run 只在同一 Session 准入和独立确认后执行一次。
 *  参数、记录或准入失败时抛异常，由 runCli 输出退出码。
 */
int runGuideCommand(const Arguments& args, Console& console);
}  // namespace bench
