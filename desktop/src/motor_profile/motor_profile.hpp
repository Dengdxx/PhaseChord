/** @file motor_profile.hpp
 *  @brief 电机手册原始参数及显式文件路径的本地资料库。
 */
#pragma once

#include <QString>
#include <QVector>

namespace motor_profile {

/** 一项手册原文；名称和值须含非空白文字，其余文本可缺省，允许重名。 */
struct MotorProfileField {
  QString name;
  QString value;
  QString unit;
  QString notes;
  QString page;
};

/** 电机资料档案；显示名必填，参数行可为空，数值、范围及精度均按原文保存。 */
struct MotorProfile {
  QString id;
  QString name;
  QString manufacturer;
  QString model;
  QString revision;
  QString source_title;
  QString source_path;
  QString notes;
  QVector<MotorProfileField> fields;
};

/** 使用一个 JSON 文件持久保存资料；调用方提供路径，不隐式读取或保存。 */
class MotorProfileLibrary {
 public:
  explicit MotorProfileLibrary(QString storage_file);

  /** 载入资料库；文件不存在时得到空库。
   *  失败保留上次内存内容并锁止库写入，直至再次成功载入；error 接收失败原因。
   */
  bool reload(QString* error = nullptr);
  /** 返回最近一次成功载入或保存的内容；后续成功修改会替换其中条目。 */
  const QVector<MotorProfile>& profiles() const;
  /** 保存档案并返回稳定 id；空 id 创建新档案，非空 id 只更新已有条目。
   *  须先成功 reload；短锁内合并磁盘最新条目，同 id 最后保存生效。
   *  仅在原子写入成功后替换内存，失败返回空字符串并填写 error。
   */
  QString save(MotorProfile profile, QString* error = nullptr);
  /** 删除指定档案；须先成功 reload，未找到或写入失败时返回 false 并填写 error。
   */
  bool remove(const QString& id, QString* error = nullptr);
  /** 将单档案导入包作为新条目保存，每次分配新 id。
   *  须先成功 reload；格式或保存失败返回空字符串并填写 error，不改变现有条目。
   */
  QString importFile(const QString& path, QString* error = nullptr);
  /** 原子导出指定档案的单档案包；不得覆盖资料库文件本身。
   *  未找到或写入失败时返回 false 并填写 error。
   */
  bool exportFile(const QString& id, const QString& path,
                  QString* error = nullptr) const;

 private:
  bool writable(QString* error) const;
  bool commit(const QString& id, const MotorProfile* replacement, bool create,
              QString* error);

  QString storage_file_;
  QVector<MotorProfile> profiles_;
  bool loaded_ = false;
};

}  // namespace motor_profile
