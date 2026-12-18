/** @file appearance.cpp
 *  @brief 实现工作台主题语义色解析、WCAG 对比度计算与设置读写。
 */

#include "appearance.hpp"

#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <array>
#include <cmath>

using namespace Qt::StringLiterals;

namespace {

constexpr auto kDefaultBackground = "#faf9f5";
constexpr auto kDefaultSurface = "#fffefb";
constexpr auto kDefaultText = "#141413";
constexpr auto kDefaultAccent = "#d97757";
constexpr auto kDefaultBanner = "#fffefb";
constexpr auto kDefaultBannerLine = "#e2e0d6";
constexpr auto kDefaultSummary = "#f2f0e8";
constexpr auto kDefaultDetail = "#f2f0e8";
constexpr auto kDefaultSubtle = "#f2f0e8";
constexpr auto kDefaultSelection = "#e8e6dc";
constexpr auto kDefaultPrimary = "#ba5332";
constexpr double kTextContrast = 4.5;
constexpr double kIndicatorContrast = 3.0;

constexpr std::array<const char*, 8> kChannelHexColors{
    "#7848a9", "#a23055", "#755e9e", "#26725e",
    "#aa4e22", "#b43e61", "#2b6972", "#3c4a5d"};

QColor Mix(const QColor& first, const QColor& second, double fraction) {
  const auto channel = [fraction](int a, int b) {
    return qRound(a + (b - a) * fraction);
  };
  return {channel(first.red(), second.red()),
          channel(first.green(), second.green()),
          channel(first.blue(), second.blue())};
}

double Luminance(const QColor& color) {
  const auto linear = [](float component) {
    return component <= 0.04045f ? component / 12.92
                                 : std::pow((component + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) +
         0.0722 * linear(color.blueF());
}

double Contrast(const QColor& first, const QColor& second) {
  const double a = Luminance(first) + 0.05;
  const double b = Luminance(second) + 0.05;
  return qMax(a, b) / qMin(a, b);
}

QColor ContrastingInk(const QColor& background) {
  const double light = Luminance(background) + 0.05;
  return light / 0.05 < 1.05 / light ? QColor(Qt::white) : QColor(Qt::black);
}

QColor Readable(const QColor& ink, const QColor& background,
                double ratio = kTextContrast) {
  if (Contrast(ink, background) >= ratio) {
    return ink;
  }
  // 只向黑或白移动到刚好可读，保留状态和波形的色相差异。
  const QColor target = ContrastingInk(background);
  double low = 0;
  double high = 1;
  for (int i = 0; i < 12; ++i) {
    const double middle = (low + high) / 2;
    if (Contrast(Mix(ink, target, middle), background) >= ratio) {
      high = middle;
    } else {
      low = middle;
    }
  }
  const QColor candidate = Mix(ink, target, high);
  return Contrast(candidate, background) >= ratio ? candidate : target;
}

QColor ReadableOn(const QColor& ink, const QColor& fallback,
                  const QColor& first_bg, const QColor& second_bg,
                  double ratio = kTextContrast) {
  if (Contrast(ink, first_bg) >= ratio && Contrast(ink, second_bg) >= ratio) {
    return ink;
  }
  if (Contrast(fallback, first_bg) >= ratio &&
      Contrast(fallback, second_bg) >= ratio) {
    double low = 0;
    double high = 1;
    for (int i = 0; i < 12; ++i) {
      const double middle = (low + high) / 2;
      const QColor probe = Mix(ink, fallback, middle);
      if (Contrast(probe, first_bg) >= ratio &&
          Contrast(probe, second_bg) >= ratio) {
        high = middle;
      } else {
        low = middle;
      }
    }
    const QColor candidate = Mix(ink, fallback, high);
    if (Contrast(candidate, first_bg) >= ratio &&
        Contrast(candidate, second_bg) >= ratio) {
      return candidate;
    }
    return fallback;
  }
  const QColor single = Readable(ink, second_bg, ratio);
  return Contrast(single, first_bg) >= ratio ? single : fallback;
}

QColor TintSurface(const QColor& background, const QColor& ink,
                   double fraction) {
  const auto tint = Mix(background, ink, fraction);
  if (Contrast(ink, tint) >= kTextContrast) {
    return tint;
  }
  const QColor edge =
      Luminance(background) > Luminance(ink) ? Qt::white : Qt::black;
  return Mix(background, edge, fraction);
}

QColor Override(const QColor& color, const QColor& builtin) {
  if (!color.isValid() || color.alpha() != 255) {
    return {};
  }
  // 统一归一化到 8 位 sRGB（#RRGGBB），避免 HSL->RGB 残留 16 位子比特差异。
  const QColor normalized = QColor::fromRgb(color.rgb());
  return normalized != builtin ? normalized : QColor{};
}

struct PaletteHues {
  int background;
  int surface;
  int text;
  int accent;
};

int RotateHue(int hue, int steps) { return (hue + steps + 360) % 360; }

int AccentHue(const QColor& accent, const QColor& background) {
  if (accent.hslHue() >= 0) {
    return accent.hslHue();
  }
  return background.hslHue() >= 0 ? background.hslHue()
                                  : QColor(kDefaultAccent).hslHue();
}

PaletteHues HarmonyHues(int accent, AppearanceHarmony harmony) {
  const auto offset = [accent](int background, int surface, int text) {
    return PaletteHues{RotateHue(accent, background),
                       RotateHue(accent, surface), RotateHue(accent, text),
                       accent};
  };
  switch (harmony) {
    case AppearanceHarmony::Analogous:
      return offset(-30, 30, -30);
    case AppearanceHarmony::Triad:
      return offset(120, 240, 120);
    case AppearanceHarmony::Complementary:
      return offset(180, 180, 180);
    case AppearanceHarmony::SplitComplementary:
      return offset(150, 210, 150);
    case AppearanceHarmony::DoubleSplitComplementary:
      return offset(180, 30, 210);
    case AppearanceHarmony::Square:
      return offset(90, 180, 270);
    case AppearanceHarmony::Compound:
      return offset(180, 160, 30);
    case AppearanceHarmony::Custom:
    case AppearanceHarmony::Monochromatic:
    case AppearanceHarmony::Shades:
      return offset(0, 0, 0);
  }
  return offset(0, 0, 0);
}

AppearanceOverrides PaletteForHues(const PaletteHues& hues, bool dark,
                                   AppearanceHarmony harmony,
                                   QColor accent = {}) {
  if (!accent.isValid()) {
    accent = QColor::fromRgb(
        QColor::fromHsl(hues.accent, dark ? 150 : 145, dark ? 166 : 100).rgb());
  }
  const auto color = [&](int hue, int saturation, int lightness) {
    const int resolved_saturation = harmony == AppearanceHarmony::Shades
                                        ? accent.hslSaturation()
                                        : saturation;
    return QColor::fromRgb(
        QColor::fromHsl(hue, resolved_saturation, lightness).rgb());
  };
  const QColor accent_rgb = QColor::fromRgb(accent.rgb());
  if (dark) {
    return {color(hues.background, 75, 23), color(hues.surface, 70, 39),
            color(hues.text, 57, 233), accent_rgb};
  }
  const int surface_saturation =
      harmony == AppearanceHarmony::Custom ? 62 : 120;
  return {color(hues.background, 84, 235),
          color(hues.surface, surface_saturation, 249),
          color(hues.text, 79, 41), accent_rgb};
}

void WriteColor(QSettings& settings, const QString& key, const QColor& color) {
  if (color.isValid()) {
    settings.setValue(key, color.name(QColor::HexRgb));
  } else {
    settings.remove(key);
  }
}

}  // namespace

enum class AppearanceTheme::Kind {
  Background,
  Surface,
  Text,
  WindowText,
  BannerText,
  BannerMuted,
  PanelText,
  Muted,
  HeaderText,
  Banner,
  Summary,
  SummaryText,
  SummaryMuted,
  Detail,
  DetailText,
  Line,
  ControlLine,
  TabHover,
  Hover,
  Pressed,
  Focus,
  AccentLine,
  AccentText,
  AccentPanelText,
  AccentSummaryText,
  AccentFill,
  AccentOutline,
  AccentHover,
  OnAccent,
  DisabledSurface,
  DisabledLine,
  DisabledText,
  Selection,
  SelectionText,
  AlternateSurface,
  InsetSurface,
  InsetText,
  Subtle,
  SuccessBg,
  SuccessInk,
  WarningBg,
  WarningBorder,
  WarningInk,
  DangerBg,
  DangerBorder,
  DangerInk
};

bool AppearanceOverrides::operator==(const AppearanceOverrides& other) const {
  return background == other.background && surface == other.surface &&
         text == other.text && accent == other.accent;
}

AppearanceTheme::AppearanceTheme(const AppearanceOverrides& overrides)
    : overrides_{Override(overrides.background, QColor(kDefaultBackground)),
                 Override(overrides.surface, QColor(kDefaultSurface)),
                 Override(overrides.text, QColor(kDefaultText)),
                 Override(overrides.accent, QColor(kDefaultAccent))} {}

bool AppearanceTheme::isDefault() const {
  return overrides_ == AppearanceOverrides{};
}

bool AppearanceTheme::isDark() const { return background().lightness() < 128; }

QColor AppearanceTheme::background() const {
  return overrides_.background.isValid() ? overrides_.background
                                         : QColor(kDefaultBackground);
}

QColor AppearanceTheme::surface() const {
  return overrides_.surface.isValid() ? overrides_.surface
                                      : QColor(kDefaultSurface);
}

QColor AppearanceTheme::text() const {
  return overrides_.text.isValid() ? overrides_.text : QColor(kDefaultText);
}

QColor AppearanceTheme::accent() const {
  return overrides_.accent.isValid() ? overrides_.accent
                                     : QColor(kDefaultAccent);
}

QColor AppearanceTheme::bannerBackground() const {
  return overrides_.background.isValid() || overrides_.surface.isValid()
             ? Mix(background(), surface(), 0.72)
             : QColor(kDefaultBanner);
}

QColor AppearanceTheme::summaryBackground() const {
  return overrides_.background.isValid() || overrides_.surface.isValid()
             ? Mix(background(), text(), 0.10)
             : QColor(kDefaultSummary);
}

QColor AppearanceTheme::detailBackground() const {
  return overrides_.surface.isValid() ? TintSurface(surface(), text(), 0.06)
                                      : QColor(kDefaultDetail);
}

QColor AppearanceTheme::plotCanvas() const {
  return overrides_.surface.isValid() ? Mix(surface(), text(), 0.025)
                                      : QColor("#fcfbf7");
}

QColor AppearanceTheme::plotGrid() const {
  return overrides_.surface.isValid() || overrides_.text.isValid()
             ? Mix(plotCanvas(), text(), 0.16)
             : QColor("#e6e4db");
}

QColor AppearanceTheme::panelText(const QColor& default_color) const {
  return overrides_.surface.isValid() || overrides_.text.isValid()
             ? Readable(text(), surface())
             : Readable(default_color, surface());
}

QColor AppearanceTheme::panelText() const {
  return panelText(QColor(kDefaultText));
}

QColor AppearanceTheme::panelMuted(const QColor& default_color) const {
  return overrides_.surface.isValid() || overrides_.text.isValid()
             ? Readable(Mix(text(), surface(), 0.28), surface())
             : Readable(default_color, surface());
}

QColor AppearanceTheme::panelMuted() const {
  return panelMuted(QColor("#66645c"));
}

QColor AppearanceTheme::selectionBackground() const {
  return overrides_.surface.isValid() || overrides_.accent.isValid()
             ? Mix(surface(), accent(), 0.22)
             : QColor(kDefaultSelection);
}

QColor AppearanceTheme::selectionText(const QColor& default_color) const {
  return overrides_.surface.isValid() || overrides_.text.isValid() ||
                 overrides_.accent.isValid()
             ? Readable(text(), selectionBackground())
             : Readable(default_color, selectionBackground());
}

QColor AppearanceTheme::selectionText() const {
  return selectionText(QColor(kDefaultText));
}

QColor AppearanceTheme::semanticInk(const QColor& default_color,
                                    const QColor& bg, double ratio) const {
  return Readable(default_color, bg, ratio);
}

QColor AppearanceTheme::semanticBackground(const QColor& default_color,
                                           const QColor& surf) const {
  return overrides_.surface.isValid() ? Mix(surf, default_color, 0.16)
                                      : default_color;
}

QColor AppearanceTheme::subtleBackground() const {
  return overrides_.surface.isValid() || overrides_.background.isValid() ||
                 overrides_.text.isValid()
             ? TintSurface(surface(), text(), 0.045)
             : QColor(kDefaultSubtle);
}

QColor AppearanceTheme::statusSuccessBg() const {
  return overrides_.surface.isValid()
             ? Mix(surface(), QColor("#4e7a3a"),
                   surface().lightness() < 128 ? 0.22 : 0.14)
             : QColor("#ecf1e6");
}

QColor AppearanceTheme::statusSuccessInk() const {
  return semanticInk(QColor("#3e5632"), statusSuccessBg());
}

QColor AppearanceTheme::statusWarningBg() const {
  return overrides_.surface.isValid()
             ? Mix(surface(), QColor("#d4882a"),
                   surface().lightness() < 128 ? 0.22 : 0.14)
             : QColor("#f7efe2");
}

QColor AppearanceTheme::statusWarningBorder() const {
  return isDefault() ? QColor("#e2ceaf")
                     : Mix(statusWarningBg(), statusWarningInk(), 0.35);
}

QColor AppearanceTheme::statusWarningInk() const {
  return semanticInk(QColor("#86572d"), statusWarningBg());
}

QColor AppearanceTheme::statusDangerBg() const {
  return overrides_.surface.isValid()
             ? Mix(surface(), QColor("#c84b42"),
                   surface().lightness() < 128 ? 0.22 : 0.14)
             : QColor("#f9eae6");
}

QColor AppearanceTheme::statusDangerBorder() const {
  return isDefault() ? QColor("#e3bbb2")
                     : Mix(statusDangerBg(), statusDangerInk(), 0.35);
}

QColor AppearanceTheme::statusDangerInk() const {
  return semanticInk(QColor("#a13a32"), statusDangerBg());
}

QColor AppearanceTheme::roleColor(Kind kind, const QColor& original) const {
  if (isDefault()) {
    return original;
  }
  const bool page_changed =
      overrides_.background.isValid() || overrides_.text.isValid();
  const bool panel_changed =
      overrides_.surface.isValid() || overrides_.text.isValid();
  const bool accent_changed = overrides_.accent.isValid();
  const bool banner_changed =
      overrides_.background.isValid() || overrides_.surface.isValid();
  const auto banner = bannerBackground();
  const auto summary = summaryBackground();
  const auto ink = text();
  const auto panel = surface();
  const auto highlight = accent();
  const auto disabled = Mix(panel, ink, 0.09);
  const auto against = [&ink](const QColor& bg, double tint = 0) {
    return Readable(Mix(ink, bg, tint), bg);
  };

  switch (kind) {
    case Kind::Background:
      return background();
    case Kind::Surface:
      return panel;
    case Kind::Text:
      return ink;
    case Kind::WindowText:
      return page_changed ? ink : original;
    case Kind::BannerText:
      return page_changed || banner_changed ? against(banner) : original;
    case Kind::BannerMuted:
      return page_changed || banner_changed ? against(banner, 0.28) : original;
    case Kind::PanelText:
      return panelText(original);
    case Kind::Muted: {
      if (!page_changed && !panel_changed) {
        return ReadableOn(original, QColor(kDefaultText), background(), panel);
      }
      const auto muted = panelMuted(original);
      return ReadableOn(muted, ink, background(), panel);
    }
    case Kind::HeaderText:
      return panel_changed ? against(TintSurface(panel, ink, 0.035), 0.28)
                           : original;
    case Kind::Banner:
      return banner_changed ? banner : original;
    case Kind::Summary:
      return summary;
    case Kind::SummaryText:
      return page_changed || panel_changed ? against(summary) : original;
    case Kind::SummaryMuted:
      return page_changed || panel_changed ? against(summary, 0.28) : original;
    case Kind::Detail:
      return detailBackground();
    case Kind::DetailText:
      return panel_changed ? against(detailBackground()) : original;
    case Kind::Line:
      return page_changed || panel_changed ? Mix(panel, ink, 0.18) : original;
    case Kind::ControlLine:
      return panel_changed
                 ? Readable(Mix(panel, ink, 0.26), panel, kIndicatorContrast)
                 : original;
    case Kind::TabHover:
      return page_changed || banner_changed ? TintSurface(banner, ink, 0.07)
                                            : original;
    case Kind::Hover:
      return panel_changed ? TintSurface(panel, ink, 0.07) : original;
    case Kind::Pressed:
      return panel_changed ? TintSurface(panel, ink, 0.13) : original;
    case Kind::Focus:
      return panel_changed || accent_changed
                 ? Readable(accent_changed ? highlight : original, panel,
                            kIndicatorContrast)
                 : original;
    case Kind::AccentLine:
      return banner_changed || accent_changed
                 ? Readable(accent_changed ? highlight : original, banner,
                            kIndicatorContrast)
                 : original;
    case Kind::AccentText:
      return banner_changed || accent_changed
                 ? Readable(accent_changed ? highlight : original, banner)
                 : original;
    case Kind::AccentPanelText:
      return panel_changed || accent_changed
                 ? Readable(accent_changed ? highlight : original, panel)
                 : original;
    case Kind::AccentSummaryText:
      return page_changed || panel_changed || accent_changed
                 ? Readable(accent_changed ? highlight : original, summary)
                 : original;
    case Kind::AccentFill:
      return accent_changed ? highlight : original;
    case Kind::AccentOutline:
      return Readable(accent_changed ? highlight : original, panel,
                      kIndicatorContrast);
    case Kind::AccentHover:
      return accent_changed
                 ? Mix(highlight,
                       ContrastingInk(highlight) == Qt::white ? Qt::black
                                                              : Qt::white,
                       0.14)
                 : original;
    case Kind::OnAccent:
      return accent_changed ? ContrastingInk(highlight) : original;
    case Kind::DisabledSurface:
      return panel_changed ? disabled : original;
    case Kind::DisabledLine:
      return panel_changed ? Mix(panel, ink, 0.23) : original;
    case Kind::DisabledText:
      return panel_changed ? against(disabled, 0.37) : original;
    case Kind::Selection:
      return overrides_.surface.isValid() || accent_changed
                 ? selectionBackground()
                 : original;
    case Kind::SelectionText:
      return selectionText(original);
    case Kind::AlternateSurface:
      return panel_changed ? TintSurface(panel, ink, 0.035) : original;
    case Kind::InsetSurface:
      return panel_changed ? TintSurface(panel, ink, 0.055) : original;
    case Kind::InsetText:
      return panel_changed ? against(TintSurface(panel, ink, 0.055)) : original;
    case Kind::Subtle:
      return subtleBackground();
    case Kind::SuccessBg:
      return statusSuccessBg();
    case Kind::SuccessInk:
      return statusSuccessInk();
    case Kind::WarningBg:
      return statusWarningBg();
    case Kind::WarningBorder:
      return statusWarningBorder();
    case Kind::WarningInk:
      return statusWarningInk();
    case Kind::DangerBg:
      return statusDangerBg();
    case Kind::DangerBorder:
      return statusDangerBorder();
    case Kind::DangerInk:
      return statusDangerInk();
  }
  return original;
}

QColor AppearanceTheme::headerSurface() const {
  return roleColor(Kind::AlternateSurface, QColor("#f5f3ec"));
}

QColor AppearanceTheme::insetSurface() const {
  return roleColor(Kind::InsetSurface, QColor(kDefaultSubtle));
}

QColor AppearanceTheme::alternateSurface() const {
  return roleColor(Kind::AlternateSurface, QColor("#f8f6f0"));
}

QColor AppearanceTheme::disabledSurface() const {
  return roleColor(Kind::DisabledSurface, QColor("#efede6"));
}

QColor AppearanceTheme::frameBorderColor() const {
  return roleColor(Kind::Line, QColor(kDefaultBannerLine));
}

QColor AppearanceTheme::bannerLine() const {
  return roleColor(Kind::Line, QColor(kDefaultBannerLine));
}

QColor AppearanceTheme::panelLine() const {
  return roleColor(Kind::Line, QColor("#e2e0d6"));
}

QColor AppearanceTheme::rowLine() const {
  return roleColor(Kind::Line, QColor("#eceae1"));
}

QColor AppearanceTheme::divider() const {
  return roleColor(Kind::Line, QColor("#eceae1"));
}

QColor AppearanceTheme::controlLine() const {
  return roleColor(Kind::ControlLine, QColor("#c9c6b9"));
}

QColor AppearanceTheme::controlHoverLine() const {
  return roleColor(Kind::AccentOutline, QColor("#d97757"));
}

QColor AppearanceTheme::focusColor() const {
  return roleColor(Kind::Focus, QColor("#d97757"));
}

QColor AppearanceTheme::disabledLine() const {
  return roleColor(Kind::DisabledLine, QColor("#dedbd1"));
}

QColor AppearanceTheme::waveSourceLine() const {
  return roleColor(Kind::ControlLine, QColor("#c9c6b9"));
}

QColor AppearanceTheme::titleText() const {
  return roleColor(Kind::WindowText, QColor(kDefaultText));
}

QColor AppearanceTheme::headingText() const {
  return roleColor(Kind::PanelText, QColor(kDefaultText));
}

QColor AppearanceTheme::brandText() const {
  return roleColor(Kind::BannerText, QColor(kDefaultText));
}

QColor AppearanceTheme::bannerMuted() const {
  return roleColor(Kind::BannerMuted, QColor("#66645c"));
}

QColor AppearanceTheme::activeTabText() const {
  return roleColor(Kind::AccentText, QColor("#8a4128"));
}

QColor AppearanceTheme::controlText() const {
  return roleColor(Kind::PanelText, QColor(kDefaultText));
}

QColor AppearanceTheme::mutedText() const {
  return roleColor(Kind::Muted, QColor("#66645c"));
}

QColor AppearanceTheme::disabledText() const {
  return roleColor(Kind::DisabledText, QColor("#68665f"));
}

QColor AppearanceTheme::summaryText() const {
  return roleColor(Kind::SummaryText, QColor(kDefaultText));
}

QColor AppearanceTheme::summaryCount() const {
  return roleColor(Kind::AccentSummaryText, QColor("#8a4128"));
}

QColor AppearanceTheme::summaryMuted() const {
  return roleColor(Kind::SummaryMuted, QColor("#66645c"));
}

QColor AppearanceTheme::detailText() const {
  return roleColor(Kind::AccentPanelText, QColor("#8a4128"));
}

QColor AppearanceTheme::fieldText() const {
  return roleColor(Kind::PanelText, QColor(kDefaultText));
}

QColor AppearanceTheme::protocolText() const {
  return roleColor(Kind::InsetText, QColor(kDefaultText));
}

QColor AppearanceTheme::waveSourceText() const {
  return roleColor(Kind::PanelText, QColor("#4d4c46"));
}

QColor AppearanceTheme::tableSelectionText() const {
  return roleColor(Kind::SelectionText, QColor(kDefaultText));
}

QColor AppearanceTheme::onPrimary() const {
  return roleColor(Kind::OnAccent, QColor(Qt::white));
}

QColor AppearanceTheme::primary() const {
  return roleColor(Kind::AccentFill, QColor(kDefaultPrimary));
}

QColor AppearanceTheme::primaryHover() const {
  return roleColor(Kind::AccentHover, QColor("#a34627"));
}

QColor AppearanceTheme::primaryOutline() const {
  return roleColor(Kind::AccentOutline, QColor("#9c4325"));
}

QColor AppearanceTheme::accentLine() const {
  return roleColor(Kind::AccentLine, QColor(kDefaultAccent));
}

QColor AppearanceTheme::accentPanelText() const {
  return roleColor(Kind::AccentPanelText, QColor("#8a4128"));
}

QColor AppearanceTheme::tabHover() const {
  return roleColor(Kind::TabHover, QColor("#f0eee6"));
}

QColor AppearanceTheme::controlHover() const {
  return roleColor(Kind::Hover, QColor("#f0eee6"));
}

QColor AppearanceTheme::controlPressed() const {
  return roleColor(Kind::Pressed, QColor("#e8e6dc"));
}

QColor AppearanceTheme::tableSelection() const {
  return roleColor(Kind::Selection, QColor(kDefaultSelection));
}

QColor AppearanceTheme::plotChannelColor(int color_index) {
  const auto index = color_index < 0 ? 0
                                     : static_cast<size_t>(color_index) %
                                           kChannelHexColors.size();
  return QColor(kChannelHexColors[index]);
}

double AppearanceTheme::contrastRatio(const QColor& first,
                                      const QColor& second) {
  return Contrast(first, second);
}

QString AppearanceTheme::contrastError() const {
  if (Contrast(text(), background()) < kTextContrast) {
    return u"文字与窗口背景的对比度不足，请调整其中一项。"_s;
  }
  if (Contrast(text(), surface()) < kTextContrast) {
    return u"文字与面板背景的对比度不足，请调整其中一项。"_s;
  }
  return {};
}

AppearanceOverrides makeHarmonyPalette(const AppearanceTheme& draft,
                                       AppearanceHarmony harmony) {
  if (harmony == AppearanceHarmony::Custom) {
    return draft.overrides();
  }
  const auto accent = draft.accent();
  const auto background = draft.background();
  const auto hues = HarmonyHues(AccentHue(accent, background), harmony);
  return PaletteForHues(hues, background.lightness() < 128, harmony,
                        accent.hslHue() >= 0 ? accent : QColor{});
}

AppearanceOverrides randomAppearancePalette(const AppearanceTheme& draft,
                                            AppearanceHarmony harmony) {
  const auto background = draft.background();
  auto* random = QRandomGenerator::global();
  const int rotation = random->bounded(24, 337);
  if (harmony == AppearanceHarmony::Custom) {
    const int hue = RotateHue(qMax(0, background.hslHue()), rotation);
    constexpr std::array accent_offsets{0, 35, 180, 325};
    const int accent =
        RotateHue(hue, accent_offsets[random->bounded(
                           static_cast<int>(accent_offsets.size()))]);
    return PaletteForHues({hue, hue, hue, accent}, background.lightness() < 128,
                          harmony);
  }
  const int hue = RotateHue(AccentHue(draft.accent(), background), rotation);
  return PaletteForHues(HarmonyHues(hue, harmony), background.lightness() < 128,
                        harmony);
}

QColor parseAppearanceColor(QStringView value) {
  static const QRegularExpression hex(u"\\A#[0-9A-Fa-f]{6}\\z"_s);
  value = value.trimmed();
  return hex.matchView(value).hasMatch() ? QColor::fromString(value) : QColor{};
}

AppearanceOverrides loadAppearance(QSettings& settings) {
  const auto read = [&settings](const QString& key) {
    return parseAppearanceColor(settings.value(key).toString());
  };
  const AppearanceTheme theme(
      {read(u"appearance/background"_s), read(u"appearance/surface"_s),
       read(u"appearance/text"_s), read(u"appearance/accent"_s)});
  return theme.contrastError().isEmpty() ? theme.overrides()
                                         : AppearanceOverrides{};
}

bool saveAppearance(QSettings& settings, const AppearanceOverrides& overrides) {
  const AppearanceTheme theme(overrides);
  if (!theme.contrastError().isEmpty()) {
    return false;
  }
  const auto& values = theme.overrides();
  WriteColor(settings, u"appearance/background"_s, values.background);
  WriteColor(settings, u"appearance/surface"_s, values.surface);
  WriteColor(settings, u"appearance/text"_s, values.text);
  WriteColor(settings, u"appearance/accent"_s, values.accent);
  settings.sync();
  return settings.status() == QSettings::NoError;
}
