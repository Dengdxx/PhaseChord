/** @file csv_reader.hpp
 *  @brief 为录波和台架文件共用 CSV 逐行视图解析。
 */

#pragma once

#include <QString>
#include <QStringView>
#include <QVector>
#include <utility>

namespace wave {
/** 按 CSV 规则逐行读取字段视图，跳过空行。
 * 调用方须保持原文有效，并在下次 next 前用完本行视图。
 * 转义字段借用行内解码缓冲。
 * 支持 BOM、CRLF/CR/LF、引号内换行及双引号转义。
 * 语法错误使 next 和 valid 均返回 false。
 */
class CsvReader {
 public:
  explicit CsvReader(QStringView text) : text_(text) {
    if (text_.startsWith(QChar(0xfeff))) text_.slice(1);
  }

  bool next(QVector<QStringView>& row) {
    while (offset_ < text_.size()) {
      row.clear();
      decoded_.clear();
      QChar separator;
      do {
        QStringView value;
        if (!field(value)) {
          valid_ = false;
          return false;
        }
        row.append(value);
        if (offset_ == text_.size()) return true;
        separator = text_[offset_++];
      } while (separator == ',');

      if (separator == '\r' && offset_ < text_.size() && text_[offset_] == '\n')
        ++offset_;
      // 只有单个空单元格且以换行结束的记录按空行丢弃。
      if (row.size() != 1 || !row.first().isEmpty()) return true;
    }
    return false;
  }

  bool valid() const { return valid_; }

 private:
  static bool delimiter(QChar c) { return c == ',' || c == '\r' || c == '\n'; }

  bool field(QStringView& value) {
    if (offset_ == text_.size() || text_[offset_] != '"') {
      const auto start = offset_;
      while (offset_ < text_.size() && !delimiter(text_[offset_])) {
        if (text_[offset_] == '"') return false;
        ++offset_;
      }
      value = text_.sliced(start, offset_ - start);
      return true;
    }

    auto start = ++offset_;
    QString decoded;
    while ((offset_ = text_.indexOf('"', start)) >= 0) {
      const auto part = text_.sliced(start, offset_ - start);
      ++offset_;
      if (offset_ < text_.size() && text_[offset_] == '"') {
        decoded += part;
        decoded += '"';
        start = ++offset_;
        continue;
      }
      if (offset_ < text_.size() && !delimiter(text_[offset_])) return false;
      if (decoded.isEmpty()) {
        value = part;
      } else {
        decoded += part;
        decoded_.append(std::move(decoded));
        value = decoded_.last();
      }
      return true;
    }
    return false;
  }

  QStringView text_;
  qsizetype offset_ = 0;
  bool valid_ = true;
  QVector<QString> decoded_;
};

}  // namespace wave
