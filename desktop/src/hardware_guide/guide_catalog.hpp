/** @file guide_catalog.hpp
 *  @brief QtCore 共用任务目录与工程测量场景，拒绝无依据的精确接触点。
 */
#pragma once

#include <QJsonObject>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QStringList>
#include <optional>

namespace guide {
struct CatalogError {
  QString code;
  QString path;
  QString message;
};
struct Probe {
  QString component;
  QString pin;
  QString pad_id;
  QString pcb_net;
  QString schematic_net;
  QString pcb_entity;
  QString schematic_entity;
  std::optional<QPointF> contact;
};
struct Scene {
  QString id;
  QString title;
  QString face;
  QRectF roi;
  Probe red;
  Probe black;
  QString reference;
  QStringList instruments;
  QString limitation;
  bool precise = false;
  bool hardware_verified = false;
};
struct Measurement {
  QString id;
  QString scene;
  QString unit;
  QString criterion;
  QString description;
  bool localization_required = false;
  QStringList related_tasks;
};
struct Task {
  QString id;
  QString title;
  QString scope;
  QString kind;
  QStringList legacy;
  QStringList
    requires;
  // 非空时，该组至少一项须有适用的通过证据，例如换相或编码器校准。
  QStringList requires_any;
  QStringList binding_keys;
  QStringList parameter_keys;
  QStringList conclusions;
  QJsonObject bench;
  QJsonObject prepare;
  QList<Measurement> measurements;
  QJsonObject action;
  QJsonObject criteria;
  QJsonObject evidence;
  QJsonObject on_failure;
};

class Catalog {
 public:
  /** 从静态资源载入；失败时返回 false、清空目录并提供结构化错误。 */
  bool loadBuiltIn();
  /** 输入须为三个 JSON 对象；失败不保留部分目录，错误由 errors() 获取。 */
  bool load(const QJsonObject& guide, const QJsonObject& components,
            const QJsonObject& tasks);
  const QList<Task>& tasks() const;
  const QList<Scene>& scenes() const;
  const Task* task(const QString& id) const;
  const Scene* scene(const QString& id) const;
  const QList<CatalogError>& errors() const;
  const QJsonObject& pcb() const;

 private:
  QList<Task> tasks_;
  QList<Scene> scenes_;
  QList<CatalogError> errors_;
  QJsonObject pcb_;
};

/** 返回进程内复用的内置 guide.json 解析结果。 */
const QJsonObject& builtInGuideJson();
/** 返回进程内复用的内置 components.json 解析结果。 */
const QJsonObject& builtInComponentsJson();
}  // namespace guide
