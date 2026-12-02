/** @file motor_profile.cpp
 *  @brief 编解码原文电机档案，并原子更新本地 JSON 资料库。
 */
#include "motor_profile.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <utility>

using namespace Qt::StringLiterals;

namespace motor_profile {
namespace {
bool Fail(QString* error, const QString& message) {
  if (error) *error = message;
  return false;
}

void ClearError(QString* error) {
  if (error) error->clear();
}

bool Text(const QJsonObject& object, const QString& key, QString& text,
          bool required, QString* error) {
  const auto value = object.value(key);
  if (!required && value.isUndefined()) return true;
  if (!value.isString() || (required && value.toString().trimmed().isEmpty()))
    return Fail(error, u"%1 须为%2字符串。"_s.arg(
                           key, required ? u"非空"_s : QString{}));
  text = value.toString();
  return true;
}

void Optional(QJsonObject& object, const QString& key, const QString& text) {
  if (!text.isEmpty()) object.insert(key, text);
}

QJsonObject Encode(const MotorProfile& profile) {
  QJsonObject object{{u"id"_s, profile.id}, {u"name"_s, profile.name}};
  Optional(object, u"manufacturer"_s, profile.manufacturer);
  Optional(object, u"model"_s, profile.model);
  Optional(object, u"revision"_s, profile.revision);
  Optional(object, u"source_title"_s, profile.source_title);
  Optional(object, u"source_path"_s, profile.source_path);
  Optional(object, u"notes"_s, profile.notes);
  QJsonArray fields;
  for (const auto& field : profile.fields) {
    QJsonObject row{{u"name"_s, field.name}, {u"value"_s, field.value}};
    Optional(row, u"unit"_s, field.unit);
    Optional(row, u"notes"_s, field.notes);
    Optional(row, u"page"_s, field.page);
    fields.append(row);
  }
  object.insert(u"fields"_s, fields);
  return object;
}

bool Decode(const QJsonValue& value, MotorProfile& profile, QString* error) {
  if (!value.isObject()) return Fail(error, u"档案须为 JSON 对象。"_s);
  const auto object = value.toObject();
  if (!Text(object, u"name"_s, profile.name, true, error) ||
      !Text(object, u"id"_s, profile.id, false, error) ||
      !Text(object, u"manufacturer"_s, profile.manufacturer, false, error) ||
      !Text(object, u"model"_s, profile.model, false, error) ||
      !Text(object, u"revision"_s, profile.revision, false, error) ||
      !Text(object, u"source_title"_s, profile.source_title, false, error) ||
      !Text(object, u"source_path"_s, profile.source_path, false, error) ||
      !Text(object, u"notes"_s, profile.notes, false, error))
    return false;
  const auto fields = object.value(u"fields"_s);
  if (!fields.isUndefined() && !fields.isArray())
    return Fail(error, u"fields 须为数组。"_s);
  for (const auto& entry : fields.toArray()) {
    if (!entry.isObject()) return Fail(error, u"参数行须为 JSON 对象。"_s);
    const auto row = entry.toObject();
    MotorProfileField field;
    if (!Text(row, u"name"_s, field.name, true, error) ||
        !Text(row, u"value"_s, field.value, true, error) ||
        !Text(row, u"unit"_s, field.unit, false, error) ||
        !Text(row, u"notes"_s, field.notes, false, error) ||
        !Text(row, u"page"_s, field.page, false, error))
      return false;
    profile.fields.append(std::move(field));
  }
  return true;
}

bool Read(const QString& path, QJsonObject& object, QString* error) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return Fail(error, file.errorString());
  QJsonParseError parse_error;
  const auto document = QJsonDocument::fromJson(file.readAll(), &parse_error);
  if (file.error() != QFileDevice::NoError)
    return Fail(error, file.errorString());
  if (parse_error.error != QJsonParseError::NoError)
    return Fail(error, u"JSON 格式无效：%1"_s.arg(parse_error.errorString()));
  if (!document.isObject()) return Fail(error, u"JSON 顶层须为对象。"_s);
  object = document.object();
  if (object.value(u"schema_version"_s) != QJsonValue(1))
    return Fail(error, u"不支持的电机资料格式版本。"_s);
  return true;
}

bool ReadLibrary(const QString& path, QVector<MotorProfile>& profiles,
                 QString* error) {
  if (!QFileInfo::exists(path)) return true;
  QJsonObject object;
  if (!Read(path, object, error)) return false;
  if (!object.value(u"profiles"_s).isArray())
    return Fail(error, u"profiles 须为数组。"_s);
  QSet<QString> ids;
  for (const auto& entry : object.value(u"profiles"_s).toArray()) {
    MotorProfile profile;
    if (!Decode(entry, profile, error)) return false;
    if (profile.id.trimmed().isEmpty() || ids.contains(profile.id))
      return Fail(error, u"资料库的档案 id 为空或重复。"_s);
    ids.insert(profile.id);
    profiles.append(std::move(profile));
  }
  return true;
}

bool Write(const QString& path, const QJsonObject& object, QString* error) {
  const auto directory = QFileInfo(path).absolutePath();
  if (!QDir().mkpath(directory))
    return Fail(error, u"无法创建资料目录：%1"_s.arg(directory));
  QSaveFile file(path);
  const auto bytes = QJsonDocument(object).toJson();
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() ||
      !file.commit())
    return Fail(error, file.errorString());
  return true;
}
}  // namespace

MotorProfileLibrary::MotorProfileLibrary(QString storage_file)
    : storage_file_(std::move(storage_file)) {}

bool MotorProfileLibrary::reload(QString* error) {
  ClearError(error);
  loaded_ = false;
  QVector<MotorProfile> profiles;
  if (!ReadLibrary(storage_file_, profiles, error)) return false;
  profiles_ = std::move(profiles);
  loaded_ = true;
  return true;
}

const QVector<MotorProfile>& MotorProfileLibrary::profiles() const {
  return profiles_;
}

bool MotorProfileLibrary::writable(QString* error) const {
  return loaded_ || Fail(error, u"资料库尚未成功载入，不能覆盖库文件。"_s);
}

bool MotorProfileLibrary::commit(const QString& id,
                                 const MotorProfile* replacement, bool create,
                                 QString* error) {
  const auto directory = QFileInfo(storage_file_).absolutePath();
  if (!QDir().mkpath(directory))
    return Fail(error, u"无法创建资料目录：%1"_s.arg(directory));
  QLockFile lock(storage_file_ + u".lock"_s);
  if (!lock.tryLock(200))
    return Fail(error, u"无法取得资料库写锁，请稍后重试。"_s);
  QVector<MotorProfile> profiles;
  if (!ReadLibrary(storage_file_, profiles, error)) {
    loaded_ = false;
    return false;
  }
  auto existing =
      std::find_if(profiles.begin(), profiles.end(),
                   [&](const auto& entry) { return entry.id == id; });
  if (replacement) {
    if (existing == profiles.end()) {
      if (!create) return Fail(error, u"档案已被删除，请重新载入资料库。"_s);
      profiles.append(*replacement);
    } else {
      *existing = *replacement;
    }
  } else {
    if (existing == profiles.end())
      return Fail(error, u"未找到指定电机档案。"_s);
    profiles.erase(existing);
  }
  QJsonArray entries;
  for (const auto& profile : profiles) entries.append(Encode(profile));
  if (!Write(storage_file_,
             {{u"schema_version"_s, 1}, {u"profiles"_s, entries}}, error))
    return false;
  profiles_ = profiles;
  return true;
}

QString MotorProfileLibrary::save(MotorProfile profile, QString* error) {
  ClearError(error);
  if (!writable(error)) return {};
  const bool create = profile.id.isEmpty();
  if (create) profile.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  if (profile.id.trimmed().isEmpty() || profile.name.trimmed().isEmpty()) {
    Fail(error, u"档案 id 和显示名不能为空白。"_s);
    return {};
  }
  for (const auto& field : profile.fields)
    if (field.name.trimmed().isEmpty() || field.value.trimmed().isEmpty()) {
      Fail(error, u"参数名称和值不能为空白。"_s);
      return {};
    }
  return commit(profile.id, &profile, create, error) ? profile.id : QString{};
}

bool MotorProfileLibrary::remove(const QString& id, QString* error) {
  ClearError(error);
  if (!writable(error)) return false;
  return commit(id, nullptr, false, error);
}

QString MotorProfileLibrary::importFile(const QString& path, QString* error) {
  ClearError(error);
  if (!writable(error)) return {};
  QJsonObject object;
  MotorProfile profile;
  if (!Read(path, object, error) ||
      !Decode(object.value(u"profile"_s), profile, error))
    return {};
  profile.id.clear();
  return save(std::move(profile), error);
}

bool MotorProfileLibrary::exportFile(const QString& id, const QString& path,
                                     QString* error) const {
  ClearError(error);
  const auto existing =
      std::find_if(profiles_.begin(), profiles_.end(),
                   [&](const auto& entry) { return entry.id == id; });
  if (existing == profiles_.end())
    return Fail(error, u"未找到指定电机档案。"_s);
#ifdef Q_OS_WIN
  constexpr auto sensitivity = Qt::CaseInsensitive;
#else
  constexpr auto sensitivity = Qt::CaseSensitive;
#endif
  if (QFileInfo(path).absoluteFilePath().compare(
          QFileInfo(storage_file_).absoluteFilePath(), sensitivity) == 0)
    return Fail(error, u"不能用单档案导出包覆盖资料库。"_s);
  return Write(path,
               {{u"schema_version"_s, 1}, {u"profile"_s, Encode(*existing)}},
               error);
}

}  // namespace motor_profile
