/** @file appearance_test.cpp
 *  @brief 验证工作台配色设置、配色方案与 AppearanceEditorModel / QML
 * 外观页交互。
 */

#include "appearance/appearance.hpp"

#include <QColor>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSettings>
#include <QStringList>
#include <QTemporaryDir>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "appearance/appearance_model.hpp"
#include "appearance/color_wheel_item.hpp"

using namespace Qt::StringLiterals;

namespace {

void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

void SendMouseToItem(QQuickView& view, QQuickItem* item, QEvent::Type type,
                     const QPointF& local_pos, Qt::MouseButton button,
                     Qt::MouseButtons buttons) {
  const QPointF scene_pos = item->mapToScene(local_pos);
  QMouseEvent event(type, scene_pos, view.mapToGlobal(scene_pos), button,
                    buttons, Qt::NoModifier);
  QGuiApplication::sendEvent(&view, &event);
  QCoreApplication::processEvents();
}

void SendKeyToView(QQuickView& view, Qt::Key key,
                   Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
  QKeyEvent event(QEvent::KeyPress, key, modifiers);
  QGuiApplication::sendEvent(&view, &event);
  QCoreApplication::processEvents();
}

void CheckSettings() {
  QTemporaryDir directory;
  Require(directory.isValid(), "create isolated settings directory");
  const auto path = directory.filePath(u"appearance.ini"_s);
  QSettings settings(path, QSettings::IniFormat);
  Require(loadAppearance(settings) == AppearanceOverrides{},
          "start with built-in colors");
  settings.setValue(u"other/value"_s, 42);

  AppearanceOverrides chosen;
  chosen.accent = QColor("#2863cc");
  Require(saveAppearance(settings, chosen) && QFileInfo::exists(path),
          "write valid overrides to disk");
  QSettings reloaded(path, QSettings::IniFormat);
  Require(loadAppearance(reloaded) == chosen,
          "read saved overrides from a new settings instance");
  Require(reloaded.allKeys().size() == 2 &&
              reloaded.contains(u"appearance/accent"_s) &&
              reloaded.contains(u"other/value"_s),
          "store only changed colors");

  AppearanceOverrides bad_combination = chosen;
  bad_combination.background = AppearanceTheme{}.text();
  Require(!saveAppearance(reloaded, bad_combination) &&
              loadAppearance(reloaded) == chosen,
          "reject unreadable save without replacing stored colors");

  reloaded.setValue(u"appearance/background"_s, u"#11223344"_s);
  Require(loadAppearance(reloaded) == chosen, "ignore malformed stored color");
  reloaded.setValue(u"appearance/background"_s,
                    bad_combination.background.name());
  Require(loadAppearance(reloaded) == AppearanceOverrides{},
          "restore readable defaults for conflicting stored colors");

  Require(saveAppearance(reloaded, {}), "save restored defaults");
  Require(!reloaded.contains(u"appearance/accent"_s) &&
              !reloaded.contains(u"appearance/background"_s) &&
              reloaded.value(u"other/value"_s).toInt() == 42,
          "clear only appearance overrides");
}

void CheckHarmonies() {
  struct Rule {
    AppearanceHarmony harmony;
    std::array<int, 3> offsets;
  };
  constexpr Rule rules[] = {
      {AppearanceHarmony::Analogous, {-30, 30, -30}},
      {AppearanceHarmony::Monochromatic, {0, 0, 0}},
      {AppearanceHarmony::Triad, {120, 240, 120}},
      {AppearanceHarmony::Complementary, {180, 180, 180}},
      {AppearanceHarmony::SplitComplementary, {150, 210, 150}},
      {AppearanceHarmony::DoubleSplitComplementary, {180, 30, 210}},
      {AppearanceHarmony::Square, {90, 180, 270}},
      {AppearanceHarmony::Compound, {180, 160, 30}},
      {AppearanceHarmony::Shades, {0, 0, 0}},
  };
  const AppearanceTheme dark({QColor("#141a22"), QColor("#202936"),
                              QColor("#eceff4"), QColor("#8ab8ef")});
  for (const auto& seed : {AppearanceTheme{}, dark}) {
    Require(
        makeHarmonyPalette(seed, AppearanceHarmony::Custom) == seed.overrides(),
        "custom keeps the current palette");
    for (const auto& rule : rules) {
      const AppearanceTheme themed(makeHarmonyPalette(seed, rule.harmony));
      Require(themed.contrastError().isEmpty() &&
                  themed.accent() == seed.accent() &&
                  (themed.background().lightness() < 128) ==
                      (seed.background().lightness() < 128),
              "each harmony keeps the accent and produces a readable palette "
              "in the current mode");
      const std::array roles{themed.background(), themed.surface(),
                             themed.text()};
      for (std::size_t i = 0; i < roles.size(); ++i) {
        const int hue = roles[i].hslHue();
        const int delta = hue - seed.accent().hslHue() - rule.offsets[i];
        Require(hue >= 0 && std::abs(std::remainder(delta, 360.0)) <= 12.0,
                "each generated role follows the selected hue relation within "
                "RGB rounding");
      }
      if (rule.harmony == AppearanceHarmony::Shades) {
        Require(std::all_of(roles.cbegin(), roles.cend(),
                            [&seed](const QColor& role) {
                              return std::abs(role.hslSaturationF() -
                                              seed.accent().hslSaturationF()) <=
                                     0.08;
                            }),
                "shades share the accent saturation within RGB rounding");
      }
    }
  }
  for (int hue = 0; hue < 360; ++hue) {
    const AppearanceTheme seed({{}, {}, {}, QColor::fromHsl(hue, 145, 100)});
    const auto palette = makeHarmonyPalette(seed, AppearanceHarmony::Analogous);
    const auto displayed = parseAppearanceColor(palette.surface.name());
    const int delta = displayed.hslHue() - seed.accent().hslHue() - 30;
    Require(displayed.hslHue() >= 0 &&
                std::abs(std::remainder(delta, 360.0)) <= 12.0,
            "light preset panel retains its hue relation after writing it as "
            "HEX");
  }
}

void CheckSemanticContrast() {
  const AppearanceTheme defaults;
  const AppearanceTheme dark({QColor("#141a22"), QColor("#202936"),
                              QColor("#eceff4"), QColor("#8ab8ef")});
  const AppearanceTheme gray_split({QColor("#888888"), QColor("#9e9e9e"),
                                    QColor("#141413"), QColor("#d97757")});
  const AppearanceTheme gray_flat({QColor("#888888"), QColor("#888888"),
                                   QColor("#141413"), QColor("#2863cc")});
  const AppearanceTheme custom_light({QColor("#eef2e4"), QColor("#f6fcfc"),
                                      QColor("#141413"), QColor("#bc808a")});

  for (const auto& theme :
       {defaults, dark, gray_split, gray_flat, custom_light}) {
    Require(theme.contrastError().isEmpty(),
            "test theme itself meets base contrast");
    Require(AppearanceTheme::contrastRatio(theme.statusSuccessInk(),
                                           theme.statusSuccessBg()) >= 4.5,
            "success badge keeps >= 4.5 contrast");
    Require(AppearanceTheme::contrastRatio(theme.statusWarningInk(),
                                           theme.statusWarningBg()) >= 4.5,
            "warning badge keeps >= 4.5 contrast");
    Require(AppearanceTheme::contrastRatio(theme.statusDangerInk(),
                                           theme.statusDangerBg()) >= 4.5,
            "danger badge keeps >= 4.5 contrast");
    Require(AppearanceTheme::contrastRatio(theme.panelMuted(QColor("#66645c")),
                                           theme.surface()) >= 4.5,
            "muted ink meets >= 4.5 contrast on surface");
    Require(AppearanceTheme::contrastRatio(theme.panelText(theme.text()),
                                           theme.subtleBackground()) >= 4.5,
            "body text keeps >= 4.5 contrast on subtle surface");
    Require(AppearanceTheme::contrastRatio(theme.mutedText(),
                                           theme.background()) >= 4.5 &&
                AppearanceTheme::contrastRatio(theme.mutedText(),
                                               theme.surface()) >= 4.5,
            "muted text stays >= 4.5 on both background and surface");
    Require(AppearanceTheme::contrastRatio(theme.onPrimary(),
                                           theme.primary()) >= 4.5,
            "primary button ink keeps >= 4.5 contrast");
    Require(AppearanceTheme::contrastRatio(theme.activeTabText(),
                                           theme.bannerBackground()) >= 4.5,
            "active tab text keeps >= 4.5 contrast on banner");
  }
  const QColor warn_bg = custom_light.statusWarningBg();
  const QColor surf = custom_light.surface();
  const int warn_delta = std::max({std::abs(warn_bg.red() - surf.red()),
                                   std::abs(warn_bg.green() - surf.green()),
                                   std::abs(warn_bg.blue() - surf.blue())});
  Require(warn_delta >= 15,
          "custom light theme warning background stays visibly distinct from "
          "surface");
}

void CheckEditorModel() {
  AppearanceOverrides saved;
  saved.accent = QColor("#2863cc");
  int writes = 0;
  AppearanceOverrides committed;
  AppearanceEditorModel model(saved, [&](const AppearanceOverrides& values) {
    ++writes;
    if (writes == 1) {
      return false;
    }
    committed = values;
    return true;
  });

  Require(!model.canApply() && !model.canUndo(),
          "no actions before a draft change");
  Require(model.harmonyMode() == 0 && model.harmonyLabels().size() == 10,
          "show all harmony presets with Custom selected initially");

  const auto read_draft = [&] {
    const AppearanceTheme t(model.draft());
    return std::array{t.background(), t.surface(), t.text(), t.accent()};
  };
  const auto saved_colors = read_draft();

  const int complementary = static_cast<int>(AppearanceHarmony::Complementary);
  const auto follows_complementary = [](const std::array<QColor, 4>& colors) {
    for (int i = 0; i < 3; ++i) {
      const int delta = colors[i].hslHue() - colors[3].hslHue();
      if (std::abs(std::abs(std::remainder(delta, 360.0)) - 180.0) > 12.0) {
        return false;
      }
    }
    return true;
  };
  model.setLinkHues(true);
  model.setHarmonyMode(complementary);
  const auto styled = read_draft();
  Require(styled[0] != saved_colors[0] && styled[3] == saved_colors[3] &&
              model.canApply() && model.canUndo() && writes == 0 &&
              model.previewTheme()->background() == styled[0],
          "choosing a harmony previews draft without writing");

  model.randomize();
  const auto randomized = read_draft();
  Require(model.harmonyMode() == complementary &&
              follows_complementary(randomized) && model.canApply() &&
              writes == 0,
          "randomizing preserves selected harmony");

  model.setRoleHex(3, u"#3B7750"_s);
  Require(model.harmonyMode() == 0 && read_draft()[3] == QColor("#3b7750") &&
              read_draft()[0] == randomized[0] && model.linkHues() &&
              writes == 0,
          "editing a generated color switches to Custom without changing other "
          "roles");

  model.setHarmonyMode(complementary);
  model.undo();
  Require(model.harmonyMode() == 0 && read_draft() == saved_colors &&
              !model.canApply() && writes == 0,
          "undo returns to saved palette");

  model.resetDefault();
  Require(model.roleHexes()[3] == u"#D97757"_s && model.canApply() &&
              model.canUndo() && writes == 0,
          "reset stages defaults without writing");
  model.undo();
  Require(model.roleHexes()[3] == u"#2863CC"_s && !model.canApply(),
          "undo restores baseline");

  model.setRoleHex(3, u"#bad"_s);
  Require(!model.feedback().isEmpty() &&
              model.feedback().contains(u"#RRGGBB"_s) && !model.canApply() &&
              model.canUndo(),
          "invalid hex disables apply with full feedback");

  model.setRoleHex(3, u"#3B7750"_s);
  model.setRoleHex(0, u"#141413"_s);
  Require(!model.canApply(), "unreadable pair cannot be applied");
  model.setRoleHex(0, u"#FAF9F5"_s);
  Require(model.canApply(), "corrected draft can be applied");

  Require(!model.apply() && !model.feedback().isEmpty() && model.canUndo(),
          "failed save keeps draft open with feedback");
  Require(model.apply() && writes == 2 &&
              committed.accent == QColor("#3b7750") &&
              !committed.background.isValid() && model.feedback().isEmpty() &&
              !model.canApply() && !model.canUndo(),
          "successful apply commits override cleanly");
}

void CheckWheelAndResponsiveQml() {
  ThemeManager global_theme;
  ThemeManager::setGlobalInstance(&global_theme);

  const AppearanceOverrides saved{QColor("#102040"), QColor("#173b29"),
                                  QColor("#ffe1a5"), QColor("#2863cc")};
  int writes = 0;
  AppearanceEditorModel model(saved, [&](const AppearanceOverrides&) {
    ++writes;
    return true;
  });

  QQuickView view;
  view.setResizeMode(QQuickView::SizeRootObjectToView);
  view.setInitialProperties({{u"model"_s, QVariant::fromValue(&model)}});
  view.loadFromModule(u"PhaseChord"_s, u"AppearancePage"_s);
  Require(view.status() == QQuickView::Ready, "AppearancePage QML load failed");
  view.resize(1280, 720);
  view.show();
  QCoreApplication::processEvents();

  auto* root = view.rootObject();
  auto* wheel = root->findChild<ColorWheelItem*>(u"appearanceWheel"_s);
  auto* editor = root->findChild<QQuickItem*>(u"appearanceEditor"_s);
  auto* preview = root->findChild<QQuickItem*>(u"appearancePreviewRoot"_s);
  auto* preview_primary =
      root->findChild<QQuickItem*>(u"appearancePreviewPrimary"_s);
  Require(wheel && editor && preview && preview_primary,
          "AppearancePage QML items missing");

  // 宽屏下预览与编辑器并排排列
  Require(preview->mapToScene({0, 0}).x() > editor->mapToScene({0, 0}).x(),
          "wide appearance page must arrange preview beside editor");

  // 在色轮上按住拖动（独立色相），只更新选中角色
  const auto colors_of = [&] {
    std::array<QColor, 4> c;
    const auto list = model.roleColors();
    for (int i = 0; i < 4; ++i) {
      c[i] = list[i].value<QColor>();
    }
    return c;
  };
  model.selectRole(3);
  const auto initial = colors_of();
  const QPointF press(wheel->width() * 0.75, wheel->height() * 0.34);
  const QPointF drag(wheel->width() * 0.71, wheel->height() * 0.66);
  SendMouseToItem(view, wheel, QEvent::MouseButtonPress, press, Qt::LeftButton,
                  Qt::LeftButton);
  const auto pressed = colors_of();
  SendMouseToItem(view, wheel, QEvent::MouseMove, drag, Qt::NoButton,
                  Qt::LeftButton);
  SendMouseToItem(view, wheel, QEvent::MouseButtonRelease, drag, Qt::LeftButton,
                  Qt::NoButton);
  const auto adjusted = colors_of();
  Require(
      pressed[3] != initial[3] && adjusted[3] != pressed[3] &&
          adjusted[3].isValid() &&
          std::equal(initial.cbegin(), initial.cend() - 1, adjusted.cbegin()) &&
          model.previewTheme()->accent() == adjusted[3],
      "independent drag updates only selected role and preview");

  // 切换槽位与调整明度
  model.selectRole(0);
  Require(model.activeValue() == adjusted[0].value(),
          "switching roles loads selected brightness");
  model.setActiveValue(model.activeValue() + 23);
  const auto brighter = colors_of();
  Require(brighter[0] != adjusted[0] &&
              std::equal(brighter.cbegin() + 1, brighter.cend(),
                         adjusted.cbegin() + 1),
          "brightness edits apply only to selected role");

  // 联动色相 + Shift+Right 键盘旋转所有角色
  model.setLinkHues(true);
  wheel->forceActiveFocus(Qt::TabFocusReason);
  QCoreApplication::processEvents();
  SendKeyToView(view, Qt::Key_Right, Qt::ShiftModifier);
  const auto rotated = colors_of();
  const auto hue_delta = [](const QColor& before, const QColor& after) {
    return std::remainder((after.hsvHueF() - before.hsvHueF()) * 360.0, 360.0);
  };
  const double rotation = hue_delta(brighter[0], rotated[0]);
  Require(std::abs(rotation) >= 10.0, "keyboard adjusts linked hues");
  for (std::size_t i = 0; i < rotated.size(); ++i) {
    Require(
        rotated[i] != brighter[i] &&
            std::abs(hue_delta(brighter[i], rotated[i]) - rotation) < 3.0 &&
            std::abs(rotated[i].saturation() - brighter[i].saturation()) <= 5 &&
            std::abs(rotated[i].value() - brighter[i].value()) <= 1,
        "linked rotation preserves S and V within rounding");
  }

  // 7 阶明暗条：按角色独立记忆，中间锚点恢复
  model.selectTone(0);
  const auto lighter = colors_of();
  Require(lighter[0].value() > rotated[0].value() &&
              std::equal(lighter.cbegin() + 1, lighter.cend(),
                         rotated.cbegin() + 1),
          "selecting lighter tone edits only active role with linkage on");
  model.selectTone(6);
  const auto darker = colors_of();
  Require(
      darker[0].value() < rotated[0].value() &&
          std::equal(darker.cbegin() + 1, darker.cend(), rotated.cbegin() + 1),
      "darker tone preserves other roles");
  model.selectRole(3);
  Require(model.selectedTone() == 3,
          "different role keeps its own tone selection");
  model.selectRole(0);
  Require(model.selectedTone() == 6 && colors_of() == darker,
          "switching back restores role's tone");
  model.selectTone(3);
  Require(colors_of() == rotated,
          "middle tone restores anchor after switching roles");

  // 窄屏堆叠后回弹宽屏，保持未保存预览草稿
  model.setRoleHex(3, u"#3B7750"_s);
  QCoreApplication::processEvents();
  view.resize(640, 480);
  QCoreApplication::processEvents();
  Require(preview->mapToScene({0, 0}).y() >=
              editor->mapToScene({0, editor->height()}).y(),
          "narrow appearance page must stack preview below editor");
  Require(model.previewTheme()->accent() == QColor("#3b7750") && writes == 0,
          "responsive resize must retain unsaved draft");

  view.resize(1280, 720);
  QCoreApplication::processEvents();
  Require(preview->mapToScene({0, 0}).x() > editor->mapToScene({0, 0}).x() &&
              model.previewTheme()->accent() == QColor("#3b7750"),
          "round-trip resize must restore side-by-side layout");

  // Esc 键撤销所有未应用修改
  root->forceActiveFocus();
  SendKeyToView(view, Qt::Key_Escape);
  Require(colors_of() == initial && writes == 0,
          "Escape reverts palette draft without writing");

  ThemeManager::setGlobalInstance(nullptr);
}

void CheckMultiEngineThemeLifecycle() {
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  const auto load_button_bg = [](QQmlEngine& engine) -> QObject* {
    QQmlComponent component(&engine);
    component.setData(
        "import QtQuick\nimport PhaseChord\n"
        "Item { property color bg: PcTheme.background; "
        "PcButton { text: \"ok\" } }\n",
        QUrl());
    Require(component.isReady(), qPrintable(component.errorString()));
    auto* obj = component.create();
    Require(obj != nullptr, "failed to create PcTheme QML probe");
    return obj;
  };
  {
    QQmlEngine engine1;
    std::unique_ptr<QObject> probe1(load_button_bg(engine1));
    const QColor initial_bg = probe1->property("bg").value<QColor>();
    {
      QQmlEngine engine2;
      std::unique_ptr<QObject> probe2(load_button_bg(engine2));
      const AppearanceOverrides dark{QColor("#181a1f"), QColor("#22252b"),
                                     QColor("#e8ecf2"), QColor("#4d9eff")};
      theme.setTheme(AppearanceTheme(dark));
      Require(probe1->property("bg").value<QColor>() == QColor("#181a1f") &&
                  probe2->property("bg").value<QColor>() == QColor("#181a1f"),
              "both overlapping QML engines must follow PcTheme updates");
      probe2.reset();
    }
    // 销毁 engine2 后，CppOwnership 保证 ThemeManager 仍存活并可继续响应更新。
    const AppearanceOverrides light{QColor("#f5f4ef"), QColor("#ffffff"),
                                    QColor("#222222"), QColor("#2b6cb0")};
    theme.setTheme(AppearanceTheme(light));
    Require(probe1->property("bg").value<QColor>() == QColor("#f5f4ef") &&
                probe1->property("bg").value<QColor>() != initial_bg,
            "surviving engine must keep reacting after sibling engine exits");
    probe1.reset();
  }
  ThemeManager::setGlobalInstance(nullptr);
  Require(ThemeManager::globalInstance() != nullptr &&
              ThemeManager::globalInstance() != &theme,
          "clearing global ThemeManager must fall back cleanly");
}

}  // namespace

int main(int argc, char** argv) {
  if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
  }
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }
  CheckSettings();
  CheckHarmonies();
  CheckSemanticContrast();
  CheckEditorModel();
  CheckWheelAndResponsiveQml();
  CheckMultiEngineThemeLifecycle();
  return 0;
}
