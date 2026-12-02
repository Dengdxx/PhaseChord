/** @file motor_profile_test.cpp
 *  @brief 验证原文档案持久化、独立导入与损坏资料库的写入保护。
 */
#include "motor_profile/motor_profile.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>

using namespace Qt::StringLiterals;
using motor_profile::MotorProfile;
using motor_profile::MotorProfileLibrary;

namespace {
void Require(bool condition, const char* message) {
  if (condition) return;
  std::fprintf(stderr, "%s\n", message);
  std::exit(1);
}

QByteArray Read(const QString& path) {
  QFile file(path);
  Require(file.open(QIODevice::ReadOnly), "cannot read test artifact");
  return file.readAll();
}

void Write(const QString& path, const QByteArray& bytes) {
  QFile file(path);
  Require(file.open(QIODevice::WriteOnly), "cannot write test artifact");
  Require(file.write(bytes) == bytes.size(), "incomplete test artifact");
}

MotorProfile Sample() {
  MotorProfile profile;
  profile.name = u"原始资料测试"_s;
  profile.manufacturer = u"制造方"_s;
  profile.source_title = u"规格书.pdf"_s;
  profile.fields = {{u"电流"_s, u"0.50"_s, u"A"_s, u"额定条件未注明"_s, u"2"_s},
                    {u"电流"_s, u"0.5–2"_s, u"A"_s, u"另一条件"_s, {}},
                    {u"说明"_s, u"保留文本与 0.0434000 精度"_s, {}, {}, {}}};
  return profile;
}

void TestPersistence(const QString& directory) {
  const auto path = directory + u"/nested/library.json"_s;
  MotorProfileLibrary library(path);
  QString error;
  Require(library.save(Sample(), &error).isEmpty() && !error.isEmpty(),
          "writes require a successful initial reload");
  Require(
      library.reload(&error) && error.isEmpty() && library.profiles().isEmpty(),
      "missing library must reload as empty");
  auto profile = Sample();
  const auto id = library.save(profile, &error);
  Require(!id.isEmpty() && error.isEmpty(), "save must allocate an id");
  MotorProfileLibrary restarted(path);
  Require(restarted.reload(&error) && restarted.profiles().size() == 1,
          "restarting must retain the saved library");
  const auto saved = restarted.profiles().first();
  Require(saved.id == id && saved.name == profile.name &&
              saved.fields.size() == 3 && saved.fields[0].value == u"0.50"_s &&
              saved.fields[1].name == saved.fields[0].name &&
              saved.fields[1].value == u"0.5–2"_s &&
              saved.fields[2].value == profile.fields[2].value,
          "persistence must preserve arbitrary text, precision and duplicate "
          "field names");
  const auto stored = QJsonDocument::fromJson(Read(path)).object();
  const auto record = stored[u"profiles"_s].toArray().first().toObject();
  Require(stored[u"schema_version"_s] == 1 &&
              !record.contains(u"source_path"_s) &&
              !record.contains(u"model"_s),
          "empty optional metadata must not introduce defaults");
  profile = saved;
  profile.name = u"更新后的名称"_s;
  Require(
      restarted.save(profile, &error) == id && restarted.profiles().size() == 1,
      "saving an existing id must update that entry");
  const auto before = Read(path);
  Require(!restarted.remove(u"missing"_s, &error) && Read(path) == before,
          "removing an unknown id must preserve the file");
  Require(restarted.remove(id, &error), "remove must persist");
  Require(library.reload(&error) && library.profiles().isEmpty(),
          "deleted entries must not reappear after reload");
  MotorProfile empty;
  empty.name = u"只有名称"_s;
  Require(!library.save(empty, &error).isEmpty() &&
              library.profiles().first().fields.isEmpty(),
          "profiles must not require fixed motor parameters");
}

void TestImportExport(const QString& directory) {
  const auto path = directory + u"/exchange.json"_s;
  const auto package = directory + u"/profile.json"_s;
  MotorProfileLibrary library(path);
  QString error;
  Require(library.reload(&error), "exchange fixture must load");
  auto profile = Sample();
  profile.id = library.save(profile, &error);
  Require(!profile.id.isEmpty(), "fixture save failed");
  Require(library.exportFile(profile.id, package, &error), "export failed");
  const auto object = QJsonDocument::fromJson(Read(package)).object();
  Require(object[u"schema_version"_s] == 1 && object[u"profile"_s].isObject() &&
              !object.contains(u"profiles"_s),
          "export must use the single-profile envelope");
  const auto first = library.importFile(package, &error);
  const auto second = library.importFile(package, &error);
  Require(
      !first.isEmpty() && !second.isEmpty() && first != second &&
          first != profile.id && second != profile.id &&
          library.profiles().size() == 3 &&
          library.profiles()[1].fields[0].value == u"0.50"_s,
      "each import must create a new entry without overwriting the original");
  const auto before = Read(path);
  Require(!library.exportFile(profile.id, path, &error) && Read(path) == before,
          "a single-profile package must not replace the library");
  auto invalid = object;
  auto record = invalid[u"profile"_s].toObject();
  auto fields = record[u"fields"_s].toArray();
  auto field = fields[0].toObject();
  field[u"value"_s] = 0.5;
  fields[0] = field;
  record[u"fields"_s] = fields;
  invalid[u"profile"_s] = record;
  Write(package, QJsonDocument(invalid).toJson());
  Require(library.importFile(package, &error).isEmpty() &&
              library.profiles().size() == 3 && Read(path) == before,
          "numeric JSON values must be rejected instead of losing their "
          "original precision");
  profile.name = u" "_s;
  Require(library.save(profile, &error).isEmpty() && Read(path) == before,
          "blank profile names must be rejected");
  profile = Sample();
  profile.fields[0].value.clear();
  Require(library.save(profile, &error).isEmpty() && Read(path) == before,
          "empty required field values must be rejected");
}

void TestBrokenLibrary(const QString& directory) {
  const auto path = directory + u"/broken.json"_s;
  const auto package = directory + u"/backup-package.json"_s;
  MotorProfileLibrary library(path);
  QString error;
  Require(library.reload(&error), "broken fixture must start empty");
  const auto id = library.save(Sample(), &error);
  Require(!id.isEmpty() && library.exportFile(id, package, &error),
          "broken fixture must persist a baseline");
  const auto valid = Read(path);
  const QByteArray broken("{unfinished");
  Write(path, broken);
  Require(!library.reload(&error) && !error.isEmpty() &&
              library.profiles().size() == 1 && library.profiles()[0].id == id,
          "failed reload must retain the last successful in-memory snapshot");
  Require(
      library.save(Sample(), &error).isEmpty() && !library.remove(id, &error) &&
          library.importFile(package, &error).isEmpty() && Read(path) == broken,
      "writes after failed reload must not cover the broken file");
  Write(path, valid);
  Require(library.reload(&error) && library.remove(id, &error),
          "a repaired library must be writable after successful reload");
  auto object = QJsonDocument::fromJson(valid).object();
  auto records = object[u"profiles"_s].toArray();
  records.append(records.first());
  object[u"profiles"_s] = records;
  Write(path, QJsonDocument(object).toJson());
  Require(!library.reload(&error) && library.save(Sample(), &error).isEmpty(),
          "duplicate persisted ids must not be silently merged");
  object[u"profiles"_s] = QJsonArray{};
  object[u"schema_version"_s] = 2;
  Write(path, QJsonDocument(object).toJson());
  Require(!library.reload(&error), "unsupported schemas must be rejected");
}

void TestSaveIoFailure(const QString& directory) {
  const auto path = directory + u"/blocked.json"_s;
  MotorProfileLibrary library(path);
  QString error;
  Require(library.reload(&error), "write-failure fixture must load");
  auto profile = Sample();
  profile.id = library.save(profile, &error);
  Require(!profile.id.isEmpty(), "write-failure baseline save failed");
  Require(QFile::remove(path) && QDir().mkdir(path),
          "temporary directory must block storage access");
  profile.name = u"不应进入内存的新名称"_s;
  Require(library.save(profile, &error).isEmpty() && !error.isEmpty() &&
              library.profiles().first().name == Sample().name,
          "failed save must not replace the in-memory profile");
}

void TestMultipleInstances(const QString& directory) {
  const auto path = directory + u"/shared.json"_s;
  MotorProfileLibrary first(path), second(path);
  QString error;
  Require(first.reload(&error) && second.reload(&error),
          "shared fixtures must start empty");
  auto profile = Sample();
  profile.name = u"第一台电机"_s;
  const auto first_id = first.save(profile, &error);
  profile.name = u"第二台电机"_s;
  const auto second_id = second.save(profile, &error);
  Require(!first_id.isEmpty() && !second_id.isEmpty() &&
              second.profiles().size() == 2 && first.reload(&error) &&
              first.profiles().size() == 2,
          "stale instances must merge different newly saved profiles");
  auto stale = first.profiles().first();
  profile.name = u"第三台电机"_s;
  const auto third_id = first.save(profile, &error);
  Require(!third_id.isEmpty() && second.remove(first_id, &error) &&
              second.profiles().size() == 2,
          "removing from a stale instance must preserve other new profiles");
  const auto after_delete = Read(path);
  stale.name = u"过期编辑不能复活已删除档案"_s;
  Require(first.save(stale, &error).isEmpty() && !error.isEmpty() &&
              Read(path) == after_delete,
          "saving a deleted id must not recreate the old profile");
  Require(first.reload(&error) && first.profiles().size() == 2 &&
              first.profiles()[0].id == second_id &&
              first.profiles()[1].id == third_id,
          "reload must reflect the other instance's deletion");
  auto edit = first.profiles().first();
  edit.name = u"第一次更新"_s;
  Require(first.save(edit, &error) == second_id, "first update failed");
  edit = second.profiles().first();
  edit.name = u"最后一次更新"_s;
  Require(second.save(edit, &error) == second_id && first.reload(&error) &&
              first.profiles().first().name == edit.name,
          "the last save of the same existing id must take effect");
}

void TestWriteLock(const QString& directory) {
  const auto path = directory + u"/locked.json"_s;
  MotorProfileLibrary library(path);
  QString error;
  Require(library.reload(&error), "lock fixture must start empty");
  auto profile = Sample();
  profile.id = library.save(profile, &error);
  Require(!profile.id.isEmpty(), "lock fixture save failed");
  const auto before = Read(path);
  QLockFile lock(path + u".lock"_s);
  Require(lock.tryLock(), "second instance lock fixture failed");
  profile.name = u"不能覆盖正在编辑的库"_s;
  Require(library.save(profile, &error).isEmpty() && !error.isEmpty() &&
              Read(path) == before &&
              library.profiles().first().name == Sample().name,
          "a competing write lock must preserve disk and memory");
  lock.unlock();
  Require(library.save(profile, &error) == profile.id,
          "saving must work after the other instance releases its lock");
}

void TestExampleResource(const QString& directory) {
  MotorProfileLibrary library(directory + u"/example.json"_s);
  QString error;
  Require(library.reload(&error), "example fixture must load");
  const auto id =
      library.importFile(u":/motor-profiles/2804-a0.json"_s, &error);
  if (id.isEmpty()) std::fprintf(stderr, "%s\n", qPrintable(error));
  Require(!id.isEmpty(), "the explicit example resource must be importable");
  const auto& profile = library.profiles().first();
  bool inertia = false, ke = false;
  for (const auto& field : profile.fields) {
    inertia |= field.name.contains(u"转动惯量"_s) && field.value == u"3700"_s &&
               field.unit == u"g·mm²"_s;
    ke |= field.name.contains(u"Ke"_s) && field.value == u"0.0434"_s &&
          field.notes.contains(u"Kt=Ke"_s);
    Require(field.name != u"Kt"_s && !field.name.contains(u"position_kp"_s) &&
                !field.name.contains(u"inertia_kg_m2"_s),
            "the example must not add derived or controller parameters");
  }
  Require(
      profile.source_title == u"规格书2804电机A0版.pdf"_s && inertia && ke,
      "the example must preserve the handbook's original Ke and inertia text");
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  QTemporaryDir directory;
  Require(directory.isValid(), "temporary library directory unavailable");
  TestPersistence(directory.path());
  TestImportExport(directory.path());
  TestBrokenLibrary(directory.path());
  TestSaveIoFailure(directory.path());
  TestMultipleInstances(directory.path());
  TestWriteLock(directory.path());
  TestExampleResource(directory.path());
}
