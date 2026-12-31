#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "slic3r/GUI/FleetPlateCheck.hpp"

using namespace Slic3r::Fleet;
using namespace Slic3r::GUI;

namespace {

constexpr PlateSize SMALL_PLATE{100, 80, 40};
constexpr PlateSize P1S_ROOM{256, 256, 250};

ProjectFilament pla(int index, const std::string& color)
{
    ProjectFilament filament;
    filament.index    = index;
    filament.material = "PLA";
    filament.color    = color;
    return filament;
}

PrinterStatus loaded_with(const std::vector<std::string>& colors)
{
    PrinterStatus status;
    status.state       = PrinterState::Idle;
    status.slots_known = true;
    for (const std::string& color : colors) {
        FilamentSlot slot;
        slot.index    = int(status.slots.size());
        slot.loaded   = true;
        slot.material = "PLA";
        slot.color    = color;
        status.slots.push_back(slot);
    }
    return status;
}

} // namespace

TEST_CASE("A plate is checked against what is loaded", "[Fleet][FleetPlateCheck]")
{
    const std::vector<ProjectFilament> filaments = {pla(0, "#101010"), pla(1, "#12938C")};

    CHECK(check_plate(filaments, SMALL_PLATE, P1S_ROOM, loaded_with({"#12938C", "#101010"})).verdict == PlateVerdict::Ready);
    CHECK(check_plate(filaments, SMALL_PLATE, P1S_ROOM, loaded_with({"#3FA34D", "#101010"})).verdict == PlateVerdict::Close);
    // Red is no stand-in for teal.
    CHECK(check_plate(filaments, SMALL_PLATE, P1S_ROOM, loaded_with({"#D02020", "#101010"})).verdict == PlateVerdict::Missing);

    const PlateCheck short_one = check_plate(filaments, SMALL_PLATE, P1S_ROOM, loaded_with({"#101010"}));
    CHECK(short_one.verdict == PlateVerdict::Missing);
    REQUIRE(short_one.missing.size() == 1);
    CHECK(short_one.missing[0].index == 1);
}

TEST_CASE("A printer that doesn't say what is loaded gets no verdict on the colours", "[Fleet][FleetPlateCheck]")
{
    PrinterStatus status = loaded_with({"#101010"});
    status.slots_known   = false;
    CHECK(check_plate({pla(0, "#101010")}, SMALL_PLATE, P1S_ROOM, status).verdict == PlateVerdict::Unknown);
    CHECK(check_plate({pla(0, "#101010")}, SMALL_PLATE, P1S_ROOM, loaded_with({})).verdict == PlateVerdict::Unknown);
}

TEST_CASE("A plate that is too big is told before anything else", "[Fleet][FleetPlateCheck]")
{
    const std::vector<ProjectFilament> filaments = {pla(0, "#101010")};
    const PrinterStatus                status    = loaded_with({"#101010"});
    CHECK(check_plate(filaments, {300, 80, 40}, P1S_ROOM, status).verdict == PlateVerdict::TooBig);
    CHECK(check_plate(filaments, {100, 80, 251}, P1S_ROOM, status).verdict == PlateVerdict::TooBig);
    CHECK(check_plate(filaments, {256.05, 256, 250}, P1S_ROOM, status).verdict == PlateVerdict::Ready);
    CHECK(check_plate(filaments, {300, 300, 300}, std::nullopt, status).verdict == PlateVerdict::Ready);
}

TEST_CASE("Colours set to one head need their spool on that head", "[Fleet][FleetPlateCheck]")
{
    PrinterStatus status = loaded_with({"#101010"});
    status.slots[0].head = 1;
    ProjectFilament black = pla(0, "#101010");
    black.head            = 1;
    CHECK(check_plate({black}, SMALL_PLATE, P1S_ROOM, status).verdict == PlateVerdict::Ready);
    black.head = 0;
    CHECK(check_plate({black}, SMALL_PLATE, P1S_ROOM, status).verdict == PlateVerdict::Missing);
}

TEST_CASE("The wrong build plate is pointed out before the print", "[Fleet][FleetPlateCheck]")
{
    // This pair paused the H2C a minute after the start.
    const std::optional<SliceCheck> wrong = check_bed_type("High Temp Plate", "Textured PEI Plate");
    REQUIRE(wrong);
    CHECK_FALSE(wrong->ok);
    CHECK(wrong->text.find("last saw the Textured PEI Plate") != std::string::npos);
    CHECK(wrong->text.find("Smooth High Temp Plate") != std::string::npos); // the name in Prepare

    const std::optional<SliceCheck> same = check_bed_type("Textured PEI Plate", "Textured PEI Plate");
    REQUIRE(same);
    CHECK(same->ok);
}

TEST_CASE("Without word from the printer the plate is only named", "[Fleet][FleetPlateCheck]")
{
    const std::optional<SliceCheck> named = check_bed_type("Textured PEI Plate", "");
    REQUIRE(named);
    CHECK(named->ok);
    CHECK(named->title == "Sliced for the Textured PEI Plate");
    CHECK_FALSE(check_bed_type("", "Textured PEI Plate"));
    CHECK_FALSE(is_other_bed("", "Textured PEI Plate"));
    CHECK_FALSE(is_other_bed("Textured PEI Plate", ""));

    PrinterStatus status;
    status.bed_type = "Textured PEI Plate";
    CHECK(to_json(status).at("bed_type") == "Textured PEI Plate");
}
