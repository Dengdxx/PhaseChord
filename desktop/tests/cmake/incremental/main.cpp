/** @file main.cpp
 *  @brief 仅通过自有头文件产生依赖的构建检查源。
 */

#include "probe.hpp"

int value_from_header() { return probe_value; }
