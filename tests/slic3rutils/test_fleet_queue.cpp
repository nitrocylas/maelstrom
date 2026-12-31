#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <ctime>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include "slic3r/GUI/FleetQueue.hpp"
#include "test_utils.hpp"

namespace fs = boost::filesystem;
using namespace Slic3r::Fleet;
using namespace Slic3r::GUI;

namespace {

constexpr const char* PRESET   = "Creality K2 Plus 0.4 nozzle";
constexpr std::time_t TWO_DAYS = 2 * 24 * 60 * 60;
constexpr const char* STRAY_ID = "0f8fad5b-d9cb-469f-a165-70867728950e";

void write_text(const fs::path& path, const std::string& text) { std::ofstream(path.string(), std::ios::binary) << text; }

std::string read_text(const fs::path& path)
{
    std::ifstream file(path.string(), std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// A folder like <data_dir>/fleet, and one that sliced files come from.
struct QueueFolders
{
    ScopedTemporaryDir dir;
    fs::path           slices = dir.path() / "slices";
    fs::path           folder = dir.path() / "fleet";

    QueueFolders() { fs::create_directories(slices); }

    std::string slice(const std::string& title) const
    {
        const fs::path path = slices / (title + ".gcode");
        write_text(path, "G28 ; " + title);
        return path.string();
    }
    fs::path list() const { return folder / "queue.json"; }
};

QueuedJob make_job(const std::string& printer, const std::string& title)
{
    QueuedJob job;
    job.printer        = printer;
    job.printer_preset = PRESET;
    job.title          = title;
    return job;
}

void add_jobs(FleetQueue& queue, const QueueFolders& folders, const std::string& printer, const std::vector<std::string>& titles)
{
    for (const std::string& title : titles) {
        std::string error;
        REQUIRE(queue.add(make_job(printer, title), folders.slice(title), error));
        REQUIRE(error.empty());
    }
}

std::vector<std::string> titles(const FleetQueue& queue, const std::string& printer)
{
    std::vector<std::string> found;
    for (const QueuedJob& job : queue.jobs(printer))
        found.push_back(job.title);
    return found;
}

using Titles = std::vector<std::string>;

constexpr int ONE_HOUR = 60 * 60;

PrinterStatus working_on(const std::string& title, PrinterState state, int layer = 0)
{
    PrinterStatus status;
    status.state    = state;
    status.job_name = title;
    status.layer    = layer;
    return status;
}

} // namespace

TEST_CASE("A queue that was never saved is empty", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    std::string        error;
    CHECK(queue.load(error));
    CHECK(error.empty());
    CHECK(queue.jobs("k2").empty());
}

TEST_CASE("Queued jobs survive a restart with everything a start needs", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    std::string        error;

    QueuedJob job              = make_job("p1s", "cover_back");
    job.plate                  = 3;
    job.is_3mf                 = true;
    job.level_bed              = false;
    job.project_filament_count = 4;
    job.seconds                = 7500;
    job.grams                  = 61.5;
    job.waste_grams            = 4.25;
    job.filament_changes       = 12;
    job.blind                  = true;
    job.bed_type               = "Textured PEI Plate";
    ProjectFilament filament;
    filament.index    = 2;
    filament.material = "PLA";
    filament.color    = "#101010";
    filament.grams    = 61.5;
    FilamentSlot slot;
    slot.unit     = 255;
    slot.index    = 1;
    slot.label    = "Ext";
    slot.loaded   = true;
    slot.external = true;
    slot.material = "PLA";
    slot.name     = "PLA Basic";
    slot.color    = "#0B0B0B";
    job.filaments   = {filament};
    job.assignments = {{filament, slot}};

    const std::string sliced = folders.slice("cover_back");
    {
        FleetQueue queue(folders.folder.string());
        REQUIRE(queue.add(job, sliced, error));
        CHECK_FALSE(fs::exists(sliced)); // moved, not copied
    }

    FleetQueue queue(folders.folder.string());
    REQUIRE(queue.load(error));
    const std::vector<QueuedJob> jobs = queue.jobs("p1s");
    REQUIRE(jobs.size() == 1);
    const QueuedJob& back = jobs.front();
    CHECK_FALSE(back.id.empty());
    CHECK(back.printer_preset == PRESET);
    CHECK(back.title == "cover_back");
    CHECK(back.plate == 3);
    CHECK(back.is_3mf);
    CHECK_FALSE(back.level_bed);
    CHECK(back.project_filament_count == 4);
    CHECK(back.seconds == 7500);
    CHECK(back.grams == 61.5);
    CHECK(back.waste_grams == 4.25);
    CHECK(back.filament_changes == 12);
    CHECK(back.blind);
    CHECK(back.bed_type == "Textured PEI Plate");
    REQUIRE(back.filaments.size() == 1);
    CHECK(back.filaments[0].index == 2);
    CHECK(back.filaments[0].grams == 61.5);
    REQUIRE(back.assignments.size() == 1);
    CHECK(back.assignments[0].filament.index == 2);
    CHECK(back.assignments[0].slot.unit == 255);
    CHECK(back.assignments[0].slot.index == 1);
    CHECK(back.assignments[0].slot.loaded);
    CHECK(back.assignments[0].slot.external);
    CHECK(back.assignments[0].slot.color == "#0B0B0B");
    CHECK(read_text(queue.path_of(back)) == "G28 ; cover_back");
    CHECK(queue.problem_with(back, PRESET).empty());
}

TEST_CASE("Jobs can change places without touching another printer's queue", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    std::string        error;
    add_jobs(queue, folders, "k2", {"a"});
    add_jobs(queue, folders, "p1s", {"x", "y"});
    add_jobs(queue, folders, "k2", {"b", "c"});

    REQUIRE(queue.move(queue.jobs("k2")[2].id, 0, error));
    CHECK(titles(queue, "k2") == Titles{"c", "a", "b"});
    CHECK(titles(queue, "p1s") == Titles{"x", "y"});

    REQUIRE(queue.move(queue.jobs("k2")[0].id, 99, error)); // past the end is the end
    CHECK(titles(queue, "k2") == Titles{"a", "b", "c"});
    REQUIRE(queue.move(queue.jobs("k2")[1].id, -1, error));
    CHECK(titles(queue, "k2") == Titles{"b", "a", "c"});

    FleetQueue again(folders.folder.string());
    REQUIRE(again.load(error));
    CHECK(titles(again, "k2") == Titles{"b", "a", "c"});

    CHECK_FALSE(queue.move(STRAY_ID, 0, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("A job that was sent takes its file with it", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    std::string        error;
    add_jobs(queue, folders, "k2", {"a", "b"});
    const QueuedJob   first = queue.jobs("k2").front();
    const std::string file  = queue.path_of(first);
    REQUIRE(fs::exists(file));

    REQUIRE(queue.remove(first.id, error));
    CHECK_FALSE(fs::exists(file));
    CHECK(titles(queue, "k2") == Titles{"b"});
    CHECK(fs::exists(queue.path_of(queue.jobs("k2").front())));
    CHECK(queue.remove(first.id, error)); // already gone is what he wanted
    CHECK(error.empty());
}

TEST_CASE("A removed printer leaves no files behind", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    std::string        error;
    add_jobs(queue, folders, "k2", {"a", "b"});
    add_jobs(queue, folders, "p1s", {"x"});
    const std::string file = queue.path_of(queue.jobs("k2").back());

    REQUIRE(queue.clear("k2", error));
    CHECK(queue.jobs("k2").empty());
    CHECK_FALSE(fs::exists(file));
    CHECK(titles(queue, "p1s") == Titles{"x"});
    CHECK(queue.clear("never queued anything", error));
}

TEST_CASE("A full queue turns the next job away and leaves its file alone", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    for (std::size_t i = 0; i < FleetQueue::MAX_JOBS; ++i)
        add_jobs(queue, folders, "k2", {"job" + std::to_string(i)});

    const std::string sliced = folders.slice("one_too_many");
    std::string       error;
    CHECK_FALSE(queue.add(make_job("k2", "one_too_many"), sliced, error));
    CHECK_FALSE(error.empty());
    CHECK(fs::exists(sliced));
    CHECK(queue.jobs("k2").size() == std::size_t(FleetQueue::MAX_JOBS));
    add_jobs(queue, folders, "p1s", {"another_printer"});
}

TEST_CASE("A job without its sliced file is not queued", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    std::string        error;
    CHECK_FALSE(queue.add(make_job("k2", "ghost"), (folders.slices / "ghost.gcode").string(), error));
    CHECK_FALSE(error.empty());
    CHECK(queue.jobs("k2").empty());
}

TEST_CASE("The queue says why a job can't be printed any more", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    add_jobs(queue, folders, "k2", {"a"});
    const QueuedJob job = queue.jobs("k2").front();
    CHECK(queue.problem_with(job, PRESET).empty());
    CHECK_FALSE(queue.problem_with(job, "Creality K2 Plus 0.6 nozzle").empty());

    fs::remove(queue.path_of(job));
    CHECK_FALSE(queue.problem_with(job, PRESET).empty());
    // It stays listed, so he sees that it won't print.
    std::string error;
    FleetQueue  again(folders.folder.string());
    REQUIRE(again.load(error));
    CHECK(titles(again, "k2") == Titles{"a"});
}

TEST_CASE("A damaged queue is put aside and doesn't block new jobs", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    fs::create_directories(folders.folder);
    std::string damaged;
    SECTION("cut off") { damaged = R"({"version": 1, "jobs": [{"id")"; }
    SECTION("zeros after a power cut") { damaged = std::string(64, char(0)); }
    SECTION("written by a newer version") { damaged = R"({"version": 99, "jobs": []})"; }
    SECTION("an id that points out of the folder")
    {
        damaged = R"({"version": 1, "jobs": [{"id": "../../../../../../../../../../fleet.js", "printer": "k2"}]})";
    }
    write_text(folders.list(), damaged);

    FleetQueue  queue(folders.folder.string());
    std::string error;
    CHECK_FALSE(queue.load(error));
    CHECK_FALSE(error.empty());
    CHECK(read_text(folders.list().string() + ".damaged") == damaged);
    add_jobs(queue, folders, "k2", {"a"});
    CHECK(titles(queue, "k2") == Titles{"a"});
}

TEST_CASE("Two windows share one queue", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         left(folders.folder.string()), right(folders.folder.string());
    add_jobs(left, folders, "k2", {"a"});
    add_jobs(right, folders, "k2", {"b"});
    add_jobs(left, folders, "k2", {"c"});
    CHECK(titles(left, "k2") == Titles{"a", "b", "c"});
}

TEST_CASE("Sliced files a crash left behind are deleted once they are old", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    std::string        error;
    {
        FleetQueue queue(folders.folder.string());
        add_jobs(queue, folders, "k2", {"a"});
        fs::last_write_time(queue.path_of(queue.jobs("k2").front()), std::time(nullptr) - TWO_DAYS);
    }
    const fs::path old_stray = folders.folder / (std::string(STRAY_ID) + ".gcode.3mf");
    const fs::path new_stray = folders.folder / (std::string(STRAY_ID) + ".gcode");
    const fs::path not_ours  = folders.folder / "notes.gcode";
    for (const fs::path& path : {old_stray, new_stray, not_ours})
        write_text(path, "G28");
    fs::last_write_time(old_stray, std::time(nullptr) - TWO_DAYS);
    fs::last_write_time(not_ours, std::time(nullptr) - TWO_DAYS);

    FleetQueue queue(folders.folder.string());
    REQUIRE(queue.load(error));
    CHECK_FALSE(fs::exists(old_stray));
    CHECK(fs::exists(new_stray)); // another window may be queueing it right now
    CHECK(fs::exists(not_ours));
    CHECK(fs::exists(queue.path_of(queue.jobs("k2").front()))); // old, but still waiting
}

TEST_CASE("A job with copies stays until the last one went out", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    std::string        error;
    QueuedJob          job = make_job("k2", "cover");
    job.copies             = 3;
    job.notes              = {{"z_hop", "0.9"}};
    REQUIRE(queue.add(job, folders.slice("cover"), error));
    const QueuedJob waiting = queue.jobs("k2").at(0);
    int             left    = -1;
    REQUIRE(queue.take_copy(waiting.id, left, error));
    CHECK(left == 2);

    FleetQueue again(folders.folder.string());
    REQUIRE(again.load(error));
    REQUIRE(again.jobs("k2").size() == 1);
    CHECK(again.jobs("k2")[0].copies == 2);
    CHECK(again.jobs("k2")[0].notes.at("z_hop") == "0.9");
    REQUIRE(again.take_copy(waiting.id, left, error));
    CHECK(fs::exists(again.path_of(waiting)));
    REQUIRE(again.take_copy(waiting.id, left, error));
    CHECK(left == 0);
    CHECK(again.jobs("k2").empty());
    CHECK_FALSE(fs::exists(again.path_of(waiting)));
}

TEST_CASE("The last copy can come back when it wasn't printed", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    std::string        error;
    add_jobs(queue, folders, "h2c", {"a", "b"});
    const QueuedJob first = queue.jobs("h2c").front();
    int             left  = -1;
    REQUIRE(queue.take_copy(first.id, left, error, true));
    CHECK(left == 0);
    CHECK(titles(queue, "h2c") == Titles{"b"});
    CHECK(fs::exists(queue.path_of(first)));

    REQUIRE(queue.give_back(first, error));
    CHECK(titles(queue, "h2c") == Titles{"a", "b"});
    CHECK(queue.jobs("h2c").front().copies == 1);
    queue.drop_file(first); // it's listed again
    CHECK(fs::exists(queue.path_of(first)));

    REQUIRE(queue.take_copy(first.id, left, error, true));
    queue.drop_file(first);
    CHECK_FALSE(fs::exists(queue.path_of(first)));
    CHECK_FALSE(queue.give_back(first, error));
    CHECK(titles(queue, "h2c") == Titles{"b"});
}

TEST_CASE("One of several copies comes back as one more", "[Fleet][FleetQueue]")
{
    const QueueFolders folders;
    FleetQueue         queue(folders.folder.string());
    std::string        error;
    QueuedJob          job = make_job("h2c", "cover");
    job.copies             = 2;
    REQUIRE(queue.add(job, folders.slice("cover"), error));
    const QueuedJob waiting = queue.jobs("h2c").front();
    int             left    = -1;
    REQUIRE(queue.take_copy(waiting.id, left, error, true));
    CHECK(left == 1);
    REQUIRE(queue.give_back(waiting, error));
    REQUIRE(queue.jobs("h2c").size() == 1);
    CHECK(queue.jobs("h2c").front().copies == 2);
}

TEST_CASE("A job that stops before its first layer is noticed", "[Fleet][FleetQueue]")
{
    using Found = FirstLayerWatch::Found;
    FirstLayerWatch watch("cover", ONE_HOUR);
    CHECK(watch.observe(working_on("last one", PrinterState::Finished, 485), 0) == Found::Waiting); // from before the start
    CHECK(watch.observe(working_on("cover", PrinterState::Preparing, 485), 5) == Found::Waiting);  // the layer is a leftover
    CHECK(watch.observe(working_on("cover", PrinterState::Printing), 10) == Found::Waiting);
    CHECK(watch.observe(working_on("cover", PrinterState::Paused), 70) == Found::Waiting);
    CHECK(watch.observe(PrinterStatus(), 75) == Found::Waiting); // offline for a moment
    CHECK(watch.observe(working_on("cover", PrinterState::Idle), 80) == Found::Waiting);
    CHECK(watch.observe(working_on("cover", PrinterState::Idle), 111) == Found::Stopped);
}

TEST_CASE("A job that may have printed never comes back", "[Fleet][FleetQueue]")
{
    using Found = FirstLayerWatch::Found;
    FirstLayerWatch watch("cover", ONE_HOUR);
    REQUIRE(watch.observe(working_on("cover", PrinterState::Preparing), 0) == Found::Waiting);

    SECTION("it reached a layer") { CHECK(watch.observe(working_on("cover", PrinterState::Printing, 1), 60) == Found::Gone); }
    SECTION("it finished") { CHECK(watch.observe(working_on("cover", PrinterState::Finished), 60) == Found::Gone); }
    SECTION("the PC slept through the print") { CHECK(watch.observe(working_on("cover", PrinterState::Idle), ONE_HOUR) == Found::Gone); }
    SECTION("the printer went on to something else") { CHECK(watch.observe(working_on("other", PrinterState::Printing), 60) == Found::Gone); }
    SECTION("it was only idle between two steps")
    {
        CHECK(watch.observe(working_on("cover", PrinterState::Idle), 10) == Found::Waiting);
        CHECK(watch.observe(working_on("cover", PrinterState::Printing), 20) == Found::Waiting);
        CHECK(watch.observe(working_on("cover", PrinterState::Idle), 45) == Found::Waiting);
        CHECK(watch.observe(working_on("cover", PrinterState::Printing, 1), 50) == Found::Gone);
    }
}
