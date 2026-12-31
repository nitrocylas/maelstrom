#include <catch2/catch_test_macros.hpp>

#include "slic3r/Fleet/NozzleSides.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using namespace Slic3r::Fleet;
using nlohmann::json;

namespace {

ProjectFilament colour(int index, const std::string& color, int head = ANY_HEAD)
{
    ProjectFilament filament;
    filament.index    = index;
    filament.material = "PLA";
    filament.color    = color;
    filament.head     = head;
    return filament;
}

FilamentSlot spool(int unit, const std::string& color, int head)
{
    FilamentSlot slot;
    slot.unit     = unit;
    slot.loaded   = true;
    slot.material = "PLA";
    slot.color    = color;
    slot.head     = head;
    return slot;
}

json machine(std::vector<std::string> counts) { return json{{"extruder_max_nozzle_count", counts}, {"nozzle_diameter", {"0.4", "0.4"}}}; }

} // namespace

TEST_CASE("Colours are sliced for the head their spool feeds", "[Fleet][H2C]")
{
    const std::vector<FilamentSlot> slots = {spool(0, "#FF0000", LEFT_HEAD), spool(1, "#000000", RIGHT_HEAD), spool(2, "#FFFFFF", RIGHT_HEAD)};
    // Number 2 isn't on the plate and number 3 isn't loaded anywhere.
    CHECK(pick_heads({colour(0, "#000000"), colour(1, "#FF0000"), colour(3, "#00FF00")}, slots, 4) == std::vector<int>{2, 1, 2, 2});
}

TEST_CASE("Slicing again uses the spool he picked on the other head", "[Fleet][H2C]")
{
    const std::vector<ProjectFilament> filaments = {colour(0, "#FFFFFF"), colour(1, "#5A3A1A")};
    std::vector<FilamentSlot>          slots     = {spool(0, "#D4AF37", LEFT_HEAD), spool(1, "#FFFFFF", RIGHT_HEAD)};
    const std::vector<int>             picked    = pick_heads(filaments, slots, 2);
    REQUIRE(picked == std::vector<int>{2, 2}); // the gold is too far from brown to be used without asking

    HeadWish wish;
    wish.project  = 4;
    wish.filament = 1;
    wish.color    = "#5a3a1a";
    std::vector<int> heads = picked;
    follow_wishes(heads, {wish}, 4, filaments, slots);
    CHECK(heads == std::vector<int>{2, 1});

    heads = picked;
    SECTION("not in another project") { follow_wishes(heads, {wish}, 5, filaments, slots); }
    SECTION("not once that filament has another colour") { follow_wishes(heads, {wish}, 4, {filaments[0], colour(1, "#112233")}, slots); }
    SECTION("not without the spool")
    {
        slots[0].loaded = false;
        follow_wishes(heads, {wish}, 4, filaments, slots);
    }
    CHECK(heads == picked);

    std::vector<int> one_head;
    follow_wishes(one_head, {wish}, 4, filaments, slots);
    CHECK(one_head.empty());
}

TEST_CASE("Printers with one head are left to the slicer", "[Fleet][H2C]")
{
    CHECK(pick_heads({colour(0, "#000000")}, {spool(0, "#000000", ANY_HEAD)}, 1).empty());
    CHECK(pick_heads({colour(0, "#000000")}, {}, 1).empty());
}

TEST_CASE("A spool on the other head is no match for a sliced colour", "[Fleet][H2C]")
{
    const std::vector<FilamentSlot> slots = {spool(0, "#FF0000", LEFT_HEAD), spool(1, "#E01010", RIGHT_HEAD)};
    const MatchResult right = match_filaments({colour(0, "#FF0000", RIGHT_HEAD)}, slots);
    REQUIRE(right.complete());
    CHECK(right.assignments[0].slot.unit == 1); // not the exact red, but the only one that reaches the nozzle
    CHECK_FALSE(match_filaments({colour(0, "#FF0000", RIGHT_HEAD)}, {slots[0]}).complete());
    CHECK(match_filaments({colour(0, "#FF0000")}, {slots[0]}).complete());
}

TEST_CASE("The slicer plans with the hotends that are really in the rack", "[Fleet][H2C]")
{
    const std::vector<Hotend> hotends = {{LEFT_HEAD, 0.4}, {RIGHT_HEAD, 0.4}, {RIGHT_HEAD, 0.4}, {RIGHT_HEAD, 0.2}};
    json preset = machine({"1", "6"});
    fit_to_hotends(preset, hotends);
    CHECK(preset["extruder_max_nozzle_count"] == json({"1", "2"}));

    json unknown = machine({"1", "6"});
    fit_to_hotends(unknown, {});
    CHECK(unknown["extruder_max_nozzle_count"] == json({"1", "6"}));

    json none_fits = machine({"1", "6"});
    fit_to_hotends(none_fits, {{RIGHT_HEAD, 0.8}});
    CHECK(none_fits["extruder_max_nozzle_count"] == json({"1", "1"}));

    json other = json{{"nozzle_diameter", {"0.4"}}};
    fit_to_hotends(other, hotends);
    CHECK_FALSE(other.contains("extruder_max_nozzle_count"));
}

TEST_CASE("A part outside of what its nozzle reaches comes with the way to move it", "[Fleet][H2C]")
{
    // The H2C's own numbers: 25 mm on the left are for the left nozzle alone, 5 mm on the right for the right one.
    const Slic3r::BoundingBoxf3 left({0, 0, 0}, {325, 320, 320}), right({25, 0, 0}, {330, 320, 325});
    const auto at = [](double x, double y, double width, double depth, double height = 60) {
        return Slic3r::BoundingBoxf3({x, y, 0}, {x + width, y + depth, height});
    };

    // The Skyrim top frame that came back as a wrong "mix of filaments"
    CHECK(out_of_reach("top frame", at(23.7, 0.4, 159.3, 159.3), right, RIGHT_HEAD) ==
          "top frame is where the right nozzle can't reach, and that one has its filament. Move it at least 2 mm to the right.");
    CHECK(out_of_reach("top frame", at(168, 100, 159.3, 159.3), left, LEFT_HEAD) ==
          "top frame is where the left nozzle can't reach, and that one has its filament. Move it at least 3 mm to the left.");
    CHECK(out_of_reach("lid", at(20, -4, 50, 50), right, RIGHT_HEAD) ==
          "lid is where the right nozzle can't reach, and that one has its filament. Move it at least 5 mm to the right and 4 mm to the back.");
    // Moving these wouldn't help
    CHECK(out_of_reach("bar", at(10, 10, 310, 20), right, RIGHT_HEAD) ==
          "bar is too big for the right nozzle, which has its filament. Turn it or load the filament on the other side.");
    CHECK(out_of_reach("post", at(100, 100, 20, 20, 323), left, LEFT_HEAD) == "post is too tall for the left nozzle, which has its filament.");

    CHECK(out_of_reach("top frame", at(25, 0, 159.3, 159.3), right, RIGHT_HEAD).empty());
    CHECK(out_of_reach("top frame", at(24.995, 0, 159.3, 159.3), right, RIGHT_HEAD).empty());
}
