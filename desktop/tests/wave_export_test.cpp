#include "wave_export.hpp"
#include "wave_data.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

static void require(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "%s\n", message); std::exit(1); }
}

static QByteArray read(const QString& path)
{
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "read output file");
    return file.readAll();
}

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    QTemporaryDir parent;
    require(parent.isValid(), "temporary parent directory");
    // Firmware trace-get keys and JSON types, with historical optional fields absent.
    const auto rows = QJsonDocument::fromJson(R"([
        {"ok":true,"tick":4294967290,"cycle":7,"ia":0,"ib":0,"id":0,"iq":0,"iq_ref":0.25,
         "da":0.5,"db":0.5,"dc":0.5,"position":0.98,"velocity":0,"voltage_limited":false},
        {"ok":true,"tick":4,"cycle":8,"iq":"invalid","iq_ref":0.25,"state":null,
         "fault":"unknown","voltage_limited":true,"current_limited":2},
        {"ok":true,"tick":14,"cycle":"invalid","iq":0.2,"iq_ref":0.25,"state":2,
         "fault":0,"voltage_limited":0,"current_limited":1}
    ])").array();
    QString error;
    const QString directory = wave::saveBoardTrace(parent.path(), 10, rows, error);
    require(!directory.isEmpty(), qPrintable(error));
    require(QFileInfo(directory).isAbsolute() && QDir(directory).exists(), "absolute output directory");
    require(QFileInfo(directory).fileName().startsWith("board-trace-"), "readable directory name");
    const auto csv = read(QDir(directory).filePath("trace.csv"));
    require(csv.startsWith("label,sample,tick,cycle,ia,ib,id,iq,iq_ref"), "CLI trace columns");
    const auto metadata = QJsonDocument::fromJson(read(QDir(directory).filePath("result.json"))).object();
    require(metadata.value("info").toObject().value("tick_hz").toDouble() == 10, "actual tick_hz");
    require(metadata.value("source").toString() == "board_trace", "board trace source");
    require(!metadata.value("trigger_command_known").toBool(true), "unknown trigger metadata");
    require(metadata.value("note").toString().contains(QStringLiteral("不能作为两轮相同动作的凭证")), "comparison context");
    require(metadata.value("trace_actions").toObject().value("board_trace_unknown").toObject().value("command").isNull(), "unknown command");
    const auto loaded = wave::load(directory, error);
    require(loaded.has_value(), qPrintable(error));
    require(loaded->captures.size() == 1 && !loaded->defaultTickHz, "roundtrip board timebase");
    const auto& capture = loaded->captures.first();
    require(capture.label == "board_trace_unknown" && capture.command.isEmpty(), "neutral action label");
    const auto iq = capture.series(wave::Signal::Iq);
    require(iq.size() == 3 && iq[0].x() == 0 && iq[1].x() == 1 && iq[2].x() == 2, "tick wrap roundtrip");
    require(std::isnan(iq[1].y()) && iq[2].y() == 0.2, "invalid optional value remains missing");
    const auto state = capture.series(wave::Signal::State);
    require(std::isnan(state[0].y()) && std::isnan(state[1].y()) && state[2].y() == 2, "missing state remains missing");
    const auto fault = capture.series(wave::Signal::Fault);
    require(std::isnan(fault[0].y()) && std::isnan(fault[1].y()) && fault[2].y() == 0, "invalid fault remains missing");
    require(capture.series(wave::Signal::VelocityRef).isEmpty(), "historical optional field");
    const auto flags = capture.series(wave::Signal::CurrentLimited);
    require(std::isnan(flags[0].y()) && std::isnan(flags[1].y()) && flags[2].y() == 1, "invalid flag remains missing");
    require(capture.series(wave::Signal::VoltageLimited)[1].y() == 1, "boolean flag roundtrip");

    const auto second = wave::saveBoardTrace(parent.path(), 10, rows, error);
    require(!second.isEmpty() && second != directory, "unique recording directories");
    require(read(QDir(directory).filePath("trace.csv")) == csv, "prior capture preserved");
    const auto children = QDir(parent.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const double badTick : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::quiet_NaN()}) {
        require(wave::saveBoardTrace(parent.path(), badTick, rows, error).isEmpty() && !error.isEmpty(), "reject bad timebase");
    }
    for (const auto& badRows : {QJsonArray{}, QJsonArray{QJsonValue::Null},
             QJsonArray{QJsonObject{{"tick", -1}}}, QJsonArray{QJsonObject{{"tick", 4294967296.0}}},
             QJsonArray{QJsonObject{{"tick", 1.5}}}, QJsonArray{QJsonObject{{"tick", 1}, {"ok", false}}}}) {
        require(wave::saveBoardTrace(parent.path(), 10, badRows, error).isEmpty() && !error.isEmpty(), "reject invalid sample");
    }
    require(QDir(parent.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot) == children, "failed exports leave no directories");
    require(wave::saveBoardTrace(parent.filePath("absent"), 10, rows, error).isEmpty(), "parent must exist");
    require(wave::saveBoardTrace(QDir(directory).filePath("trace.csv"), 10, rows, error).isEmpty(), "parent must be directory");
    require(read(QDir(directory).filePath("trace.csv")) == csv, "failed exports preserve prior data");
    std::puts("wave_export_test passed");
}
