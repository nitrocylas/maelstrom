#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "slic3r/Fleet/PrintWatch.hpp"
#include "slic3r/Fleet/SpaghettiJudge.hpp"

using namespace Slic3r::Fleet;
using namespace std::chrono_literals;

namespace {

PrinterStatus printing(double progress, int layer = 1, double nozzle = 220, double bed = 60)
{
    PrinterStatus status;
    status.state    = PrinterState::Printing;
    status.job_name = "cover_plate1";
    status.progress = progress;
    status.layer    = layer;
    status.nozzles  = {{nozzle, 220}};
    status.bed      = {bed, 60};
    return status;
}

PrinterStatus in_state(PrinterState state)
{
    PrinterStatus status = printing(0.5);
    status.state         = state;
    return status;
}

// Reports the same thing every 30 seconds, as printers do in the background, and returns the last trouble.
struct Story
{
    PrintWatch                    watch;
    PrintWatch::Clock::time_point now{};

    PrintTrouble tell(const PrinterStatus& status, std::chrono::seconds length = 0s)
    {
        PrintTrouble      found = PrintTrouble::None;
        const auto        until = now + length;
        for (;;) {
            const PrintTrouble trouble = watch.next("k2", status, now);
            if (trouble != PrintTrouble::None) {
                CHECK(found == PrintTrouble::None); // never twice
                found = trouble;
            }
            if (now >= until)
                return found;
            now += 30s;
        }
    }
};

} // namespace

TEST_CASE("A print that moves on is left alone", "[Fleet][PrintWatch]")
{
    Story story;
    for (int step = 0; step <= 50; ++step)
        CHECK(story.tell(printing(step / 100.), 35min) == PrintTrouble::None);
}

TEST_CASE("A print that stands still is told once", "[Fleet][PrintWatch]")
{
    Story story;
    story.tell(printing(0.4));
    CHECK(story.tell(printing(0.4), 40min) == PrintTrouble::None);
    CHECK(story.tell(printing(0.4), 10min) == PrintTrouble::NoProgress);
    CHECK(story.tell(printing(0.4), 3h) == PrintTrouble::None);
}

TEST_CASE("New layers count as moving on", "[Fleet][PrintWatch]")
{
    Story story;
    for (int layer = 1; layer < 8; ++layer)
        CHECK(story.tell(printing(0.4, layer), 30min) == PrintTrouble::None);
}

TEST_CASE("Waiting in pause is not standing still", "[Fleet][PrintWatch]")
{
    Story story;
    story.tell(printing(0.4));
    CHECK(story.tell(in_state(PrinterState::Paused), 50min) == PrintTrouble::None);
    CHECK(story.tell(printing(0.5), 40min) == PrintTrouble::None);
}

TEST_CASE("A printer that is gone in the middle of a print is told once", "[Fleet][PrintWatch]")
{
    Story story;
    story.tell(printing(0.4));
    CHECK(story.tell(in_state(PrinterState::Offline), 4min) == PrintTrouble::None); // a router restart
    CHECK(story.tell(in_state(PrinterState::Offline), 4h) == PrintTrouble::LostContact);
    CHECK(story.tell(printing(0.4), 40min) == PrintTrouble::None); // it's back, and gets its time again
}

TEST_CASE("A printer without a print may come and go", "[Fleet][PrintWatch]")
{
    Story story;
    CHECK(story.tell(in_state(PrinterState::Offline), 5h) == PrintTrouble::None);
    story.tell(printing(0.9));
    story.tell(in_state(PrinterState::Finished));
    CHECK(story.tell(in_state(PrinterState::Offline), 5h) == PrintTrouble::None);
}

TEST_CASE("A nozzle or bed that goes cold is told", "[Fleet][PrintWatch]")
{
    Story nozzle;
    nozzle.tell(printing(0.4));
    CHECK(nozzle.tell(printing(0.4, 1, 180), 2min) == PrintTrouble::None);
    CHECK(nozzle.tell(printing(0.4, 1, 150), 3min) == PrintTrouble::HeatLost);

    Story bed;
    bed.tell(printing(0.4), 1min);
    CHECK(bed.tell(printing(0.4, 1, 220, 30), 5min) == PrintTrouble::HeatLost);
}

TEST_CASE("Warming up, dips and changed temperatures are fine", "[Fleet][PrintWatch]")
{
    Story warming;
    CHECK(warming.tell(printing(0, 0, 100, 25), 20min) == PrintTrouble::None);

    Story dips;
    dips.tell(printing(0.4), 1min);
    for (int i = 0; i < 20; ++i) {
        CHECK(dips.tell(printing(0.4, i, 180), 1min) == PrintTrouble::None);
        CHECK(dips.tell(printing(0.4, i), 1min) == PrintTrouble::None);
    }

    Story hotter;
    hotter.tell(printing(0.4), 1min);
    PrinterStatus raised     = printing(0.4);
    raised.nozzles[0].target = 260;
    CHECK(hotter.tell(raised, 10min) == PrintTrouble::None);

    Story parked; // a second nozzle that isn't needed any more
    parked.tell(printing(0.4), 1min);
    PrinterStatus off     = printing(0.4, 1, 40);
    off.nozzles[0].target = 0;
    CHECK(parked.tell(off, 10min) == PrintTrouble::None);
}

TEST_CASE("The next print starts afresh", "[Fleet][PrintWatch]")
{
    Story story;
    story.tell(printing(0.4));
    CHECK(story.tell(printing(0.4), 50min) == PrintTrouble::NoProgress);
    CHECK(story.tell(printing(0.0), 40min) == PrintTrouble::None); // the same file again
    CHECK(story.tell(printing(0.0), 10min) == PrintTrouble::NoProgress);
}

namespace {

SpaghettiVerdict watch(SpaghettiJudge& judge, double seen, int pictures, double sensitivity = 1)
{
    SpaghettiVerdict worst = SpaghettiVerdict::Fine;
    for (int i = 0; i < pictures; ++i)
        worst = std::max(worst, judge.next(seen, sensitivity));
    return worst;
}

} // namespace

TEST_CASE("A clean print is never suspicious", "[Fleet][Spaghetti]")
{
    SpaghettiJudge judge;
    judge.start_print();
    CHECK(watch(judge, 0, 5000) == SpaghettiVerdict::Fine);
}

TEST_CASE("One odd picture isn't spaghetti, a row of them is", "[Fleet][Spaghetti]")
{
    SpaghettiJudge judge;
    judge.start_print();
    watch(judge, 0, 200);
    CHECK(watch(judge, 1.5, 1) == SpaghettiVerdict::Fine);
    CHECK(watch(judge, 0, 30) == SpaghettiVerdict::Fine);
    CHECK(watch(judge, 0.9, 6) == SpaghettiVerdict::Suspicious);
    CHECK(watch(judge, 1.8, 20) == SpaghettiVerdict::Failing);
}

TEST_CASE("The first minutes of a print are not judged", "[Fleet][Spaghetti]")
{
    SpaghettiJudge judge;
    judge.start_print();
    CHECK(watch(judge, 2, 29) == SpaghettiVerdict::Fine);
    CHECK(watch(judge, 2, 1) != SpaghettiVerdict::Fine); // it was there from the start
    judge.start_print();
    CHECK(watch(judge, 2, 29) == SpaghettiVerdict::Fine);
}

TEST_CASE("What always looks odd on a camera is learned", "[Fleet][Spaghetti]")
{
    SpaghettiJudge judge;
    judge.start_print();
    watch(judge, 0.6, 7200); // a cable in the picture, twenty hours of it
    judge.start_print();
    CHECK(watch(judge, 0.6, 500) == SpaghettiVerdict::Fine);
    CHECK(watch(judge, 2.2, 30) == SpaghettiVerdict::Failing);
}

TEST_CASE("Sensitivity moves the line", "[Fleet][Spaghetti]")
{
    SpaghettiJudge careful, relaxed;
    careful.start_print();
    relaxed.start_print();
    watch(careful, 0, 200);
    watch(relaxed, 0, 200);
    CHECK(watch(careful, 0.4, 20, 1.4) != SpaghettiVerdict::Fine);
    CHECK(watch(relaxed, 0.4, 20, 0.7) == SpaghettiVerdict::Fine);
}

TEST_CASE("A print that stays paused is told again every hour", "[Fleet][PrintWatch]")
{
    PrintWatch    watch;
    PrinterStatus stopped = in_state(PrinterState::Paused);
    // K2 2 stood there for nine hours on 2026-12-13 without any error.
    stopped.error_code    = GENERATE("2849", "");

    const PrintWatch::Clock::time_point start{};
    watch.next("k2", printing(0.5), start);
    int told = 0;
    for (auto passed = 0min; passed < 3h + 30min; passed += 1min)
        told += watch.next("k2", stopped, start + passed) == PrintTrouble::StillStopped;
    CHECK(told == 3);

    // Once it prints again it starts from zero.
    CHECK(watch.next("k2", printing(0.5), start + 4h) == PrintTrouble::None);
    CHECK(watch.next("k2", stopped, start + 5h) == PrintTrouble::None);
    CHECK(watch.next("k2", stopped, start + 6h) == PrintTrouble::StillStopped);
}

TEST_CASE("A short pause gets no reminder", "[Fleet][PrintWatch]")
{
    Story story;
    story.tell(printing(0.5));
    CHECK(story.tell(in_state(PrinterState::Paused), 55min) == PrintTrouble::None);
    CHECK(story.tell(printing(0.5)) == PrintTrouble::None);
    CHECK(story.tell(in_state(PrinterState::Paused), 55min) == PrintTrouble::None);
}
