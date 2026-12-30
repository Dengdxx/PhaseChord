/** @file motor_profile_view_model.cpp
 *  @brief 实现电机手册资料档案的 QML 列表/表格模型、导入导出与非阻塞草稿确认。
 */

#include "motor_profile/motor_profile_view_model.hpp"

#include <QFileInfo>
#include <QVariantMap>
#include <algorithm>
#include <array>
#include <utility>

using namespace Qt::StringLiterals;

namespace {

QString LocalFilePath(const QUrl& url) {
  return url.isLocalFile() ? url.toLocalFile() : url.toString();
}

}  // namespace

MotorProfileFieldsModel::MotorProfileFieldsModel(QObject* parent)
    : QAbstractListModel(parent) {}

int MotorProfileFieldsModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : static_cast<int>(fields_.size());
}

QVariant MotorProfileFieldsModel::data(const QModelIndex& index,
                                       int role) const {
  if (!index.isValid() || index.row() < 0 || index.row() >= fields_.size()) {
    return {};
  }
  const auto& field = fields_[index.row()];
  switch (role) {
    case NameRole:
      return field.name;
    case ValueRole:
      return field.value;
    case UnitRole:
      return field.unit;
    case NotesRole:
      return field.notes;
    case PageRole:
      return field.page;
    case MatchesFilterRole:
      return matchesRow(index.row());
    default:
      return {};
  }
}

QHash<int, QByteArray> MotorProfileFieldsModel::roleNames() const {
  return {
      {NameRole, "name"}, {ValueRole, "value"},
      {UnitRole, "unit"}, {NotesRole, "notes"},
      {PageRole, "page"}, {MatchesFilterRole, "matchesFilter"},
  };
}

void MotorProfileFieldsModel::setCallbacks(
    std::function<void()> on_edited, std::function<void()> on_count_changed) {
  on_edited_ = std::move(on_edited);
  on_count_changed_ = std::move(on_count_changed);
}

void MotorProfileFieldsModel::resetFields(
    const QVector<motor_profile::MotorProfileField>& fields) {
  beginResetModel();
  fields_ = fields;
  endResetModel();
}

void MotorProfileFieldsModel::setFilter(const QString& query) {
  const QString trimmed = query.trimmed();
  if (filter_ == trimmed) {
    return;
  }
  filter_ = trimmed;
  if (!fields_.isEmpty()) {
    emit dataChanged(index(0), index(static_cast<int>(fields_.size()) - 1),
                     {MatchesFilterRole});
  }
  if (on_count_changed_) {
    on_count_changed_();
  }
}

int MotorProfileFieldsModel::visibleCount() const {
  if (filter_.isEmpty()) {
    return static_cast<int>(fields_.size());
  }
  int count = 0;
  for (int i = 0; i < fields_.size(); ++i) {
    if (matchesRow(i)) {
      ++count;
    }
  }
  return count;
}

bool MotorProfileFieldsModel::matchesRow(int row) const {
  if (row < 0 || row >= fields_.size()) {
    return false;
  }
  if (filter_.isEmpty()) {
    return true;
  }
  const auto& f = fields_[row];
  return f.name.contains(filter_, Qt::CaseInsensitive) ||
         f.value.contains(filter_, Qt::CaseInsensitive) ||
         f.unit.contains(filter_, Qt::CaseInsensitive) ||
         f.notes.contains(filter_, Qt::CaseInsensitive);
}

void MotorProfileFieldsModel::setCell(int row, int col, const QString& text) {
  if (row < 0 || row >= fields_.size() || col < 0 || col > 4) {
    return;
  }
  auto& field = fields_[row];
  QString* target = nullptr;
  switch (col) {
    case 0:
      target = &field.name;
      break;
    case 1:
      target = &field.value;
      break;
    case 2:
      target = &field.unit;
      break;
    case 3:
      target = &field.notes;
      break;
    case 4:
      target = &field.page;
      break;
    default:
      return;
  }
  if (*target == text) {
    return;
  }
  *target = text;
  const QModelIndex idx = index(row);
  emit dataChanged(idx, idx, {NameRole + col, MatchesFilterRole});
  if (on_edited_) {
    on_edited_();
  }
}

int MotorProfileFieldsModel::appendEmptyRow() {
  const int row = static_cast<int>(fields_.size());
  beginInsertRows(QModelIndex(), row, row);
  fields_.append(motor_profile::MotorProfileField{});
  endInsertRows();
  if (on_edited_) {
    on_edited_();
  }
  return row;
}

bool MotorProfileFieldsModel::removeFieldRow(int row) {
  if (row < 0 || row >= fields_.size()) {
    return false;
  }
  beginRemoveRows(QModelIndex(), row, row);
  fields_.removeAt(row);
  endRemoveRows();
  if (on_edited_) {
    on_edited_();
  }
  return true;
}

MotorProfileViewModel::MotorProfileViewModel(QString storage_file,
                                             QObject* parent)
    : QObject(parent),
      storage_file_(std::move(storage_file)),
      library_(storage_file_) {
  fields_model_.setCallbacks([this] { markDirty(); },
                             [this] { emit stateChanged(); });

  const bool missing = !QFileInfo::exists(storage_file_);
  QString error;
  if (!library_.reload(&error)) {
    showProfile({});
    setStatus(error, true);
    return;
  }
  if (missing && library_.importFile(u":/motor-profiles/2804-a0.json"_s, &error)
                     .isEmpty()) {
    setStatus(error, true);
  }
  const auto profile = library_.profiles().isEmpty()
                           ? motor_profile::MotorProfile{}
                           : library_.profiles().first();
  rebuildProfileList();
  showProfile(profile);
  if (!error.isEmpty()) {
    setStatus(error, true);
  }
}

void MotorProfileViewModel::setFilterText(const QString& text) {
  if (fields_model_.filter() == text.trimmed()) {
    return;
  }
  fields_model_.setFilter(text);
}

QString MotorProfileViewModel::fieldCountText() const {
  const int total = fields_model_.totalCount();
  if (fields_model_.filter().isEmpty()) {
    return u"共 %1 项"_s.arg(total);
  }
  return u"显示 %1 / %2 项"_s.arg(fields_model_.visibleCount()).arg(total);
}

void MotorProfileViewModel::setName(const QString& value) {
  if (draft_.name == value) {
    return;
  }
  draft_.name = value;
  markDirty();
}

void MotorProfileViewModel::setManufacturer(const QString& value) {
  if (draft_.manufacturer == value) {
    return;
  }
  draft_.manufacturer = value;
  markDirty();
}

void MotorProfileViewModel::setModel(const QString& value) {
  if (draft_.model == value) {
    return;
  }
  draft_.model = value;
  markDirty();
}

void MotorProfileViewModel::setRevision(const QString& value) {
  if (draft_.revision == value) {
    return;
  }
  draft_.revision = value;
  markDirty();
}

void MotorProfileViewModel::setSourceTitle(const QString& value) {
  if (draft_.source_title == value) {
    return;
  }
  draft_.source_title = value;
  markDirty();
}

void MotorProfileViewModel::setSourcePath(const QString& value) {
  if (draft_.source_path == value) {
    return;
  }
  draft_.source_path = value;
  markDirty();
}

void MotorProfileViewModel::setNotes(const QString& value) {
  if (draft_.notes == value) {
    return;
  }
  draft_.notes = value;
  markDirty();
}

void MotorProfileViewModel::setStatus(const QString& text, bool error) {
  status_text_ = text;
  status_error_ = error;
  emit stateChanged();
}

void MotorProfileViewModel::markDirty() {
  dirty_ = true;
  const QString draft_status = u"改动还没保存"_s;
  if (status_error_ || status_text_ != draft_status) {
    status_text_ = draft_status;
    status_error_ = false;
  }
  emit stateChanged();
}

void MotorProfileViewModel::rebuildProfileList() {
  QVariantList list;
  for (const auto& profile : library_.profiles()) {
    // 同名档案常常只差型号或手册版本，列表里要能分清。
    QStringList identity{profile.manufacturer, profile.model, profile.revision};
    identity.removeAll(QString{});
    QStringList lines{identity.join(u" · "_s),
                      u"%1 项"_s.arg(profile.fields.size())};
    lines.removeAll(QString{});
    list.append(QVariantMap{
        {u"id"_s, profile.id},
        {u"name"_s, profile.name},
        {u"subtitle"_s, lines.join(u'\n')},
    });
  }
  profile_list_ = std::move(list);
}

void MotorProfileViewModel::showProfile(
    const motor_profile::MotorProfile& profile) {
  draft_ = profile;
  fields_model_.setFilter({});
  fields_model_.resetFields(profile.fields);
  rebuildKeyFields();
  editing_ = false;
  dirty_ = false;
  status_error_ = false;
  status_text_.clear();
  emit stateChanged();
}

void MotorProfileViewModel::showSaved() {
  const auto& saved = library_.profiles();
  const auto match =
      std::find_if(saved.cbegin(), saved.cend(),
                   [this](const auto& p) { return p.id == draft_.id; });
  showProfile(match != saved.cend() ? *match
              : saved.isEmpty()     ? motor_profile::MotorProfile{}
                                    : saved.first());
}

void MotorProfileViewModel::rebuildKeyFields() {
  // 每组按顺序取第一个手册里有的叫法。
  static const std::array<QStringList, 6> kGroups{{
      {u"极对数"_s, u"槽极数"_s},
      {u"相电阻"_s, u"线电阻"_s},
      {u"相电感"_s},
      {u"额定电流"_s, u"额定转矩"_s},
      {u"最大电流"_s, u"峰值转矩"_s},
      {u"KV"_s},
  }};
  key_fields_.clear();
  const auto& fields = fields_model_.fields();
  for (const auto& names : kGroups) {
    for (const auto& name : names) {
      const auto it = std::find_if(
          fields.cbegin(), fields.cend(),
          [&name](const auto& f) { return f.name.contains(name); });
      if (it == fields.cend()) continue;
      key_fields_.append(QVariantMap{
          {u"name"_s, it->name},
          {u"text"_s, (it->value + u' ' + it->unit).trimmed()},
      });
      break;
    }
  }
}

void MotorProfileViewModel::selectProfileById(const QString& id) {
  for (const auto& profile : library_.profiles()) {
    if (profile.id == id) {
      showProfile(profile);
      return;
    }
  }
  setStatus(u"档案已不存在，请重新选择或新建档案。"_s, true);
}

bool MotorProfileViewModel::beginUnsavedPrompt(PendingAction action) {
  if (!dirty_) {
    return false;
  }
  pending_action_ = action;
  pending_confirm_kind_ = u"unsaved"_s;
  pending_confirm_title_ = u"保存档案更改？"_s;
  pending_confirm_message_ = u"改动还没保存，不保存就会丢掉。"_s;
  emit stateChanged();
  return true;
}

void MotorProfileViewModel::requestSelectProfile(const QString& id) {
  if (id == draft_.id) {
    return;
  }
  if (beginUnsavedPrompt(PendingAction::SelectProfile)) {
    pending_target_id_ = id;
    return;
  }
  selectProfileById(id);
}

void MotorProfileViewModel::requestNewProfile() {
  if (beginUnsavedPrompt(PendingAction::NewProfile)) {
    return;
  }
  showProfile({});
  startEditing();
}

void MotorProfileViewModel::startEditing() {
  if (editing_) return;
  editing_ = true;
  status_error_ = false;
  status_text_.clear();
  emit stateChanged();
}

void MotorProfileViewModel::cancelEditing() {
  if (!beginUnsavedPrompt(PendingAction::StopEditing)) showSaved();
}

void MotorProfileViewModel::requestDeleteProfile() {
  if (beginUnsavedPrompt(PendingAction::DeleteProfile)) {
    return;
  }
  performDeletePrompt();
}

void MotorProfileViewModel::performDeletePrompt() {
  if (draft_.id.isEmpty()) {
    return;
  }
  pending_action_ = PendingAction::DeleteProfile;
  pending_confirm_kind_ = u"delete"_s;
  pending_confirm_title_ = u"删除档案？"_s;
  pending_confirm_message_ =
      u"“%1”只存在这台电脑上，删除后找不回来。"_s.arg(draft_.name);
  emit stateChanged();
}

void MotorProfileViewModel::requestImportUrl(const QUrl& url) {
  const QString path = LocalFilePath(url);
  if (!path.isEmpty()) {
    requestImportPath(path);
  }
}

void MotorProfileViewModel::requestImportPath(const QString& path) {
  if (path.isEmpty()) {
    return;
  }
  if (beginUnsavedPrompt(PendingAction::ImportFile)) {
    pending_import_path_ = path;
    return;
  }
  performImport(path);
}

void MotorProfileViewModel::performImport(const QString& path) {
  QString error;
  if (!library_.reload(&error)) {
    setStatus(error, true);
    return;
  }
  const QString id = library_.importFile(path, &error);
  if (id.isEmpty()) {
    setStatus(error, true);
    return;
  }
  rebuildProfileList();
  selectProfileById(id);
  setStatus(u"已导入为新档案"_s);
}

void MotorProfileViewModel::requestExport() {
  if (beginUnsavedPrompt(PendingAction::ExportFile)) {
    return;
  }
  performExportRequest();
}

void MotorProfileViewModel::performExportRequest() {
  if (draft_.id.isEmpty()) {
    setStatus(u"先保存档案再导出。"_s, true);
    return;
  }
  emit exportFileDialogRequested();
}

bool MotorProfileViewModel::exportToUrl(const QUrl& url) {
  const QString path = LocalFilePath(url);
  return !path.isEmpty() && exportToPath(path);
}

bool MotorProfileViewModel::exportToPath(const QString& path) {
  if (draft_.id.isEmpty()) {
    setStatus(u"先保存档案再导出。"_s, true);
    return false;
  }
  QString error;
  if (!library_.exportFile(draft_.id, path, &error)) {
    setStatus(error, true);
    return false;
  }
  setStatus(u"已导出"_s);
  return true;
}

bool MotorProfileViewModel::saveDraft() {
  auto profile = draft_;
  profile.fields = fields_model_.fields();
  QString error;
  const QString id = library_.save(profile, &error);
  if (id.isEmpty()) {
    setStatus(error, true);
    return false;
  }
  profile.id = id;
  draft_ = std::move(profile);
  dirty_ = false;
  editing_ = false;
  rebuildProfileList();
  rebuildKeyFields();
  setStatus(u"已保存"_s);
  return true;
}

int MotorProfileViewModel::addRow() {
  fields_model_.setFilter({});
  return fields_model_.appendEmptyRow();
}

void MotorProfileViewModel::removeRow(int row) {
  fields_model_.removeFieldRow(row);
}

void MotorProfileViewModel::continuePendingAction() {
  const PendingAction action = pending_action_;
  const QString target_id = pending_target_id_;
  const QString import_path = pending_import_path_;
  const auto leave_cb = std::move(pending_leave_callback_);

  pending_action_ = PendingAction::None;
  pending_target_id_.clear();
  pending_import_path_.clear();
  pending_confirm_kind_.clear();
  pending_confirm_title_.clear();
  pending_confirm_message_.clear();
  pending_leave_callback_ = nullptr;
  emit stateChanged();

  switch (action) {
    case PendingAction::SelectProfile:
      selectProfileById(target_id);
      break;
    case PendingAction::NewProfile:
      showProfile({});
      startEditing();
      break;
    case PendingAction::ImportFile:
      performImport(import_path);
      break;
    case PendingAction::ExportFile:
      performExportRequest();
      break;
    case PendingAction::DeleteProfile:
      performDeletePrompt();
      break;
    case PendingAction::StopEditing:
      break;
    case PendingAction::Leave:
      if (leave_cb) {
        leave_cb();
      }
      break;
    case PendingAction::None:
      break;
  }
}

void MotorProfileViewModel::confirmPendingSave() {
  if (!saveDraft()) {
    pending_action_ = PendingAction::None;
    pending_target_id_.clear();
    pending_import_path_.clear();
    pending_confirm_kind_.clear();
    pending_confirm_title_.clear();
    pending_confirm_message_.clear();
    pending_leave_callback_ = nullptr;
    emit stateChanged();
    return;
  }
  continuePendingAction();
}

void MotorProfileViewModel::confirmPendingDiscard() {
  showSaved();
  continuePendingAction();
}

void MotorProfileViewModel::confirmPendingDelete() {
  const QString target = draft_.id;
  pending_action_ = PendingAction::None;
  pending_confirm_kind_.clear();
  pending_confirm_title_.clear();
  pending_confirm_message_.clear();
  if (target.isEmpty()) {
    emit stateChanged();
    return;
  }
  QString error;
  if (!library_.remove(target, &error)) {
    setStatus(error, true);
    return;
  }
  const auto next = library_.profiles().isEmpty()
                        ? motor_profile::MotorProfile{}
                        : library_.profiles().first();
  rebuildProfileList();
  showProfile(next);
  setStatus(u"档案已删除"_s);
}

void MotorProfileViewModel::cancelPending() {
  pending_action_ = PendingAction::None;
  pending_target_id_.clear();
  pending_import_path_.clear();
  pending_confirm_kind_.clear();
  pending_confirm_title_.clear();
  pending_confirm_message_.clear();
  pending_leave_callback_ = nullptr;
  emit stateChanged();
}

void MotorProfileViewModel::setFileDialogOpen(bool open) {
  if (file_dialog_open_ == open) {
    return;
  }
  file_dialog_open_ = open;
  emit stateChanged();
}

bool MotorProfileViewModel::hasModalOperation() const {
  return file_dialog_open_ || !pending_confirm_kind_.isEmpty();
}

bool MotorProfileViewModel::requestLeave(std::function<void()> on_allowed) {
  if (hasModalOperation()) {
    return false;
  }
  if (!dirty_) {
    if (editing_) showSaved();
    return true;
  }
  pending_leave_callback_ = std::move(on_allowed);
  beginUnsavedPrompt(PendingAction::Leave);
  return false;
}
