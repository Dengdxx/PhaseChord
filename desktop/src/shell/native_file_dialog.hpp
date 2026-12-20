/** @file native_file_dialog.hpp
 *  @brief 跨平台原生文件与目录选择对话框的轻量 QML 封装。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

namespace native_file_dialog {

/** @brief Windows 公共文件对话框使用的单条过滤项描述。 */
struct WinFilterSpec {
  QString label;
  QString pattern;
};

/** @brief 将 Qt 风格的过滤器列表（如 "波形 CSV (*.csv)"）解析为 Windows
 *  `COMDLG_FILTERSPEC` 所需的标签与分号分隔通配符。 */
QList<WinFilterSpec> ParseWinFileFilters(const QStringList& nameFilters);

}  // namespace native_file_dialog

/** @brief 提供给 QML 的原生文件/目录选择对话框，替代 `QtQuick.Dialogs`
 *  以避免静态链接整套回退对话框与未使用的 Controls 样式。 */
class NativeFileDialog : public QObject {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(QString title READ title WRITE setTitle NOTIFY titleChanged)
  Q_PROPERTY(Mode mode READ mode WRITE setMode NOTIFY modeChanged)
  Q_PROPERTY(QStringList nameFilters READ nameFilters WRITE setNameFilters
                 NOTIFY nameFiltersChanged)
  Q_PROPERTY(QString defaultSuffix READ defaultSuffix WRITE setDefaultSuffix
                 NOTIFY defaultSuffixChanged)
  Q_PROPERTY(QUrl selectedFile READ selectedFile NOTIFY selectedFileChanged)
  Q_PROPERTY(
      QUrl selectedFolder READ selectedFolder NOTIFY selectedFolderChanged)
  Q_PROPERTY(bool visible READ visible NOTIFY visibleChanged)

 public:
  /** @brief 对话框选择模式。 */
  enum Mode { OpenFile, SaveFile, OpenFolder };
  Q_ENUM(Mode)

  explicit NativeFileDialog(QObject* parent = nullptr);

  QString title() const { return title_; }
  void setTitle(const QString& title);

  Mode mode() const { return mode_; }
  void setMode(Mode mode);

  QStringList nameFilters() const { return name_filters_; }
  void setNameFilters(const QStringList& filters);

  QString defaultSuffix() const { return default_suffix_; }
  void setDefaultSuffix(const QString& suffix);

  QUrl selectedFile() const { return selected_file_; }
  QUrl selectedFolder() const { return selected_file_; }
  bool visible() const { return visible_; }

  /** @brief 模态弹出原生文件或目录选择对话框。
   *  调用前提：必须在 GUI 线程调用；若当前已处于打开状态则直接忽略。
   *  失败行为：COM/平台对话框不可用或用户取消时触发 `rejected()`，不修改
   *  `selectedFile`。 */
  Q_INVOKABLE void open();

 signals:
  void titleChanged();
  void modeChanged();
  void nameFiltersChanged();
  void defaultSuffixChanged();
  void selectedFileChanged();
  void selectedFolderChanged();
  void visibleChanged();
  void accepted();
  void rejected();

 private:
  QString title_;
  Mode mode_ = OpenFile;
  QStringList name_filters_;
  QString default_suffix_;
  QUrl selected_file_;
  bool visible_ = false;
};
