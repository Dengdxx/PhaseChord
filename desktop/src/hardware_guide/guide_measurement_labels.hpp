/** @file guide_measurement_labels.hpp
 *  @brief 目录搜索和详情使用同一份供电测项标签与位号。
 */
#pragma once

#include <QString>
#include <array>

namespace guide {
struct PowerMeasureMeta {
  const char16_t* id;
  const char16_t* label;
  const char16_t* tokens;
  bool in_vgs_group;
};

inline constexpr std::array<PowerMeasureMeta, 13> kPowerMeta{{
    {u"dcbus", u"DCBUS 母线电压", u"DCBUS PGND C1 MT2492", false},
    {u"5v", u"5V 供电", u"5V GND C20 U20", false},
    {u"vcc", u"VCC 数字供电", u"VCC GND C27 U3 3.3V", false},
    {u"vcca", u"VCCA 模拟供电", u"VCCA GND C21 U7 VDDA VREF+", false},
    {u"vgs-supply", u"VGS 驱动电源", u"VGS GND C72 U20", false},
    {u"static-current", u"静态母线电流", u"I_BUS 静态电流", false},
    {u"vgs-low-a", u"A 相低侧 Vgs（Q10）", u"Q10 C47 D10 PGND 低侧 六路", true},
    {u"vgs-low-b", u"B 相低侧 Vgs（Q11）", u"Q11 C43 D5 PGND 低侧 六路", true},
    {u"vgs-low-c", u"C 相低侧 Vgs（Q12）", u"Q12 C29 D2 PGND 低侧 六路", true},
    {u"vgs-high-a", u"A 相高侧 Vgs（Q7）", u"Q7 C45 D9 IC+ 高侧 六路", true},
    {u"vgs-high-b", u"B 相高侧 Vgs（Q8）", u"Q8 C44 D8 IB+ 高侧 六路", true},
    {u"vgs-high-c", u"C 相高侧 Vgs（Q9）", u"Q9 C28 D1 IA+ 高侧 六路", true},
    {u"safe-end", u"断电与安全结束", u"断电 安全结束 OFF", false},
}};

/** 按稳定测项 ID 查找供电标签与位号；未标注的测项返回 nullptr。 */
inline const PowerMeasureMeta* FindPowerMeta(const QString& id) {
  for (const auto& entry : kPowerMeta) {
    if (id == QString::fromUtf16(entry.id)) {
      return &entry;
    }
  }
  return nullptr;
}
}  // namespace guide
