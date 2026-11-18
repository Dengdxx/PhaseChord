#include <QDataStream>
#include <QRegularExpression>
#include <QtEndian>
#include <cmath>

#include "cli.hpp"

namespace bench {
namespace {
struct Field {
  const char* group;
  const char* key;
  char kind;
};
constexpr Field fields[] = {
    {"board", "pwm_hz", 'I'},
    {"board", "deadtime_ns", 'I'},
    {"board", "deadline_margin_ns", 'I'},
    {"board", "sample_fraction", 'f'},
    {"board", "min_duty", 'f'},
    {"assembly", "pll_filter_hz", 'f'},
    {"assembly", "angle_delay_us", 'f'},
    {"motor", "pole_pairs", 'I'},
    {"assembly", "direction", 'i'},
    {"assembly", "electrical_offset_rad", 'f'},
    {"motor", "phase_resistance_ohm", 'f'},
    {"motor", "phase_inductance_h", 'f'},
    {"motor", "current_bandwidth_hz", 'f'},
    {"motor", "torque_constant_nm_per_a", 'f'},
    {"motor", "current_limit_a", 'f'},
    {"motor", "trip_current_a", 'f'},
    {"board", "bus_voltage_v", 'f'},
    {"assembly", "position_kp", 'f'},
    {"assembly", "position_ki", 'f'},
    {"assembly", "position_kd", 'f'},
    {"assembly", "position_integral_limit_nm", 'f'},
    {"assembly", "torque_limit_nm", 'f'},
    {"assembly", "velocity_limit_turns_s", 'f'},
    {"motor", "stop_ramp_a_s", 'f'},
    {"board", "command_timeout_ms", 'I'},
    {"assembly", "commutation_calibrated", 'I'},
    {"board", "offset_a", 'f'},
    {"board", "offset_b", 'f'},
    {"board", "offset_c", 'f'},
    {"board", "gain_a", 'f'},
    {"board", "gain_b", 'f'},
    {"board", "gain_c", 'f'},
    {"board", "current_zero_valid_mask", 'I'},
    {"motor", "calibration_voltage_v", 'f'},
    {"motor", "calibration_current_a", 'f'},
    {"assembly", "calibration_speed_turns_s", 'f'},
    {"assembly", "calibration_settle_s", 'f'},
    {"board", "deadtime_comp_v", 'f'},
    {"board", "deadtime_blend_a", 'f'},
    {"assembly", "encoder_correction_enabled", 'I'},
    {"assembly", "cogging_enabled", 'I'},
    {"assembly", "encoder_correction_scale_turns", 'f'},
    {"assembly", "cogging_scale_a", 'f'},
    {"board", "can_node_id", 'I'},
    {"board", "adc_min_counts", 'I'},
    {"board", "adc_max_counts", 'I'},
    {"motor", "calibration_resistance_max_beta_ratio", 'f'},
    {"motor", "calibration_resistance_target_a", 'f'},
    {"assembly", "trajectory_velocity_turns_s", 'f'},
    {"assembly", "trajectory_accel_turns_s2", 'f'},
    {"assembly", "following_position_turns", 'f'},
    {"assembly", "following_velocity_turns_s", 'f'},
    {"assembly", "following_timeout_ms", 'I'},
    {"assembly", "soft_min_turns", 'f'},
    {"assembly", "soft_max_turns", 'f'},
    {"assembly", "soft_velocity_turns_s", 'f'},
    {"motor", "iq_slew_a_s", 'f'},
    {"motor", "resistance_feedforward_enabled", 'I'},
    {"motor", "inductance_feedforward_enabled", 'I'},
    {"motor", "back_emf_feedforward_enabled", 'I'},
    {"assembly", "inertia_kg_m2", 'f'},
    {"assembly", "friction_positive_nm", 'f'},
    {"assembly", "friction_negative_nm", 'f'},
    {"assembly", "friction_blend_turns_s", 'f'},
};
constexpr int tableSize = 256, headerSize = 20;
constexpr int recordSize = headerSize + 4 * std::size(fields) + 3 * tableSize;
const QStringList tables{"encoder_correction", "cogging"};
void checkUid(const QString& uid) {
  static const QRegularExpression valid("^[0-9a-f]{24}$");
  if (!valid.match(uid).hasMatch()) {
    fail("Expected a 24-digit board UID");
  }
}
quint32 crc(const QByteArray& bytes) {
  quint32 result = 0xffffffff;
  for (int i = 0; i < bytes.size(); ++i) {
    if (i >= 16 && i < headerSize) {
      continue;
    }
    result ^= quint8(bytes[i]);
    for (int bit = 0; bit < 8; ++bit) {
      result = (result >> 1) ^ ((result & 1) ? 0xedb88320U : 0);
    }
  }
  return ~result;
}
void configure(QDataStream& s) {
  s.setByteOrder(QDataStream::LittleEndian);
  s.setFloatingPointPrecision(QDataStream::SinglePrecision);
}
qint64 integer(QJsonValue v, const QString& name, qint64 min, qint64 max) {
  const double n = number(v, name, double(min), double(max));
  if (n != std::trunc(n)) {
    fail("Expected integer: " + name);
  }
  return qint64(n);
}
QByteArray encode(const Row& snap) {
  checkUid(snap["board_uid"].toString());
  if (snap["config_version"] != 2) {
    fail("Unsupported configuration version");
  }
  const Row params = snap["parameters"].toObject(), arrays = snap["tables"].toObject();
  QMap<QString, int> counts;
  QByteArray bytes;
  QDataStream s(&bytes, QIODevice::WriteOnly);
  configure(s);
  s.writeRawData("KCFG", 4);
  s << quint32(2) << quint32(recordSize - headerSize) << quint32(0) << quint32(0);
  for (const auto& field : fields) {
    ++counts[field.group];
    const auto v = params[field.group].toObject().value(field.key);
    if (field.kind == 'I') {
      s << quint32(integer(v, field.key, 0, UINT32_MAX));
    } else if (field.kind == 'i') {
      s << qint32(integer(v, field.key, INT32_MIN, INT32_MAX));
    } else {
      s << float(number(v, field.key, -std::numeric_limits<float>::max(), std::numeric_limits<float>::max()));
    }
  }
  if (params.size() != counts.size() || arrays.size() != tables.size()) {
    fail("Unexpected configuration groups or tables");
  }
  for (auto it = counts.begin(); it != counts.end(); ++it) {
    if (params[it.key()].toObject().size() != it.value()) {
      fail("Unexpected parameters: " + it.key());
    }
  }
  for (const auto& name : tables) {
    const auto values = arrays[name].toArray();
    if (values.size() != tableSize) {
      fail("Expected 256 entries in " + name);
    }
    for (const auto& v : values) {
      if (name == tables.first()) {
        s << qint8(integer(v, name, -128, 127));
      } else {
        s << qint16(integer(v, name, -32768, 32767));
      }
    }
  }
  qToLittleEndian(crc(bytes), bytes.data() + 16);
  return bytes;
}
Row decode(const QByteArray& bytes, const QString& uid, QJsonValue motor = {}, QJsonValue assembly = {}) {
  checkUid(uid);
  if (bytes.size() != recordSize || !bytes.startsWith("KCFG") ||
      qFromLittleEndian<quint32>(bytes.data() + 4) != 2 ||
      qFromLittleEndian<quint32>(bytes.data() + 8) != recordSize - headerSize ||
      qFromLittleEndian<quint32>(bytes.data() + 16) != crc(bytes)) {
    fail("Invalid v2 configuration record length, header or CRC");
  }
  QDataStream s(bytes);
  configure(s);
  s.skipRawData(headerSize);
  QMap<QString, Row> groups;
  for (const auto& field : fields) {
    double n;
    if (field.kind == 'I') {
      quint32 v;
      s >> v;
      n = v;
    } else if (field.kind == 'i') {
      qint32 v;
      s >> v;
      n = v;
    } else {
      float v;
      s >> v;
      n = v;
    }
    if (!std::isfinite(n)) {
      fail("Invalid field: " + QString(field.key));
    }
    groups[field.group][field.key] = n;
  }
  Row p, t;
  for (auto it = groups.begin(); it != groups.end(); ++it) {
    p[it.key()] = it.value();
  }
  for (const auto& name : tables) {
    QJsonArray a;
    for (int i = 0; i < tableSize; ++i) {
      if (name == tables.first()) {
        qint8 v;
        s >> v;
        a.append(v);
      } else {
        qint16 v;
        s >> v;
        a.append(v);
      }
    }
    t[name] = a;
  }
  return {{"config_version", 2},  {"board_uid", uid}, {"motor", motor},
          {"assembly", assembly}, {"parameters", p},  {"tables", t}};
}
Row loadSnapshot(const QString& file) {
  const auto s = loadJson(file);
  return decode(encode(s), s["board_uid"].toString(), s["motor"], s["assembly"]);
}
Row diff(const Row& a, const Row& b) {
  Row metadata, p, t;
  for (QString k : {"board_uid", "motor", "assembly"}) {
    if (a[k] != b[k]) {
      metadata[k] = QJsonArray{a[k], b[k]};
    }
  }
  for (const auto& g : a["parameters"].toObject().keys()) {
    Row changes;
    for (const auto& k : a["parameters"][g].toObject().keys()) {
      if (a["parameters"][g][k] != b["parameters"][g][k]) {
        changes[k] = QJsonArray{a["parameters"][g][k], b["parameters"][g][k]};
      }
    }
    p[g] = changes;
  }
  for (const auto& name : tables) {
    QJsonArray changes;
    for (int i = 0; i < tableSize; ++i) {
      auto l = a["tables"][name][i], r = b["tables"][name][i];
      if (l != r) {
        changes.append(Row{{"index", i}, {"old", l}, {"new", r}});
      }
    }
    t[name] = changes;
  }
  return {{"metadata", metadata}, {"parameters", p}, {"tables", t}};
}
Row call(Console& port, const QString& cmd) {
  auto reply = port.exchange(cmd);
  if (!reply["ok"].toBool()) {
    fail(cmd + ": " + reply["error"].toString("rejected"));
  }
  return reply;
}
struct Record {
  QByteArray bytes;
  qint64 revision;
  int chunk;
};
Record readRecord(Console& port, QString cmd = "snapshot") {
  const auto meta = call(port, "cfg " + cmd);
  if (meta["version"] != 2 || meta["size"] != recordSize) {
    fail("Unsupported configuration record");
  }
  Record r{
      {}, integer(meta["revision"], "revision", 0, UINT32_MAX), int(integer(meta["chunk"], "chunk", 1, 48))};
  static const QRegularExpression hex("^[0-9a-f]+$");
  for (int i = 0; i < recordSize; i += r.chunk) {
    const auto data = call(port, "cfg read " + QString::number(i));
    const auto part = data["data"].toString();
    if (data["offset"] != i || part.size() != 2 * std::min(r.chunk, recordSize - i) ||
        !hex.match(part).hasMatch()) {
      fail("Invalid configuration chunk at " + QString::number(i));
    }
    r.bytes += QByteArray::fromHex(part.toLatin1());
  }
  return r;
}
void apply(Console& port, const Record& active, const QByteArray& bytes) {
  call(port, "cfg begin " + QString::number(active.revision));
  bool applyRequested = false;
  try {
    for (int i = 0; i < bytes.size(); i += active.chunk) {
      call(port,
           QString("cfg write %1 %2").arg(i).arg(QString::fromLatin1(bytes.mid(i, active.chunk).toHex())));
    }
    applyRequested = true;
    call(port, "cfg apply");
  } catch (const std::exception& error) {
    try {
      call(port, "cfg abort");
    } catch (const std::exception&) {
    }
    if (applyRequested) {
      fail(QString::fromUtf8(error.what()) + "; RAM state unverified. Read a fresh backup before saving.");
    }
    throw;
  }
  try {
    if (readRecord(port).bytes != bytes) {
      fail("RAM readback mismatch");
    }
  } catch (const std::exception& error) {
    fail(QString::fromUtf8(error.what()) +
         "; RAM application unverified. Read a fresh backup before saving.");
  }
}
}  // namespace
int runConfig(const Arguments& args, Console& port) {
  auto meta = [&](QString key) { return args.has(key) ? QJsonValue(args.get(key)) : QJsonValue::Null; };
  if (args.action == "diff") {
    printJson(diff(loadSnapshot(args.positional[0]), loadSnapshot(args.positional[1])));
    return 0;
  }
  const bool swap = args.action == "swap", write = args.has("apply");
  if (swap && write) {
    args.require("backup");
  }
  if (args.has("pole-pairs") && args.has("motor-from")) {
    throw UsageError("Choose --pole-pairs or --motor-from");
  }
  Row replacement, source;
  if (args.action == "restore") {
    replacement = loadSnapshot(args.positional.first());
  }
  if (args.has("motor-from")) {
    source = loadSnapshot(args.require("motor-from"));
  }
  int poles = 0;
  if (args.has("pole-pairs")) {
    poles = int(integer(args.numeric("pole-pairs", 1, 256), "pole-pairs", 1, 256));
  }
  port.open(args.require("port"));
  const QString uid = call(port, "info")["board_uid"].toString();
  checkUid(uid);
  if (args.action == "restore" && replacement["board_uid"] != uid) {
    fail("Backup belongs to a different board");
  }
  if (swap) {
    replacement = decode(readRecord(port, "defaults").bytes, uid, meta("motor"), meta("assembly"));
  }
  const auto active = readRecord(port);
  auto current = decode(active.bytes, uid, meta(swap ? "previous-motor" : "motor"),
                        meta(swap ? "previous-assembly" : "assembly"));
  if (args.action == "backup") {
    writeJson(args.positional.first(), current, true);
    printJson({{"backup", args.positional.first()}, {"board_uid", uid}});
    return 0;
  }
  if (swap) {
    auto params = replacement["parameters"].toObject(), motor = params["motor"].toObject();
    params["board"] = current.value("parameters").toObject().value("board");
    if (!source.isEmpty()) {
      for (QString k :
           {"pole_pairs", "phase_resistance_ohm", "phase_inductance_h", "torque_constant_nm_per_a"}) {
        motor[k] = source.value("parameters").toObject().value("motor").toObject().value(k);
      }
      if (!args.has("motor")) {
        replacement["motor"] = source["motor"];
      }
    } else if (poles) {
      motor["pole_pairs"] = poles;
    }
    params["motor"] = motor;
    replacement["parameters"] = params;
  }
  Row result{{"action", args.action},
             {"applied", false},
             {"board_uid", uid},
             {"changes", diff(current, replacement)}};
  if (swap) {
    result["supply_note"] = "Retain bus_voltage_v only while the bench supply is unchanged.";
  }
  if (write) {
    auto bytes = encode(replacement);
    if (swap) {
      writeJson(args.get("backup"), current, true);
      result["backup"] = args.get("backup");
    }
    apply(port, active, bytes);
    result["applied"] = true;
    result["readback_verified"] = true;
    result["saved"] = false;
    if (swap) {
      result["next"] = "Run save in IDLE before powering down for the motor swap.";
    }
  }
  printJson(result);
  return 0;
}
}  // namespace bench
