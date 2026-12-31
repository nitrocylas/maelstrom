#include <catch2/catch_test_macros.hpp>

#include "slic3r/Fleet/SpaghettiWatch.hpp"
#include "slic3r/GUI/PrintGuard.hpp"

#include <fstream>
#include <iterator>

using namespace Slic3r::Fleet;
using namespace std::chrono_literals;

namespace {

// Two printers whose cameras and detector do what the test says.
struct House
{
    std::vector<SpaghettiWatch::Printer> printers{{"left", in_state(PrinterState::Printing)}, {"right", in_state(PrinterState::Idle)}};
    double                               seen            = 0; // confidence of the one strand in every picture
    bool                                 camera_works    = true;
    int                                  pictures        = 0;
    int                                  open_cameras    = 0;
    bool                                 link_replaced   = false; // cameras from before see nothing any more
    int                                  loaded          = 0; // detectors alive
    bool                                 detector_exists = true;
    std::vector<SpaghettiSighting>       sightings;
    SpaghettiWatch::Clock::time_point    now{1h};
    SpaghettiWatch                       watch{sources(), [this](const SpaghettiSighting& s) { sightings.push_back(s); }};

    static PrinterStatus in_state(PrinterState state, double progress = 0.2, const char* job = "cover")
    {
        PrinterStatus status;
        status.state    = state;
        status.progress = progress;
        status.job_name = job;
        return status;
    }

    void look(int times = 1)
    {
        for (int i = 0; i < times; ++i) {
            watch.look(now);
            now += SPAGHETTI_PICTURE_INTERVAL;
        }
    }

    SpaghettiWatch::Sources sources()
    {
        return {[this]() { return printers; }, [this](const std::string&) { return std::make_unique<Camera>(*this); },
                [this]() { return detector_exists ? std::make_unique<Finder>(*this) : nullptr; }};
    }

private:
    struct Camera : StillCamera
    {
        House&     house;
        const bool is_new_link;
        explicit Camera(House& h) : house(h), is_new_link(h.link_replaced) { ++house.open_cameras; }
        ~Camera() override { --house.open_cameras; }
        bool take(Picture& picture, std::string& error, const std::atomic<bool>&) override
        {
            ++house.pictures;
            picture = {1, 1, {0, 0, 0}};
            error   = "broken";
            return house.camera_works && is_new_link == house.link_replaced;
        }
    };

    struct Finder : StrandFinder
    {
        House& house;
        explicit Finder(House& h) : house(h) { ++house.loaded; }
        ~Finder() override { --house.loaded; }
        bool find(const Picture&, std::vector<Strand>& strands, std::string&) override
        {
            strands = {{0.1, 0.1, 0.2, 0.2, house.seen}};
            return true;
        }
    };
};

} // namespace

TEST_CASE("Only printers that print are looked at", "[Fleet][SpaghettiWatch]")
{
    House house;
    house.look(3);
    CHECK(house.pictures == 3);
    CHECK(house.open_cameras == 1);
    CHECK(house.watch.state("left") == SpaghettiWatch::State::Watching);
    CHECK(house.watch.state("right") == SpaghettiWatch::State::Waiting);

    house.printers[0].status = House::in_state(PrinterState::Finished, 1);
    house.look();
    CHECK(house.pictures == 3);
    CHECK(house.open_cameras == 0);
    CHECK(house.loaded == 0); // its memory is given back
}

TEST_CASE("Spaghetti is told when it starts and when it is sure", "[Fleet][SpaghettiWatch]")
{
    House house;
    house.look(100);
    CHECK(house.sightings.empty());
    house.seen = 2;
    house.look(200);
    REQUIRE(house.sightings.size() == 2);
    CHECK(house.sightings[0].verdict == SpaghettiVerdict::Suspicious);
    CHECK(house.sightings[1].verdict == SpaghettiVerdict::Failing);
    CHECK(house.sightings[1].job_name == "cover");
    CHECK_FALSE(house.sightings[1].wants_pause); // nobody allowed it
    CHECK_FALSE(house.sightings[1].picture.empty());
}

TEST_CASE("A picture a minute goes into the album", "[Fleet][SpaghettiWatch]")
{
    House             house;
    std::vector<bool> is_new;
    SpaghettiWatch    watch(house.sources(), [](const SpaghettiSighting&) {},
                         [&is_new](const std::string&, const std::string&, bool fresh, const Picture&) { is_new.push_back(fresh); });
    for (int i = 0; i < 12; ++i, house.now += SPAGHETTI_PICTURE_INTERVAL)
        watch.look(house.now);
    CHECK(is_new == std::vector<bool>{false, false}); // the app may have opened in the middle of it
    house.printers[0].status.job_name = "stand";
    watch.look(house.now);
    REQUIRE(is_new.size() == 3);
    CHECK(is_new[2]);
}

TEST_CASE("It only wants to pause when that is allowed and it is sure", "[Fleet][SpaghettiWatch]")
{
    House house;
    house.watch.set_settings("left", {true, 1, true});
    house.look(100);
    house.seen = 2;
    house.look(100);
    REQUIRE(house.sightings.size() == 2);
    CHECK_FALSE(house.sightings[0].wants_pause);
    CHECK(house.sightings[1].wants_pause);
}

TEST_CASE("Ignoring holds for this print and not for the next", "[Fleet][SpaghettiWatch]")
{
    House house;
    house.look(100);
    house.watch.ignore("left");
    house.seen = 2;
    house.look(200);
    CHECK(house.sightings.empty());

    house.seen = 0;
    SECTION("another file") { house.printers[0].status.job_name = "stand"; }
    SECTION("the same file again") { house.printers[0].status.progress = 0; }
    house.look(100);
    house.seen = 3;
    house.look(100);
    CHECK_FALSE(house.sightings.empty());
}

TEST_CASE("A pause or a short time off the network doesn't end the print", "[Fleet][SpaghettiWatch]")
{
    House house;
    house.look(100);
    house.watch.ignore("left");
    house.printers[0].status.state = PrinterState::Paused;
    house.look(5);
    CHECK(house.open_cameras == 0);
    house.printers[0].status = PrinterStatus{}; // offline, without a job name
    house.look(5);
    house.printers[0].status = House::in_state(PrinterState::Printing);
    house.seen = 2;
    house.look(100);
    CHECK(house.sightings.empty()); // still ignored
}

TEST_CASE("A camera that doesn't answer is asked less often", "[Fleet][SpaghettiWatch]")
{
    House house;
    house.camera_works = false;
    house.look(360); // an hour
    CHECK(house.pictures < 20);
    CHECK(house.watch.state("left") == SpaghettiWatch::State::NoPicture);
    house.camera_works = true;
    house.look(31);
    CHECK(house.watch.state("left") == SpaghettiWatch::State::Watching);
}

TEST_CASE("Editing the printer in the middle of a print doesn't end the watch", "[Fleet][SpaghettiWatch]")
{
    House house;
    house.look(3);
    REQUIRE(house.watch.state("left") == SpaghettiWatch::State::Watching);
    house.link_replaced = true;
    house.look(1); // the old camera is gone
    const int asked = house.pictures;
    house.look(3);
    CHECK(house.pictures > asked + 1);
    CHECK(house.watch.state("left") == SpaghettiWatch::State::Watching);
    house.seen = 2;
    house.look(200);
    CHECK_FALSE(house.sightings.empty());
}

TEST_CASE("While a page has the camera open its pictures are used instead", "[Fleet][SpaghettiWatch]")
{
    House             house;
    std::ifstream     file(std::string(TEST_DATA_DIR) + "/spaghetti/grey.jpg", std::ios::binary);
    const std::string jpeg{std::istreambuf_iterator<char>(file), {}};
    REQUIRE_FALSE(jpeg.empty());
    house.camera_works     = false; // taken by the page
    house.look(5);
    CHECK(house.watch.state("left") == SpaghettiWatch::State::NoPicture);
    const int asked = house.pictures;

    for (int i = 0; i < 5; ++i) {
        house.watch.lend("left", jpeg, house.now);
        house.look();
        CHECK(house.watch.state("left") == SpaghettiWatch::State::Watching);
    }
    house.look(2); // the page is a little late, or just closed
    CHECK(house.pictures == asked);
    CHECK(house.open_cameras == 0);

    house.camera_works = true;
    house.look(2);
    CHECK(house.pictures > asked);
    CHECK(house.watch.state("left") == SpaghettiWatch::State::Watching);
}

TEST_CASE("Switched off, nothing is opened", "[Fleet][SpaghettiWatch]")
{
    House house;
    house.watch.set_settings("left", {false, 1, false});
    house.look(5);
    CHECK(house.pictures == 0);
    CHECK(house.loaded == 0);
    CHECK(house.watch.state("left") == SpaghettiWatch::State::Off);
}

TEST_CASE("Without its files the watch says there is nothing to see", "[Fleet][SpaghettiWatch]")
{
    House house;
    house.detector_exists = false;
    house.look(5);
    CHECK(house.pictures == 0);
    CHECK(house.watch.state("left") == SpaghettiWatch::State::NoPicture);
}

TEST_CASE("The watch settings survive being saved", "[Fleet][SpaghettiWatch]")
{
    using namespace Slic3r::GUI;
    const WatchSettings fresh = read_watch_settings("");
    CHECK(fresh.enabled);
    CHECK_FALSE(fresh.pause); // it never touches a print unless he said so
    const WatchSettings back = read_watch_settings(write_watch_settings({false, sensitivity_from_key("high"), true}));
    CHECK_FALSE(back.enabled);
    CHECK(back.pause);
    CHECK(std::string(sensitivity_key(back.sensitivity)) == "high");
    CHECK(sensitivity_from_key("nonsense") == 1);
}
