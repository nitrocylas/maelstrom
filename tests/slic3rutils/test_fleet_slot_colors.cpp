#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include "slic3r/Fleet/SlotColors.hpp"

using namespace Slic3r::Fleet;

namespace {

PrinterRecord printer(const std::string& id, const std::string& preset)
{
    PrinterRecord record;
    record.id             = id;
    record.name           = id;
    record.printer_preset = preset;
    return record;
}

FilamentSlot slot(int index, const std::string& color, bool loaded = true, const std::string& material = "PLA")
{
    FilamentSlot result;
    result.index    = index;
    result.label    = "Slot " + std::to_string(index);
    result.loaded   = loaded;
    result.material = material;
    result.color    = color;
    return result;
}

ProjectFilament filament(int index, const std::string& color, const std::string& material = "PLA")
{
    ProjectFilament result;
    result.index    = index;
    result.material = material;
    result.color    = color;
    return result;
}

const ColorTake* take_for(const std::vector<ColorTake>& takes, int index)
{
    for (const ColorTake& take : takes)
        if (take.filament == index)
            return &take;
    return nullptr;
}

} // namespace

TEST_CASE("Prepare finds the Fleet printer of its printer preset", "[Fleet][SlotColors]")
{
    const std::vector<PrinterRecord> printers{printer("k2", "Creality K2 0.4 nozzle"),
                                              printer("creator", "Flashforge Creator 5 Pro 0.4 nozzle")};

    const auto found = fleet_printer_for(printers, "Flashforge Creator 5 Pro 0.4 nozzle");
    REQUIRE(found.has_value());
    CHECK(found->id == "creator");
    CHECK_FALSE(fleet_printer_for(printers, "Bambu Lab P1S 0.4 nozzle").has_value());
    CHECK_FALSE(fleet_printer_for(printers, "").has_value());
}

TEST_CASE("Two printers on one preset show neither's spools", "[Fleet][SlotColors]")
{
    const std::vector<PrinterRecord> printers{printer("k2-1", "Creality K2 0.4 nozzle"), printer("k2-2", "Creality K2 0.4 nozzle")};
    CHECK_FALSE(fleet_printer_for(printers, "Creality K2 0.4 nozzle").has_value());
}

TEST_CASE("A multicolour project takes the loaded shades", "[Fleet][SlotColors]")
{
    const std::vector<FilamentSlot>    slots{slot(1, "#F4F4F4"), slot(2, "#1A1A1A"), slot(3, "#C81E1E"), slot(4, "#808080")};
    const std::vector<ProjectFilament> project{filament(0, "#FFFFFF"), filament(1, "#000000"), filament(2, "#D02020")};

    const std::vector<ColorTake> takes = colors_to_take(project, slots);
    REQUIRE(takes.size() == 3);
    CHECK(take_for(takes, 0)->color == "#F4F4F4");
    CHECK(take_for(takes, 1)->color == "#1A1A1A");
    CHECK(take_for(takes, 2)->color == "#C81E1E");
}

TEST_CASE("A single colour project is left alone", "[Fleet][SlotColors]")
{
    const std::vector<FilamentSlot> slots{slot(1, "#F4F4F4"), slot(2, "#1A1A1A")};
    CHECK(colors_to_take({filament(0, "#FFFFFF")}, slots).empty());
}

TEST_CASE("Colours that already match aren't touched", "[Fleet][SlotColors]")
{
    const std::vector<FilamentSlot>    slots{slot(1, "#F4F4F4"), slot(2, "#1A1A1A")};
    const std::vector<ProjectFilament> project{filament(0, "#f4f4f4"), filament(1, "#1A1A1A")};
    CHECK(colors_to_take(project, slots).empty());
}

TEST_CASE("Colours nothing loaded comes near take the spools left over", "[Fleet][SlotColors]")
{
    // His project on 2026-12-19: black, white, brown, gold, with white, black, pink and red in the Creator.
    const std::vector<FilamentSlot>    slots{slot(1, "#FFFFFF"), slot(2, "#1B1B1B"), slot(3, "#FA6173"), slot(4, "#F82D29")};
    const std::vector<ProjectFilament> project{filament(0, "#000000"), filament(1, "#FFFFFF"), filament(2, "#B8743A"),
                                               filament(3, "#C99A3E")};

    const std::vector<ColorTake> takes = colors_to_take(project, slots);
    REQUIRE(take_for(takes, 0) != nullptr);
    CHECK(take_for(takes, 0)->color == "#1B1B1B");
    CHECK(take_for(takes, 1) == nullptr); // white is white already
    REQUIRE(take_for(takes, 2) != nullptr);
    REQUIRE(take_for(takes, 3) != nullptr);
    const std::string brown = take_for(takes, 2)->color, gold = take_for(takes, 3)->color;
    CHECK(brown != gold);
    CHECK((brown == "#FA6173" || brown == "#F82D29"));
    CHECK((gold == "#FA6173" || gold == "#F82D29"));
}

TEST_CASE("More colours than spools leaves the rest alone", "[Fleet][SlotColors]")
{
    const std::vector<FilamentSlot>    slots{slot(1, "#F4F4F4"), slot(2, "#1A1A1A")};
    const std::vector<ProjectFilament> project{filament(0, "#FFFFFF"), filament(1, "#000000"), filament(2, "#20C020")};

    const std::vector<ColorTake> takes = colors_to_take(project, slots);
    CHECK(take_for(takes, 0) != nullptr);
    CHECK(take_for(takes, 1) != nullptr);
    CHECK(take_for(takes, 2) == nullptr);
}

TEST_CASE("Empty slots and other materials give nothing", "[Fleet][SlotColors]")
{
    const std::vector<FilamentSlot>    slots{slot(1, "#FFFFFF", false), slot(2, "#000000", true, "PETG")};
    const std::vector<ProjectFilament> project{filament(0, "#F0F0F0"), filament(1, "#101010")};
    CHECK(colors_to_take(project, slots).empty());
}

TEST_CASE("The loadout key changes only when a spool does", "[Fleet][SlotColors]")
{
    const std::vector<FilamentSlot> before{slot(1, "#FFFFFF"), slot(2, "#000000")};
    std::vector<FilamentSlot>       same = before;
    same[0].remaining_percent       = 40;
    std::vector<FilamentSlot> swapped = before;
    swapped[1].color                  = "#C81E1E";
    std::vector<FilamentSlot> pulled  = before;
    pulled[0].loaded                  = false;

    CHECK(loadout_key(before) == loadout_key(same));
    CHECK(loadout_key(before) != loadout_key(swapped));
    CHECK(loadout_key(before) != loadout_key(pulled));
}
