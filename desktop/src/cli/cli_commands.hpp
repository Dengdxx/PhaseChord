/** @file cli_commands.hpp
 *  @brief CLI 各子命令处理器声明（内部拆分单元）。
 */

#pragma once

#include <QStringList>

#include "cli/cli.hpp"

namespace bench::cli_detail {

int runIdentifyMechanics(const Arguments& a, const QStringList& labels);
int runIdentifyMotor(const Arguments& a, Console& console);
int runListStages();
int runListPorts();
int runListCanChannels(const Arguments& a);
int runAnalyze(const Arguments& a);
int runCompare(const Arguments& a);
int runGain(const Arguments& a);
int runSingleCommand(const Arguments& a, Console& console);
int runAudioStream(const Arguments& a, Console& console);
int runExportScope(const Arguments& a);
int runDoctor(const Arguments& a, Console& console);

}  // namespace bench::cli_detail
