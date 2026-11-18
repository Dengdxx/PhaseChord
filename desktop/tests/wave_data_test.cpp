#include "wave_data.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <cmath>
#include <cstdio>
#include <cstdlib>

static void require(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "%s\n", message); std::exit(1); }
}

static void write(const QString& path, const QByteArray& contents)
{
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "open fixture");
    require(file.write(contents) == contents.size(), "write fixture");
}

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory");
    const auto csv = directory.filePath("trace.csv");
    const auto result = directory.filePath("result.json");
    QString error;
    // Accept existing bench recordings with CRLF and JSON booleans.
    write(csv, "\xef\xbb\xbflabel,sample,tick,iq,iq_ref,voltage_limited,velocity_ref\r\n"
               "step,0,4294967290,0,1,false,\r\n"
               "step,1,4,0.5,1,true,\r\n"
               "step,3,24,,1,0,\r\n"
               "step,0,100,2,2,1,\r\n"
               "other,0,200,3,3,0,\r\n"
               "step,0,300,4,4,0,\r\n");
    write(result, R"({"info":{"tick_hz":10},"trace_actions":{"step":{"command":"iq 1"}}})");
    auto run = wave::load(directory.path(), error);
    require(run.has_value(), qPrintable(error));
    require(run->captures.size() == 4, "separate repeated captures");
    require(!run->defaultTickHz && run->tickHz == 10, "result info tick_hz");
    const auto& first = run->captures[0];
    require(first.command == "iq 1", "action command");
    const auto points = first.series(wave::Signal::Iq);
    require(points.size() == 4 && points[0].x() == 0 && points[1].x() == 1, "uint32 tick wrap and first zero");
    require(std::isnan(points[2].y()) && std::isnan(points[3].y()) && points[3].x() == 3, "missing samples and values");
    require(first.series(wave::Signal::VelocityRef).isEmpty(), "all missing optional column");
    require(first.series(wave::Signal::Position).isEmpty(), "historical absent optional column");
    require(first.series(wave::Signal::VoltageLimited)[1].y() == 1, "JSON boolean cell");
    require(run->captures[1].occurrence == 2 && run->captures[3].occurrence == 3, "label occurrences");
    require(run->captures[1].series(wave::Signal::Iq)[0].x() == 0, "independent capture origin");
    require(first.duration() == 3, "capture duration");

    QFile::remove(result);
    write(csv, "label,sample,tick,iq\n\"comma, quote \"\" and\nnewline\",0,3,1\n");
    run = wave::load(csv, error);
    require(run.has_value() && run->defaultTickHz && run->tickHz == 170000000, "bare CSV board timebase");
    require(run->captures[0].label == "comma, quote \" and\nnewline", "quoted CSV records");

    write(result, R"({"info":{"tick_hz":20}})");
    write(csv, "label,sample,tick,iq\nstep,0,7,0\nstep,1,27,1\n");
    run = wave::load(csv, error);
    require(run && run->captures[0].duration() == 1, "independent run frequency");
    const auto bare = directory.filePath("copied.csv");
    require(QFile::copy(csv, bare), "copy independent capture");
    const auto independent = wave::load(bare, error);
    require(independent && independent->defaultTickHz, "unrelated CSV must not inherit a neighboring trial clock");
    write(result, R"({"info":{"tick_hz":0}})");
    require(!wave::load(csv, error) && !error.isEmpty(), "invalid metadata timebase");
    write(result, "{");
    require(!wave::load(csv, error), "malformed result file");
    QFile::remove(result);

    write(csv, "label,sample,tick,position,iq\n"
               "move,0,0,0.98,0\nmove,1,10,0.02,1\n"
               "move,2,20,0.97,2\nmove,3,30,0.9,3\n");
    run = wave::load(csv, error);
    require(run.has_value(), qPrintable(error));
    const auto position = run->captures[0].series(wave::Signal::Position);
    require(position.size() == 6 && position[0].y() == 0.98 && std::isnan(position[1].y()) &&
            position[2].y() == 0.02 && std::isnan(position[3].y()) && position[4].y() == 0.97 &&
            position[5].y() == 0.9, "forward and reverse single-turn wrap breaks retain actual samples");
    require(position[1].x() == position[2].x() && position[3].x() == position[4].x(), "wrap markers preserve boundary times");
    require(run->captures[0].series(wave::Signal::Iq).size() == 4 && run->captures[0].times.size() == 4,
            "position wrap leaves other signals and actual sample times intact");

    write(csv, "label,sample,tick,cycle,iq\n"
               "move,0,0,4294967294,0\nmove,1,10,0,1\nmove,2,30,4,2\n"
               "move,3,40,,3\nmove,4,50,8,4\nmove,5,60,10,5\n");
    write(result, R"({"info":{"tick_hz":10},"trace_actions":{"move":{"decimation":2}}})");
    run = wave::load(csv, error);
    require(run.has_value(), qPrintable(error));
    const auto cyclePoints = run->captures[0].series(wave::Signal::Iq);
    require(cyclePoints.size() == 9 && cyclePoints[1].x() == 1 && cyclePoints[1].y() == 1,
            "expected uint32 cycle wrap remains continuous");
    require(std::isnan(cyclePoints[2].y()) && cyclePoints[3].x() == 3 && cyclePoints[3].y() == 2,
            "unexpected cycle spacing breaks line and retains actual tick time");
    require(std::isnan(cyclePoints[4].y()) && std::isnan(cyclePoints[6].y()) && cyclePoints[8].y() == 5,
            "missing cycle breaks both unknown intervals and later samples recover");
    for (const auto& emptyMetadata : {"{}", "{\"info\":{},\"trace_actions\":{}}",
                                      "{\"info\":null,\"trace_actions\":null}"}) {
        write(result, emptyMetadata);
        run = wave::load(csv, error);
        require(run && run->defaultTickHz && run->captures[0].series(wave::Signal::Iq).size() == 6,
                "empty historical metadata uses board timebase without guessing decimation");
    }
    QFile::remove(result);
    run = wave::load(csv, error);
    require(run && run->defaultTickHz && run->captures[0].series(wave::Signal::Iq).size() == 6,
            "bare CSV does not infer cycle spacing");
    write(result, R"({"trace_actions":{"move":{"decimation":2}}})");
    write(csv, "label,sample,tick,iq\nmove,0,0,0\nmove,1,10,1\n");
    run = wave::load(csv, error);
    require(run && run->captures[0].series(wave::Signal::Iq).size() == 2,
            "historical absent cycle column remains readable");
    QFile::remove(result);
    for (const auto& invalid : {
             "label,t_s,iq\nx,0,1\n", "label,sample,tick,iq\nx,0,4294967296,1\n",
             "label,sample,tick,iq\nx,0,0,bad\n", "label,sample,tick,iq\nx,0,0\n",
             "label,sample,tick,iq\n\"x,0,0,1", "label,sample,tick,iq\n",
             "label,sample,tick,iq,iq\nx,0,0,1,2\n",
             "label,sample,tick,iq\nx,0,0,1\nx,1,1,2\nx,1,2,3\n",
             "label,sample,tick,iq\nx,0,0,1\nx,3,1,2\nx,2,2,3\n"}) {
        write(csv, invalid);
        require(!wave::load(csv, error) && !error.isEmpty(), "reject invalid trace");
    }
    require(!wave::load(directory.filePath("missing.csv"), error), "missing file");
    for (int index = 1; index < argc; ++index) {
        const auto actual = wave::load(QString::fromLocal8Bit(argv[index]), error);
        require(actual.has_value(), qPrintable(error));
        require(!actual->captures.isEmpty(), "real trace captures");
    }
    std::puts("wave_data_test passed");
}
