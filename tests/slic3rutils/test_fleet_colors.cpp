#include <catch2/catch_test_macros.hpp>

#include <set>
#include <string>
#include <vector>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include "slic3r/Fleet/ColorMemory.hpp"
#include "slic3r/Fleet/FilamentMatcher.hpp"
#include "slic3r/GUI/FleetPairing.hpp"

using namespace Slic3r::Fleet;
using namespace Slic3r::GUI;

namespace {

// The colours his covers are drawn in and the ones his two K2s reported on 2026-12-12.
constexpr const char* TEAL   = "#00C1AE";
constexpr const char* BLACK  = "#141416";
constexpr const char* CYAN   = "#00B4D8";
constexpr const char* YELLOW = "#FCEE0A";
const std::vector<std::string> K2_BRIGHT = {"#FF8B1F", "#FF37AF", "#FFFFFF", "#00A3FF"};
const std::vector<std::string> K2_DARK   = {"#FFF014", "#FFFFFF", "#000000", "#0A2989"};

std::vector<FilamentSlot> loaded(const std::vector<std::string>& colors)
{
    std::vector<FilamentSlot> slots;
    for (const std::string& color : colors) {
        FilamentSlot slot;
        slot.unit     = 1;
        slot.index    = int(slots.size());
        slot.loaded   = true;
        slot.material = "PLA";
        slot.color    = color;
        slots.push_back(slot);
    }
    return slots;
}

std::vector<ProjectFilament> project(const std::vector<std::string>& colors)
{
    std::vector<ProjectFilament> filaments;
    for (const std::string& color : colors) {
        ProjectFilament filament;
        filament.index    = int(filaments.size());
        filament.material = "PLA";
        filament.color    = color;
        filaments.push_back(filament);
    }
    return filaments;
}

int slot_of(const MatchResult& match, int filament)
{
    for (const SlotAssignment& assignment : match.assignments)
        if (assignment.filament.index == filament)
            return assignment.slot.index;
    return -1;
}

struct TempFile
{
    boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("fleet_colors_%%%%%%.json");
    ~TempFile()
    {
        boost::system::error_code ignored;
        boost::filesystem::remove(path, ignored);
    }
};

} // namespace

TEST_CASE("A colour is never nearer to white or black than to its own neighbour", "[Fleet][FilamentMatcher]")
{
    CHECK(color_distance(TEAL, "#00A3FF") < color_distance(TEAL, "#FFFFFF"));
    CHECK(color_distance("#3FB5C6", "#00A3FF") < color_distance("#3FB5C6", "#FFFFFF"));
    CHECK(color_distance("#5A3A28", "#000000") < color_distance("#5A3A28", "#FF8B1F")); // dark brown may pass for black
    CHECK(color_distance("#8C8C8E", "#FFFFFF") < color_distance("#8C8C8E", "#FF8B1F"));
}

TEST_CASE("The flamingo cover finds its colours on the K2 with the bright spools", "[Fleet][FilamentMatcher]")
{
    const MatchResult match = match_filaments(project({"#00A6A6", "#F2F2F0", "#FF2E88", "#FF6A13"}), loaded(K2_BRIGHT));
    CHECK(match.complete());
    CHECK(slot_of(match, 0) == 3);
    CHECK(slot_of(match, 1) == 2);
    CHECK(slot_of(match, 2) == 1);
    CHECK(slot_of(match, 3) == 0);
    CHECK(match.loose == std::vector<int>{0}); // only teal on blue is worth a look
}

TEST_CASE("A colour that isn't loaded stays open instead of taking what is left", "[Fleet][FilamentMatcher]")
{
    // The Cyberpunk cover. Black used to end up on pink and teal on white here.
    const MatchResult bright = match_filaments(project({CYAN, BLACK, YELLOW, TEAL}), loaded(K2_BRIGHT));
    CHECK(slot_of(bright, 0) == 3);
    CHECK(slot_of(bright, 1) == -1);
    CHECK(slot_of(bright, 3) == -1);

    const MatchResult dark = match_filaments(project({CYAN, BLACK, YELLOW, TEAL}), loaded(K2_DARK));
    CHECK(slot_of(dark, 0) == -1);
    CHECK(slot_of(dark, 1) == 2);
    CHECK(slot_of(dark, 2) == 0);
    CHECK(slot_of(dark, 3) == -1);
    CHECK(dark.loose.empty());
}

TEST_CASE("Another shade of the same colour needs no second look", "[Fleet][FilamentMatcher]")
{
    const MatchResult match = match_filaments(project({"#EB709E", "#F08A30", "#F2F2F0"}), loaded(K2_BRIGHT));
    CHECK(match.complete());
    CHECK_FALSE(match.uncertain);
    CHECK_FALSE(match_filaments(project({"#2A55B0", "#F2D23C", BLACK}), loaded(K2_DARK)).uncertain);
}

TEST_CASE("What he agreed to is right the next time", "[Fleet][ColorMemory]")
{
    ColorMemory agreed;
    const std::vector<ProjectFilament> filaments = project({TEAL});
    CHECK(match_filaments(filaments, loaded({"#0A2989", "#FFFFFF"}), agreed).unmatched.size() == 1);

    agreed.agree(TEAL, "#0A2989");
    const MatchResult match = match_filaments(filaments, loaded({"#0A2989", "#FFFFFF"}), agreed);
    CHECK(slot_of(match, 0) == 0);
    CHECK_FALSE(match.uncertain);

    SECTION("but a spool of the real colour still goes first")
    {
        CHECK(slot_of(match_filaments(filaments, loaded({"#0A2989", "#00B8A0"}), agreed), 0) == 1);
    }
    SECTION("and the material still has to be right")
    {
        std::vector<FilamentSlot> petg = loaded({"#0A2989"});
        petg.front().material          = "PETG";
        CHECK(match_filaments(filaments, petg, agreed).unmatched.size() == 1);
    }
}

TEST_CASE("Between two shades the one he chose last wins", "[Fleet][ColorMemory]")
{
    const std::vector<FilamentSlot> slots = loaded({"#FFF014", "#FF8B1F"});
    const std::string               gold  = "#F2C14E";
    REQUIRE(slot_of(match_filaments(project({gold}), slots), 0) >= 0);
    ColorMemory agreed;
    for (const int wanted : {0, 1, 0}) {
        agreed.agree(gold, slots[wanted].color);
        CHECK(slot_of(match_filaments(project({gold}), slots, agreed), 0) == wanted);
    }
}

TEST_CASE("Only what he chose or let pass is remembered", "[Fleet][ColorMemory][FleetPairing]")
{
    MatchResult match;
    match.assignments = {{project({TEAL})[0], loaded({"#0A2989"})[0]},
                         {project({"", CYAN})[1], loaded({"#00A3FF"})[0]},
                         {project({"", "", BLACK})[2], loaded({"#000000"})[0]}};
    match.loose       = {1};
    ColorMemory agreed;
    remember_choices(match, {0}, agreed);
    CHECK(agreed.rank(TEAL, "#0A2989") == 0);
    CHECK(agreed.rank(CYAN, "#00A3FF") == 0);
    CHECK(agreed.rank(BLACK, "#000000") == -1);
}

TEST_CASE("Remembered colours are still there after a restart", "[Fleet][ColorMemory]")
{
    const TempFile file;
    std::string    error;
    ColorMemory    agreed;
    CHECK(agreed.load(file.path.string(), error)); // nothing saved yet
    agreed.agree("#00c1ae", "#0a2989");
    agreed.agree(TEAL, "#00A3FF");
    agreed.agree("", "#00A3FF");
    REQUIRE(agreed.save(file.path.string(), error));

    ColorMemory later;
    REQUIRE(later.load(file.path.string(), error));
    CHECK(later.rank(TEAL, "#00A3FF") == 0);
    CHECK(later.rank(TEAL, "#0A2989") == 1);
    CHECK(later.rank("", "#00A3FF") == -1);

    {
        boost::nowide::ofstream broken(file.path.string().c_str(), std::ios::trunc);
        broken << "{\"#00C1AE\": 3";
    }
    CHECK_FALSE(later.load(file.path.string(), error));
    CHECK_FALSE(error.empty());
    CHECK(later.rank(TEAL, "#00A3FF") == -1);
}
