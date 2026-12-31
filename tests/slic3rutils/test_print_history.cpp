#include <catch2/catch_test_macros.hpp>

#include <iterator>
#include <string>

#ifdef _WIN32
#include <share.h>
#include <stdio.h>
#endif

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include "slic3r/GUI/PrintHistory.hpp"

using namespace Slic3r::Fleet;
using namespace Slic3r::GUI;

namespace {

constexpr const char* COVER  = "C:\\Covers\\flamingo.3mf";
constexpr std::time_t BEGIN  = 1765500000;
constexpr std::time_t MINUTE = 60;

PrintRun cover_on(const std::string& printer, std::time_t started = BEGIN)
{
    PrintRun run;
    run.project      = COVER;
    run.title        = "flamingo";
    run.printer      = printer;
    run.printer_name = "K2 " + printer;
    run.started      = started;
    return run;
}

PrinterStatus says(PrinterState state, double progress = 0, const std::string& job = "flamingo.gcode")
{
    PrinterStatus status;
    status.state    = state;
    status.progress = progress;
    status.job_name = job;
    return status;
}

PrintRun latest(const PrintHistory& history) { return history.of_project(COVER, 1).at(0); }

} // namespace

TEST_CASE("A print that finishes is in the history as done", "[Fleet][PrintHistory]")
{
    PrintHistory history;
    history.start(cover_on("left"));
    CHECK(latest(history).end == RunEnd::Printing);
    CHECK(history.observe("left", says(PrinterState::Preparing), BEGIN + MINUTE));
    CHECK(history.observe("left", says(PrinterState::Printing, 0.5), BEGIN + 60 * MINUTE));
    CHECK_FALSE(history.observe("left", says(PrinterState::Printing, 0.51), BEGIN + 61 * MINUTE)); // not at every percent
    CHECK(history.observe("left", says(PrinterState::Finished, 1), BEGIN + 120 * MINUTE));
    CHECK(latest(history).end == RunEnd::Done);
    CHECK(latest(history).ended == BEGIN + 120 * MINUTE);
    // What the printer does next has nothing to do with it.
    CHECK_FALSE(history.observe("left", says(PrinterState::Printing, 0.1, "bunny.gcode"), BEGIN + 130 * MINUTE));
    CHECK(latest(history).end == RunEnd::Done);
}

TEST_CASE("A cancelled print keeps how far it got", "[Fleet][PrintHistory]")
{
    PrintHistory history;
    history.start(cover_on("left"));
    history.observe("left", says(PrinterState::Printing, 0.12), BEGIN + 20 * MINUTE);
    PrinterStatus idle     = says(PrinterState::Idle, 0);
    idle.last_print_failed = true;
    CHECK(history.observe("left", idle, BEGIN + 30 * MINUTE));
    CHECK(latest(history).end == RunEnd::Stopped);
    CHECK(latest(history).progress == 0.12);
}

TEST_CASE("The end of the last print is not the end of this one", "[Fleet][PrintHistory]")
{
    // The same file twice in a row: at first the printer still says it has finished it.
    PrintHistory history;
    history.start(cover_on("left"));
    CHECK_FALSE(history.observe("left", says(PrinterState::Finished, 1), BEGIN + MINUTE));
    CHECK(latest(history).end == RunEnd::Printing);

    SECTION("it goes on once the printer is at it") { CHECK(history.observe("left", says(PrinterState::Printing, 0.01), BEGIN + 5 * MINUTE)); }
    SECTION("it never started")
    {
        CHECK(history.observe("left", says(PrinterState::Idle, 0, ""), BEGIN + 20 * MINUTE));
        CHECK(latest(history).end == RunEnd::Stopped);
    }
}

TEST_CASE("A printer that can't be reached hasn't stopped", "[Fleet][PrintHistory]")
{
    PrintHistory history;
    history.start(cover_on("left"));
    history.observe("left", says(PrinterState::Printing, 0.4), BEGIN + 10 * MINUTE);
    for (const PrinterState state : {PrinterState::Offline, PrinterState::Busy, PrinterState::NeedsAuth})
        CHECK_FALSE(history.observe("left", says(state, 0, ""), BEGIN + 60 * MINUTE));
    CHECK_FALSE(history.observe("right", says(PrinterState::Idle), BEGIN + 60 * MINUTE));
    CHECK(latest(history).end == RunEnd::Printing);
}

TEST_CASE("A new job ends the one before it", "[Fleet][PrintHistory]")
{
    PrintHistory history;
    history.start(cover_on("left"));
    history.observe("left", says(PrinterState::Printing, 0.99), BEGIN + 100 * MINUTE);
    history.start(cover_on("left", BEGIN + 110 * MINUTE));
    const auto runs = history.of_project("c:/covers/Flamingo.3mf", 10);
    REQUIRE(runs.size() == 2);
    CHECK(runs[0].end == RunEnd::Printing);
    CHECK(runs[1].end == RunEnd::Done);
}

TEST_CASE("Prints of other projects and of unsaved ones stay out", "[Fleet][PrintHistory]")
{
    PrintHistory history;
    PrintRun     unsaved = cover_on("left");
    unsaved.project.clear();
    history.start(unsaved);
    CHECK(history.of_project("", 10).empty());
    CHECK(history.of_project(COVER, 10).empty());
}

TEST_CASE("The print history is still there after a restart", "[Fleet][PrintHistory]")
{
    const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("history_%%%%%%.json");
    std::string                   error;
    PrintHistory                  history;
    CHECK(history.load(path.string(), error));
    history.start(cover_on("left"));
    history.observe("left", says(PrinterState::Printing, 0.4), BEGIN + 10 * MINUTE);
    REQUIRE(history.save(path.string(), error));
    REQUIRE(history.save(path.string(), error)); // also over an older one

    PrintHistory later;
    REQUIRE(later.load(path.string(), error));
    CHECK(latest(later).progress == 0.4);
    CHECK(latest(later).printer_name == "K2 left");
    // It finished while the app was closed.
    CHECK(later.observe("left", says(PrinterState::Finished, 1), BEGIN + 600 * MINUTE));
    CHECK(latest(later).end == RunEnd::Done);

    {
        boost::nowide::ofstream broken(path.string().c_str(), std::ios::trunc);
        broken << "[{\"project\":";
    }
    CHECK_FALSE(later.load(path.string(), error));
    CHECK(later.of_project(COVER, 1).empty());
    boost::filesystem::remove(path);
}

TEST_CASE("What a print took is handed out once, by how far it got", "[Fleet][PrintHistory]")
{
    PrintHistory history;
    PrintRun     run = cover_on("left");
    run.filaments    = {{"PLA", "#101010", 80, "black"}, {"PLA", "#FFFFFF", 20, ""}};
    history.start(run);
    history.observe("left", says(PrinterState::Printing, 0.5), BEGIN + MINUTE);
    CHECK(history.take_uncounted().empty()); // still going
    history.observe("left", says(PrinterState::Idle), BEGIN + 2 * MINUTE);
    const std::vector<SpoolUse> used = history.take_uncounted();
    REQUIRE(used.size() == 1);
    CHECK(used[0].spool == "black");
    CHECK(used[0].grams > 39.9);
    CHECK(used[0].grams < 40.1);
    CHECK(history.take_uncounted().empty());

    const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
    std::string                   error;
    REQUIRE(history.save(path.string(), error));
    PrintHistory again;
    REQUIRE(again.load(path.string(), error));
    CHECK(again.take_uncounted().empty()); // not a second time after a restart either
    CHECK(latest(again).filaments.size() == 2);
    boost::filesystem::remove(path);
}

TEST_CASE("A failed print is compared with one that worked", "[Fleet][PrintHistory]")
{
    PrintHistory history;
    const auto   print = [&history](const std::string& id, const std::string& printer, std::time_t when, bool worked) {
        PrintRun run = cover_on(printer, when);
        run.id       = id;
        run.notes    = {{"z_hop", worked ? "0.9" : "0.4"}};
        history.start(run);
        history.observe(printer, says(PrinterState::Printing, 0.3), when + MINUTE);
        history.observe(printer, worked ? says(PrinterState::Finished, 1) : says(PrinterState::Idle), when + 2 * MINUTE);
    };
    print("failed", "left", BEGIN, false);
    CHECK_FALSE(history.counterpart("failed"));
    print("elsewhere", "right", BEGIN + 10 * MINUTE, true);
    REQUIRE(history.counterpart("failed"));
    CHECK(history.counterpart("failed")->id == "elsewhere");
    print("here", "left", BEGIN + 20 * MINUTE, true);
    CHECK(history.counterpart("failed")->id == "here");
    CHECK(history.counterpart("here")->id == "failed");

    // It finished, but he saw that it came out wrong.
    REQUIRE(history.judge("here", true, "corner lifted"));
    CHECK(history.counterpart("failed")->id == "elsewhere");
    CHECK(history.find("here")->remark == "corner lifted");
    CHECK_FALSE(history.judge("never printed", true, ""));
}

TEST_CASE("A print history that can't be read is kept and not written over", "[Fleet][PrintHistory]")
{
    const boost::filesystem::path folder = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("history-%%%%%%");
    boost::filesystem::create_directories(folder);
    const std::string file = (folder / "history.json").string(), damaged = file + ".damaged";
    const auto        text_of = [](const std::string& path) {
        boost::nowide::ifstream in(path.c_str(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    boost::nowide::ofstream(file.c_str(), std::ios::binary) << "[{broken";

    PrintLog(file).start(cover_on("left"));
    CHECK(text_of(damaged) == "[{broken");
    CHECK(PrintLog(file).latest(10).size() == 1);

    // The first one is still there, so the next has to go somewhere else.
    boost::nowide::ofstream(file.c_str(), std::ios::binary | std::ios::trunc) << "broken again";
    PrintLog(file).start(cover_on("left"));
    CHECK(text_of(damaged) == "[{broken");
    CHECK(text_of(damaged + ".2") == "broken again");
    boost::filesystem::remove_all(folder);
}

#ifdef _WIN32
TEST_CASE("A print history another program holds is read later and nothing gets lost", "[Fleet][PrintHistory]")
{
    const boost::filesystem::path folder = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("history-%%%%%%");
    boost::filesystem::create_directories(folder);
    const std::string file = (folder / "history.json").string();
    PrintLog(file).start(cover_on("left"));

    FILE* backup = ::_fsopen(file.c_str(), "rb", _SH_DENYRW);
    REQUIRE(backup != nullptr);
    PrintLog log(file);
    CHECK(log.take_error().find("Close other programs") != std::string::npos);
    CHECK(log.take_error().empty()); // told once
    log.start(cover_on("right", BEGIN + MINUTE));
    CHECK(log.latest(10).size() == 1);
    ::fclose(backup);
    log.start(cover_on("right", BEGIN + 2 * MINUTE));

    CHECK(log.latest(10).size() == 3);
    CHECK(PrintLog(file).latest(10).size() == 3);
    CHECK_FALSE(boost::filesystem::exists(file + ".damaged"));
    boost::filesystem::remove_all(folder);
}
#endif
