/** @file native_file_dialog_test.cpp
 *  @brief 验证 NativeFileDialog 的过滤器解析、默认值与属性通知信号。
 */

#include "shell/native_file_dialog.hpp"

#include <QCoreApplication>
#include <cstdio>
#include <cstdlib>

namespace {

void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}

void TestFilterParsing() {
  const auto parsed = native_file_dialog::ParseWinFileFilters({
      QStringLiteral("波形 CSV (*.csv)"),
      QStringLiteral("音频文件 (*.wav *.m4a *.mp3 *.flac *.ogg)"),
      QStringLiteral("所有文件 (*)"),
      QStringLiteral("无括号过滤项"),
  });
  Require(parsed.size() == 4, "parsed filter count matches input");
  Require(parsed[0].label == QStringLiteral("波形 CSV (*.csv)") &&
              parsed[0].pattern == QStringLiteral("*.csv"),
          "single extension filter");
  Require(parsed[1].pattern == QStringLiteral("*.wav;*.m4a;*.mp3;*.flac;*.ogg"),
          "multiple extension filter joined with semicolons");
  Require(parsed[2].pattern == QStringLiteral("*.*"),
          "star wildcard normalized to *.*");
  Require(parsed[3].label == QStringLiteral("无括号过滤项") &&
              parsed[3].pattern == QStringLiteral("*.*"),
          "missing parentheses falls back to *.*");
}

void TestDialogProperties() {
  NativeFileDialog dialog;
  Require(dialog.mode() == NativeFileDialog::OpenFile, "default mode");
  Require(dialog.title().isEmpty(), "default title is empty");
  Require(dialog.nameFilters().isEmpty(), "default filters are empty");
  Require(dialog.defaultSuffix().isEmpty(), "default suffix is empty");
  Require(!dialog.visible(), "default visible is false");
  Require(dialog.selectedFile().isEmpty() && dialog.selectedFolder().isEmpty(),
          "default selected urls are empty");

  int title_signals = 0;
  int mode_signals = 0;
  int filter_signals = 0;
  int suffix_signals = 0;
  QObject::connect(&dialog, &NativeFileDialog::titleChanged,
                   [&title_signals]() { ++title_signals; });
  QObject::connect(&dialog, &NativeFileDialog::modeChanged,
                   [&mode_signals]() { ++mode_signals; });
  QObject::connect(&dialog, &NativeFileDialog::nameFiltersChanged,
                   [&filter_signals]() { ++filter_signals; });
  QObject::connect(&dialog, &NativeFileDialog::defaultSuffixChanged,
                   [&suffix_signals]() { ++suffix_signals; });

  dialog.setTitle(QStringLiteral("打开文件"));
  dialog.setTitle(QStringLiteral("打开文件"));
  dialog.setMode(NativeFileDialog::SaveFile);
  dialog.setMode(NativeFileDialog::SaveFile);
  dialog.setNameFilters({QStringLiteral("JSON (*.json)")});
  dialog.setNameFilters({QStringLiteral("JSON (*.json)")});
  dialog.setDefaultSuffix(QStringLiteral("json"));
  dialog.setDefaultSuffix(QStringLiteral("json"));

  Require(title_signals == 1, "titleChanged emitted once");
  Require(mode_signals == 1, "modeChanged emitted once");
  Require(filter_signals == 1, "nameFiltersChanged emitted once");
  Require(suffix_signals == 1, "defaultSuffixChanged emitted once");
  Require(dialog.mode() == NativeFileDialog::SaveFile, "mode updated");
  Require(dialog.defaultSuffix() == QStringLiteral("json"), "suffix updated");
}

}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  TestFilterParsing();
  TestDialogProperties();
  return 0;
}
