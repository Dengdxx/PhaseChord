/** @file native_file_dialog.cpp
 *  @brief 实现 Windows IFileDialog 与 Linux 平台主题的文件/目录选择桥接。
 */

#include "native_file_dialog.hpp"

#include <QGuiApplication>
#include <QRegularExpression>
#include <QWindow>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off
#include <windows.h>
#include <shobjidl.h>
// clang-format on

#include <string>
#include <vector>
#else
#include <private/qguiapplication_p.h>
#include <qpa/qplatformdialoghelper.h>
#include <qpa/qplatformtheme.h>

#include <memory>
#endif

namespace native_file_dialog {

QList<WinFilterSpec> ParseWinFileFilters(const QStringList& nameFilters) {
  QList<WinFilterSpec> result;
  result.reserve(nameFilters.size());
  static const QRegularExpression kWhitespace(QStringLiteral("\\s+"));
  for (const QString& entry : nameFilters) {
    QString pattern = QStringLiteral("*.*");
    const qsizetype open_idx = entry.lastIndexOf(u'(');
    const qsizetype close_idx = entry.lastIndexOf(u')');
    if (open_idx >= 0 && close_idx > open_idx) {
      const QString raw =
          entry.mid(open_idx + 1, close_idx - open_idx - 1).trimmed();
      const QStringList tokens = raw.split(kWhitespace, Qt::SkipEmptyParts);
      if (!tokens.isEmpty()) {
        QStringList normalized;
        normalized.reserve(tokens.size());
        for (const QString& tok : tokens) {
          normalized.append(tok == QLatin1String("*") ? QStringLiteral("*.*")
                                                      : tok);
        }
        pattern = normalized.join(u';');
      }
    }
    result.append({entry, pattern});
  }
  return result;
}

}  // namespace native_file_dialog

namespace {

QWindow* ActiveOwnerWindow() {
  if (QWindow* focus = QGuiApplication::focusWindow()) {
    return focus;
  }
  for (QWindow* window : QGuiApplication::topLevelWindows()) {
    if (window && window->isVisible()) {
      return window;
    }
  }
  return nullptr;
}

}  // namespace

NativeFileDialog::NativeFileDialog(QObject* parent) : QObject(parent) {}

void NativeFileDialog::setTitle(const QString& title) {
  if (title_ == title) return;
  title_ = title;
  emit titleChanged();
}

void NativeFileDialog::setMode(Mode mode) {
  if (mode_ == mode) return;
  mode_ = mode;
  emit modeChanged();
}

void NativeFileDialog::setNameFilters(const QStringList& filters) {
  if (name_filters_ == filters) return;
  name_filters_ = filters;
  emit nameFiltersChanged();
}

void NativeFileDialog::setDefaultSuffix(const QString& suffix) {
  if (default_suffix_ == suffix) return;
  default_suffix_ = suffix;
  emit defaultSuffixChanged();
}

void NativeFileDialog::open() {
  if (visible_) return;
  visible_ = true;
  emit visibleChanged();

  bool ok = false;
  QUrl chosen;

#ifdef Q_OS_WIN
  const HRESULT com_hr = CoInitializeEx(
      nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  const bool need_uninit = SUCCEEDED(com_hr);
  // 若线程已按不同套间模式初始化（RPC_E_CHANGED_MODE），仍可直接使用，但不应配对卸载。
  if (SUCCEEDED(com_hr) || com_hr == RPC_E_CHANGED_MODE) {
    IFileDialog* dialog = nullptr;
    HRESULT create_hr = E_FAIL;
    if (mode_ == SaveFile) {
      IFileSaveDialog* save_dlg = nullptr;
      create_hr =
          CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(&save_dlg));
      dialog = save_dlg;
    } else {
      IFileOpenDialog* open_dlg = nullptr;
      create_hr =
          CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(&open_dlg));
      dialog = open_dlg;
    }

    if (SUCCEEDED(create_hr) && dialog) {
      FILEOPENDIALOGOPTIONS options = 0;
      if (SUCCEEDED(dialog->GetOptions(&options))) {
        options |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR;
        if (mode_ == OpenFolder) {
          options |= FOS_PICKFOLDERS | FOS_PATHMUSTEXIST;
        } else if (mode_ == OpenFile) {
          options |= FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST;
        } else {
          options |= FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST;
        }
        dialog->SetOptions(options);
      }

      if (!title_.isEmpty()) {
        dialog->SetTitle(reinterpret_cast<LPCWSTR>(title_.utf16()));
      }

      std::vector<std::wstring> labels;
      std::vector<std::wstring> patterns;
      std::vector<COMDLG_FILTERSPEC> specs;
      if (mode_ != OpenFolder && !name_filters_.isEmpty()) {
        const auto parsed =
            native_file_dialog::ParseWinFileFilters(name_filters_);
        labels.reserve(static_cast<size_t>(parsed.size()));
        patterns.reserve(static_cast<size_t>(parsed.size()));
        specs.reserve(static_cast<size_t>(parsed.size()));
        for (const auto& item : parsed) {
          labels.push_back(item.label.toStdWString());
          patterns.push_back(item.pattern.toStdWString());
          specs.push_back({labels.back().c_str(), patterns.back().c_str()});
        }
        dialog->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
        dialog->SetFileTypeIndex(1);
      }

      if (mode_ == SaveFile && !default_suffix_.isEmpty()) {
        QString suffix = default_suffix_;
        if (suffix.startsWith(u'.')) {
          suffix.remove(0, 1);
        }
        if (!suffix.isEmpty()) {
          dialog->SetDefaultExtension(
              reinterpret_cast<LPCWSTR>(suffix.utf16()));
        }
      }

      QWindow* owner_window = ActiveOwnerWindow();
      const HWND owner = owner_window
                             ? reinterpret_cast<HWND>(owner_window->winId())
                             : nullptr;
      if (SUCCEEDED(dialog->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
          PWSTR path = nullptr;
          if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) &&
              path) {
            chosen = QUrl::fromLocalFile(QString::fromWCharArray(path));
            ok = true;
            CoTaskMemFree(path);
          }
          item->Release();
        }
      }
      dialog->Release();
    }

    if (need_uninit) {
      CoUninitialize();
    }
  }
#else
  QPlatformTheme* theme = QGuiApplicationPrivate::platformTheme();
  std::unique_ptr<QPlatformDialogHelper> raw_helper(
      theme ? theme->createPlatformDialogHelper(QPlatformTheme::FileDialog)
            : nullptr);
  auto* helper = qobject_cast<QPlatformFileDialogHelper*>(raw_helper.get());
  if (helper) {
    auto options = QFileDialogOptions::create();
    options->setWindowTitle(title_);
    if (mode_ == SaveFile) {
      options->setAcceptMode(QFileDialogOptions::AcceptSave);
      options->setFileMode(QFileDialogOptions::AnyFile);
    } else if (mode_ == OpenFolder) {
      options->setAcceptMode(QFileDialogOptions::AcceptOpen);
      options->setFileMode(QFileDialogOptions::Directory);
      options->setOption(QFileDialogOptions::ShowDirsOnly, true);
    } else {
      options->setAcceptMode(QFileDialogOptions::AcceptOpen);
      options->setFileMode(QFileDialogOptions::ExistingFile);
    }
    if (mode_ != OpenFolder && !name_filters_.isEmpty()) {
      options->setNameFilters(name_filters_);
    }
    if (mode_ == SaveFile && !default_suffix_.isEmpty()) {
      QString suffix = default_suffix_;
      if (suffix.startsWith(u'.')) {
        suffix.remove(0, 1);
      }
      options->setDefaultSuffix(suffix);
    }
    helper->setOptions(options);
    QObject::connect(helper, &QPlatformDialogHelper::accept, helper,
                     [&ok]() { ok = true; });
    QObject::connect(helper, &QPlatformDialogHelper::reject, helper,
                     [&ok]() { ok = false; });
    QWindow* owner_window = ActiveOwnerWindow();
    if (helper->show(Qt::Dialog, Qt::ApplicationModal, owner_window)) {
      helper->exec();
    }
    if (ok) {
      const QList<QUrl> files = helper->selectedFiles();
      if (!files.isEmpty()) {
        chosen = files.first();
      } else {
        ok = false;
      }
    }
  }
#endif

  if (ok && selected_file_ != chosen) {
    selected_file_ = chosen;
    emit selectedFileChanged();
    emit selectedFolderChanged();
  }

  visible_ = false;
  emit visibleChanged();
  if (ok) {
    emit accepted();
  } else {
    emit rejected();
  }
}
