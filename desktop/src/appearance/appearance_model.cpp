/** @file appearance_model.cpp
 *  @brief 实现主题令牌同步与外观编辑器状态管理。
 */

#include "appearance_model.hpp"

#include <QRegularExpression>
#include <algorithm>
#include <array>
#include <cmath>

#include "wave/wave_data.hpp"

using namespace Qt::StringLiterals;

namespace {

constexpr int kAccentRole = 3;

struct RoleDescriptor {
  const char16_t* label;
  QColor (AppearanceTheme::*getter)() const;
  QColor AppearanceOverrides::* member;
};

constexpr std::array<RoleDescriptor, AppearanceEditorModel::kRoleCount> kRoles{{
    {u"窗口背景", &AppearanceTheme::background,
     &AppearanceOverrides::background},
    {u"面板背景", &AppearanceTheme::surface, &AppearanceOverrides::surface},
    {u"文字颜色", &AppearanceTheme::text, &AppearanceOverrides::text},
    {u"强调色", &AppearanceTheme::accent, &AppearanceOverrides::accent},
}};

struct HarmonySpec {
  const char16_t* label;
  AppearanceHarmony mode;
};

constexpr std::array<HarmonySpec, 10> kHarmonies{{
    {u"自定义", AppearanceHarmony::Custom},
    {u"类似色", AppearanceHarmony::Analogous},
    {u"单色", AppearanceHarmony::Monochromatic},
    {u"三色", AppearanceHarmony::Triad},
    {u"互补色", AppearanceHarmony::Complementary},
    {u"分裂互补色", AppearanceHarmony::SplitComplementary},
    {u"双分裂互补色", AppearanceHarmony::DoubleSplitComplementary},
    {u"方形", AppearanceHarmony::Square},
    {u"复合色", AppearanceHarmony::Compound},
    {u"色调", AppearanceHarmony::Shades},
}};

ThemeManager* g_global_theme = nullptr;

QString Hex(const QColor& color) {
  return color.name(QColor::HexRgb).toUpper();
}

QColor MixTone(const QColor& base, int target_channel, double amount) {
  const auto mix = [target_channel, amount](int c) {
    return qRound(c + (target_channel - c) * amount);
  };
  return {mix(base.red()), mix(base.green()), mix(base.blue())};
}

}  // namespace

ThemeManager::ThemeManager(QObject* parent) : QObject(parent) {}

ThemeManager* ThemeManager::globalInstance() {
  if (g_global_theme) {
    return g_global_theme;
  }
  static ThemeManager fallback;
  return &fallback;
}

void ThemeManager::setGlobalInstance(ThemeManager* instance) {
  g_global_theme = instance;
}

void ThemeManager::setTheme(const AppearanceTheme& theme) {
  if (theme_.overrides() == theme.overrides()) {
    return;
  }
  theme_ = theme;
  emit changed();
}

QString ThemeManager::formatSpinNumber(double value, int decimals,
                                       bool naturalDecimals) const {
  if (!std::isfinite(value)) return {};
  const int digits = std::max(0, decimals);
  QString text = QString::number(value, 'f', digits);
  if (naturalDecimals && digits > 0) {
    static const QRegularExpression kTrailingZeros(QStringLiteral("\\.?0+$"));
    text.remove(kTrailingZeros);
    if (text == u"-0"_s) text = u"0"_s;
  }
  return text;
}

double ThemeManager::clampAndRoundSpin(double value, double minVal,
                                       double maxVal, int decimals) const {
  const double clamped = std::clamp(value, minVal, maxVal);
  const double factor = std::pow(10.0, std::max(0, decimals));
  return std::round(clamped * factor) / factor;
}

AppearanceEditorModel::AppearanceEditorModel(
    const AppearanceOverrides& initial,
    std::function<bool(const AppearanceOverrides&)> apply_callback,
    QObject* parent)
    : QObject(parent),
      saved_(AppearanceTheme(initial).overrides()),
      apply_callback_(std::move(apply_callback)) {
  preview_plot_.setCompact(true);
  preview_plot_.setShowLegend(false);
  QString err;
  const auto model = wave::load(u":/wave-demo.csv"_s, err);
  if (model && !model->captures.isEmpty()) {
    WavePlotChannel ch;
    ch.name = u"Iq 电流"_s;
    ch.unit = u"A"_s;
    ch.baseline = model->captures.first().series(wave::Signal::Iq);
    ch.discrete = false;
    ch.colorIndex = static_cast<int>(wave::Signal::Iq);
    preview_plot_.setChannels({ch}, true);
  }
  loadOverridesToDraft(saved_, true);
}

void AppearanceEditorModel::setSavedOverrides(
    const AppearanceOverrides& saved) {
  saved_ = AppearanceTheme(saved).overrides();
  loadOverridesToDraft(saved_, true);
}

QStringList AppearanceEditorModel::roleLabels() const {
  QStringList list;
  for (const auto& role : kRoles) {
    list.append(QString::fromUtf16(role.label));
  }
  return list;
}

QStringList AppearanceEditorModel::roleHexes() const {
  return {role_hex_[0], role_hex_[1], role_hex_[2], role_hex_[3]};
}

QVariantList AppearanceEditorModel::roleColors() const {
  const AppearanceTheme theme(draft_);
  QVariantList out;
  for (const auto& role : kRoles) {
    out.append((theme.*role.getter)());
  }
  return out;
}

QString AppearanceEditorModel::activeRoleLabel() const {
  return QString::fromUtf16(kRoles[active_role_].label);
}

QStringList AppearanceEditorModel::harmonyLabels() const {
  QStringList out;
  for (const auto& h : kHarmonies) {
    out.append(QString::fromUtf16(h.label));
  }
  return out;
}

QVariantList AppearanceEditorModel::toneColors() const {
  QVariantList out;
  const QColor base = tone_ramps_[active_role_].base;
  for (int i = 0; i < kToneCount; ++i) {
    out.append(toneStepColor(base, i));
  }
  return out;
}

QColor AppearanceEditorModel::valuePeakColor() const {
  const QColor c = activeColor();
  const float h = c.hsvHueF() >= 0.0f ? c.hsvHueF() : 0.0f;
  const float s = c.hsvSaturationF();
  return QColor::fromRgb(QColor::fromHsvF(h, s, 1.0f).rgb());
}

void AppearanceEditorModel::selectRole(int index) {
  if (index < 0 || index >= kRoleCount || active_role_ == index) {
    return;
  }
  active_role_ = index;
  emit stateChanged();
}

void AppearanceEditorModel::setRoleHex(int index, const QString& text) {
  if (index < 0 || index >= kRoleCount) {
    return;
  }
  if (role_hex_[index] == text) {
    return;
  }
  role_hex_[index] = text;
  harmony_mode_ = 0;
  refreshState(false);
  const QColor parsed = parseAppearanceColor(text);
  if (parsed.isValid() && tone_ramps_[index].base != parsed) {
    tone_ramps_[index] = {parsed, kOriginalTone};
    emit stateChanged();
  }
}

void AppearanceEditorModel::normalizeRoleHex(int index) {
  if (index < 0 || index >= kRoleCount) {
    return;
  }
  const QColor parsed = parseAppearanceColor(role_hex_[index]);
  if (parsed.isValid()) {
    const QString normalized = Hex(parsed);
    if (role_hex_[index] != normalized) {
      role_hex_[index] = normalized;
      emit stateChanged();
    }
  }
}

void AppearanceEditorModel::applyWheelColors(const QVariantList& colors,
                                             bool harmony_rotation) {
  if (colors.size() < kRoleCount) {
    return;
  }
  const AppearanceTheme before(draft_);
  const AppearanceTheme defaults;
  for (int i = 0; i < kRoleCount; ++i) {
    const QColor next = colors[i].value<QColor>().toRgb();
    if (!next.isValid()) {
      continue;
    }
    const QColor prev = (before.*kRoles[i].getter)();
    if (next != prev) {
      draft_.*(kRoles[i].member) =
          (next == (defaults.*kRoles[i].getter)()) ? QColor{} : next;
      role_hex_[i] = Hex(next);
      tone_ramps_[i] = {next, kOriginalTone};
    }
  }
  if (!harmony_rotation) {
    harmony_mode_ = 0;
  }
  refreshState(false);
}

void AppearanceEditorModel::setActiveValue(int value) {
  const int clamped = std::clamp(value, 0, 255);
  const AppearanceTheme current(draft_);
  const QColor prev = (current.*kRoles[active_role_].getter)();
  const float h = prev.hsvHueF() >= 0.0f ? prev.hsvHueF() : 0.0f;
  const float s = prev.hsvSaturationF();
  const QColor next =
      QColor::fromRgb(QColor::fromHsvF(h, s, clamped / 255.0f).rgb());
  harmony_mode_ = 0;
  const AppearanceTheme defaults;
  draft_.*(kRoles[active_role_].member) =
      (next == (defaults.*kRoles[active_role_].getter)()) ? QColor{} : next;
  role_hex_[active_role_] = Hex(next);
  tone_ramps_[active_role_] = {next, kOriginalTone};
  refreshState(false);
}

void AppearanceEditorModel::selectTone(int step_index) {
  if (step_index < 0 || step_index >= kToneCount) {
    return;
  }
  auto& ramp = tone_ramps_[active_role_];
  const QColor next = toneStepColor(ramp.base, step_index);
  ramp.selected = step_index;
  harmony_mode_ = 0;
  const AppearanceTheme defaults;
  draft_.*(kRoles[active_role_].member) =
      (next == (defaults.*kRoles[active_role_].getter)()) ? QColor{} : next;
  role_hex_[active_role_] = Hex(next);
  refreshState(false);
}

void AppearanceEditorModel::setHarmonyMode(int index) {
  if (index < 0 || index >= static_cast<int>(kHarmonies.size())) {
    return;
  }
  harmony_mode_ = index;
  if (harmony_mode_ == 0) {
    emit stateChanged();
    return;
  }
  active_role_ = kAccentRole;
  const auto next = makeHarmonyPalette(AppearanceTheme(draft_),
                                       kHarmonies[harmony_mode_].mode);
  loadOverridesToDraft(next, false);
}

void AppearanceEditorModel::setLinkHues(bool linked) {
  if (link_hues_ == linked) {
    return;
  }
  link_hues_ = linked;
  emit stateChanged();
}

void AppearanceEditorModel::randomize() {
  const auto next = randomAppearancePalette(AppearanceTheme(draft_),
                                            kHarmonies[harmony_mode_].mode);
  loadOverridesToDraft(next, false);
}

void AppearanceEditorModel::resetDefault() { loadOverridesToDraft({}, true); }

void AppearanceEditorModel::undo() { loadOverridesToDraft(saved_, true); }

bool AppearanceEditorModel::apply() {
  if (!can_apply_) {
    return false;
  }
  if (apply_callback_ && !apply_callback_(draft_)) {
    feedback_ = u"无法保存配色。请检查本机设置的写入权限后重试。"_s;
    emit stateChanged();
    return false;
  }
  saved_ = AppearanceTheme(draft_).overrides();
  refreshState(true);
  return true;
}

QColor AppearanceEditorModel::activeColor() const {
  const AppearanceTheme theme(draft_);
  return (theme.*kRoles[active_role_].getter)();
}

QColor AppearanceEditorModel::toneStepColor(const QColor& base,
                                            int step_index) {
  const int offset = step_index - kOriginalTone;
  if (offset == 0) {
    return base;
  }
  const int target = offset < 0 ? 255 : 0;
  return MixTone(base, target, std::abs(offset) * 0.2);
}

void AppearanceEditorModel::resetToneRamp(int index) {
  const AppearanceTheme theme(draft_);
  tone_ramps_[index] = {(theme.*kRoles[index].getter)(), kOriginalTone};
}

void AppearanceEditorModel::loadOverridesToDraft(
    const AppearanceOverrides& overrides, bool reset_harmony) {
  if (reset_harmony) {
    harmony_mode_ = 0;
  }
  draft_ = AppearanceTheme(overrides).overrides();
  refreshState(true);
  for (int i = 0; i < kRoleCount; ++i) {
    resetToneRamp(i);
  }
  emit stateChanged();
}

void AppearanceEditorModel::refreshState(bool sync_hexes) {
  const AppearanceTheme defaults;
  QString err;
  for (int i = 0; i < kRoleCount; ++i) {
    const auto& role = kRoles[i];
    if (sync_hexes) {
      const AppearanceTheme draft_theme(draft_);
      role_hex_[i] = Hex((draft_theme.*role.getter)());
    } else {
      const QColor parsed = parseAppearanceColor(role_hex_[i]);
      if (parsed.isValid()) {
        draft_.*role.member =
            (parsed == (defaults.*role.getter)()) ? QColor{} : parsed;
        if (tone_ramps_[i].base != parsed &&
            toneStepColor(tone_ramps_[i].base, tone_ramps_[i].selected) !=
                parsed) {
          tone_ramps_[i] = {parsed, kOriginalTone};
        }
      } else if (err.isEmpty()) {
        err = u"%1的色值应为 #RRGGBB 格式。"_s.arg(
            QString::fromUtf16(role.label));
      }
    }
  }

  const AppearanceTheme theme(draft_);
  preview_theme_.setTheme(theme);
  preview_plot_.setAppearance(theme);

  const bool invalid_input = !err.isEmpty();
  if (!invalid_input) {
    err = theme.contrastError();
    const double win_ratio =
        AppearanceTheme::contrastRatio(theme.text(), theme.background());
    const double surf_ratio =
        AppearanceTheme::contrastRatio(theme.text(), theme.surface());
    contrast_summary_ = u"窗口 %1:1 · 面板 %2:1"_s.arg(win_ratio, 0, 'f', 1)
                            .arg(surf_ratio, 0, 'f', 1);
  } else {
    contrast_summary_ = u"色值格式待修正"_s;
  }

  feedback_ = err;
  const bool has_changes = invalid_input || !(theme.overrides() == saved_);
  can_reset_ = invalid_input || !(theme.overrides() == AppearanceOverrides{});
  can_undo_ = has_changes;
  can_apply_ = has_changes && feedback_.isEmpty();
  emit stateChanged();
}
