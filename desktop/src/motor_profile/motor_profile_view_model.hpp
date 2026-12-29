/** @file motor_profile_view_model.hpp
 *  @brief 电机手册资料档案页面的 QML 视图模型与表格数据模型。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QAbstractListModel>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVector>
#include <functional>

#include "motor_profile/motor_profile.hpp"

/** @brief 为 QML 参数表提供按列编辑与实时筛选的模型，避免整表重置丢失焦点。 */
class MotorProfileFieldsModel final : public QAbstractListModel {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

 public:
  enum Role {
    NameRole = Qt::UserRole + 1,
    ValueRole,
    UnitRole,
    NotesRole,
    PageRole,
    MatchesFilterRole,
  };

  explicit MotorProfileFieldsModel(QObject* parent = nullptr);

  int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  QVariant data(const QModelIndex& index,
                int role = Qt::DisplayRole) const override;
  QHash<int, QByteArray> roleNames() const override;

  void setCallbacks(std::function<void()> on_edited,
                    std::function<void()> on_count_changed);
  void resetFields(const QVector<motor_profile::MotorProfileField>& fields);
  const QVector<motor_profile::MotorProfileField>& fields() const {
    return fields_;
  }

  void setFilter(const QString& query);
  QString filter() const { return filter_; }
  int visibleCount() const;
  int totalCount() const { return static_cast<int>(fields_.size()); }
  bool matchesRow(int row) const;

  /** 原地更新第 row 行第 col 列（0..4）的原文内容并通知筛选计数更新。 */
  Q_INVOKABLE void setCell(int row, int col, const QString& text);
  /** 在表尾追加空白参数行并返回新行下标。 */
  int appendEmptyRow();
  /** 删除指定参数行。 */
  bool removeFieldRow(int row);

 private:
  QVector<motor_profile::MotorProfileField> fields_;
  QString filter_;
  std::function<void()> on_edited_;
  std::function<void()> on_count_changed_;
};

/** @brief
 * 管理本机电机手册档案库列表、编辑草稿、筛选、导入导出与非阻塞离开确认。 */
class MotorProfileViewModel final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

  Q_PROPERTY(QVariantList profiles READ profiles NOTIFY stateChanged)
  Q_PROPERTY(QString activeProfileId READ activeProfileId NOTIFY stateChanged)
  Q_PROPERTY(MotorProfileFieldsModel* fieldsModel READ fieldsModel CONSTANT)
  Q_PROPERTY(QString filterText READ filterText WRITE setFilterText NOTIFY
                 stateChanged)
  Q_PROPERTY(QString fieldCountText READ fieldCountText NOTIFY stateChanged)
  Q_PROPERTY(int totalFieldCount READ totalFieldCount NOTIFY stateChanged)

  Q_PROPERTY(QString name READ name WRITE setName NOTIFY stateChanged)
  Q_PROPERTY(QString manufacturer READ manufacturer WRITE setManufacturer NOTIFY
                 stateChanged)
  Q_PROPERTY(QString model READ model WRITE setModel NOTIFY stateChanged)
  Q_PROPERTY(
      QString revision READ revision WRITE setRevision NOTIFY stateChanged)
  Q_PROPERTY(QString sourceTitle READ sourceTitle WRITE setSourceTitle NOTIFY
                 stateChanged)
  Q_PROPERTY(QString sourcePath READ sourcePath WRITE setSourcePath NOTIFY
                 stateChanged)
  Q_PROPERTY(QString notes READ notes WRITE setNotes NOTIFY stateChanged)

  Q_PROPERTY(bool editing READ editing NOTIFY stateChanged)
  Q_PROPERTY(QVariantList keyFields READ keyFields NOTIFY stateChanged)
  Q_PROPERTY(bool dirty READ dirty NOTIFY stateChanged)
  Q_PROPERTY(bool canDelete READ canDelete NOTIFY stateChanged)
  Q_PROPERTY(bool canExport READ canExport NOTIFY stateChanged)
  Q_PROPERTY(QString statusText READ statusText NOTIFY stateChanged)
  Q_PROPERTY(bool statusError READ statusError NOTIFY stateChanged)

  Q_PROPERTY(
      QString pendingConfirmKind READ pendingConfirmKind NOTIFY stateChanged)
  Q_PROPERTY(
      QString pendingConfirmTitle READ pendingConfirmTitle NOTIFY stateChanged)
  Q_PROPERTY(QString pendingConfirmMessage READ pendingConfirmMessage NOTIFY
                 stateChanged)

 public:
  /** 使用显式文件路径构造视图模型；仅当该文件首次缺失时写入内置 2804 示例。 */
  explicit MotorProfileViewModel(QString storage_file,
                                 QObject* parent = nullptr);

  QVariantList profiles() const { return profile_list_; }
  QString activeProfileId() const { return draft_.id; }
  MotorProfileFieldsModel* fieldsModel() { return &fields_model_; }
  QString filterText() const { return fields_model_.filter(); }
  void setFilterText(const QString& text);
  QString fieldCountText() const;
  int totalFieldCount() const { return fields_model_.totalCount(); }

  QString name() const { return draft_.name; }
  void setName(const QString& value);
  QString manufacturer() const { return draft_.manufacturer; }
  void setManufacturer(const QString& value);
  QString model() const { return draft_.model; }
  void setModel(const QString& value);
  QString revision() const { return draft_.revision; }
  void setRevision(const QString& value);
  QString sourceTitle() const { return draft_.source_title; }
  void setSourceTitle(const QString& value);
  QString sourcePath() const { return draft_.source_path; }
  void setSourcePath(const QString& value);
  QString notes() const { return draft_.notes; }
  void setNotes(const QString& value);

  /** 档案默认只读，新建或点编辑后才能修改。 */
  bool editing() const { return editing_; }
  /** 手册里常查的几项，按参数原名挑出原文，不换算；手册没给的不列。 */
  QVariantList keyFields() const { return key_fields_; }
  bool dirty() const { return dirty_; }
  bool canDelete() const { return !draft_.id.isEmpty(); }
  bool canExport() const { return !draft_.id.isEmpty(); }
  QString statusText() const { return status_text_; }
  bool statusError() const { return status_error_; }

  QString pendingConfirmKind() const { return pending_confirm_kind_; }
  QString pendingConfirmTitle() const { return pending_confirm_title_; }
  QString pendingConfirmMessage() const { return pending_confirm_message_; }

  Q_INVOKABLE void requestSelectProfile(const QString& id);
  Q_INVOKABLE void requestNewProfile();
  Q_INVOKABLE void requestDeleteProfile();
  Q_INVOKABLE void requestImportUrl(const QUrl& url);
  Q_INVOKABLE void requestImportPath(const QString& path);
  Q_INVOKABLE void requestExport();
  Q_INVOKABLE bool exportToUrl(const QUrl& url);
  Q_INVOKABLE bool exportToPath(const QString& path);
  Q_INVOKABLE void startEditing();
  /** 退回只读；有未保存改动时先弹出确认。 */
  Q_INVOKABLE void cancelEditing();
  /** 保存成功后回到只读，失败时保留草稿和编辑状态。 */
  Q_INVOKABLE bool saveDraft();
  /** 清空筛选词并追加一行空白手册参数，返回新增行下标。 */
  Q_INVOKABLE int addRow();
  Q_INVOKABLE void removeRow(int row);

  Q_INVOKABLE void confirmPendingSave();
  Q_INVOKABLE void confirmPendingDiscard();
  Q_INVOKABLE void confirmPendingDelete();
  Q_INVOKABLE void cancelPending();
  Q_INVOKABLE void setFileDialogOpen(bool open);

  /** 当前是否存在未完成的文件选择弹窗或非阻塞确认框。 */
  bool hasModalOperation() const;
  /** 离开页签或关闭主窗口前检查草稿状态；若有未保存改动则弹出确认，确认通过后执行 on_allowed。 */
  bool requestLeave(std::function<void()> on_allowed);

 signals:
  void stateChanged();
  void exportFileDialogRequested();

 private:
  enum class PendingAction {
    None,
    SelectProfile,
    NewProfile,
    ImportFile,
    ExportFile,
    DeleteProfile,
    StopEditing,
    Leave
  };

  void setStatus(const QString& text, bool error = false);
  void markDirty();
  void rebuildProfileList();
  void showProfile(const motor_profile::MotorProfile& profile);
  /** 丢弃草稿，回到它对应的已存档案；没有对应档案时显示第一份。 */
  void showSaved();
  void selectProfileById(const QString& id);
  void rebuildKeyFields();
  bool beginUnsavedPrompt(PendingAction action);
  void continuePendingAction();
  void performImport(const QString& path);
  void performExportRequest();
  void performDeletePrompt();

  QString storage_file_;
  motor_profile::MotorProfileLibrary library_;
  motor_profile::MotorProfile draft_;
  MotorProfileFieldsModel fields_model_;
  QVariantList profile_list_;
  QVariantList key_fields_;

  bool editing_ = false;
  bool dirty_ = false;
  bool status_error_ = false;
  bool file_dialog_open_ = false;
  QString status_text_;

  PendingAction pending_action_ = PendingAction::None;
  QString pending_target_id_;
  QString pending_import_path_;
  QString pending_confirm_kind_;
  QString pending_confirm_title_;
  QString pending_confirm_message_;
  std::function<void()> pending_leave_callback_;
};
