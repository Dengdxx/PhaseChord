/** @file wave_export.hpp
 *  @brief 板上录波导出接口。
 */

#pragma once

#include <QJsonArray>
#include <QString>

namespace wave {
// 把一次板上录波写成新的试验目录，目录内为 trace.csv 和 result.json。
// parentDir 须可创建子目录，tickHz 须为有限的正频率（Hz）。rows 须非空并按采样顺序排列。
// 每项须为 trace get 应答对象，tick 须为 32 位无符号整数，ok 不得为 false。其余字段无效时留空。
// 目录名冲突时追加序号。成功返回新目录的绝对路径并清空 error；失败返回空串并写入原因。
// 写入失败时尝试删除本次输出的文件和子目录。
QString saveBoardTrace(const QString& parentDir, double tickHz, const QJsonArray& rows,
                       QString& error);
}
