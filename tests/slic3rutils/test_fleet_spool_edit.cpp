// The filament lists behind the slot picker. What each printer does with them is tested with its link.
#include <catch2/catch_test_macros.hpp>

#include "slic3r/Fleet/SpoolEdit.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <set>

using namespace Slic3r::Fleet;
using nlohmann::json;

namespace {

PrinterStatus printer_with_white_pla(PrinterState state)
{
    FilamentSlot slot;
    slot.unit     = 1;
    slot.loaded   = true;
    slot.editable = true;
    slot.material = "PLA";
    slot.color    = "#FFFFFF";
    PrinterStatus status;
    status.state = state;
    status.slots = {slot};
    return status;
}

} // namespace

TEST_CASE("Every filament in the picker is complete and there once", "[Fleet][SpoolEdit]")
{
    for (const LinkKind kind : {LinkKind::Creality, LinkKind::Bambu, LinkKind::Flashforge}) {
        std::set<std::string> names, ids;
        for (const SpoolType& type : spool_types(kind)) {
            CAPTURE(type.name);
            CHECK(names.insert(type.name).second);
            CHECK_FALSE(type.material.empty());
            CHECK(find_spool_type(kind, type.name) == &type);
            if (kind == LinkKind::Flashforge)
                continue; // it only takes the name
            CHECK(ids.insert(type.id).second);
            CHECK(type.min_nozzle >= 170);
            CHECK(type.max_nozzle > type.min_nozzle);
            CHECK(type.max_nozzle <= 320);
        }
        CHECK_FALSE(names.empty());
    }
    CHECK(spool_types(LinkKind::Moonraker).empty());
}

TEST_CASE("The Bambu numbers are the ones in Bambu's own list", "[Fleet][SpoolEdit]")
{
    std::ifstream file(std::string(PROFILES_DIR) + "/../printers/bambu_filament_ids.json");
    REQUIRE(file.good());
    const json known = json::parse(file)["filaments"];
    for (const SpoolType& type : spool_types(LinkKind::Bambu)) {
        CAPTURE(type.name);
        bool found = false;
        for (const json& filament : known)
            if (filament["bambu_id"] == type.id) {
                found = true;
                CHECK(filament["name"] == type.name);
                CHECK(filament["type"] == type.material);
                CHECK(filament["vendor"] == type.vendor);
            }
        CHECK(found);
    }
}

TEST_CASE("A slot is only changed while nothing prints", "[Fleet][SpoolEdit]")
{
    const SpoolEdit black{1, 0, "Generic PLA", "#000000"};
    const auto      allowed = [&black](PrinterState state) { return check_spool_edit(LinkKind::Creality, printer_with_white_pla(state), black).ok; };
    CHECK(allowed(PrinterState::Idle));
    CHECK(allowed(PrinterState::Finished));
    CHECK(allowed(PrinterState::Paused));
    CHECK_FALSE(allowed(PrinterState::Printing));
    CHECK_FALSE(allowed(PrinterState::Preparing));
}

TEST_CASE("Nonsense never goes to a printer", "[Fleet][SpoolEdit]")
{
    const PrinterStatus idle = printer_with_white_pla(PrinterState::Idle);
    CHECK_FALSE(check_spool_edit(LinkKind::Creality, idle, {1, 0, "Cheese", "#000000"}).ok);
    CHECK_FALSE(check_spool_edit(LinkKind::Creality, idle, {1, 0, "Generic PLA", "red"}).ok);
    CHECK_FALSE(check_spool_edit(LinkKind::Creality, idle, {1, 0, "Generic PLA", ""}).ok);
    CHECK_FALSE(check_spool_edit(LinkKind::Creality, idle, {2, 0, "Generic PLA", "#000000"}).ok);
    CHECK_FALSE(check_spool_edit(LinkKind::Moonraker, idle, {1, 0, "Generic PLA", "#000000"}).ok);
}

TEST_CASE("The page gets types for every brand and colours only for the one that is picky", "[Fleet][SpoolEdit]")
{
    const json choices = spool_choices_json();
    CHECK(choices["creality"]["colors"].empty());
    CHECK(choices["bambu"]["colors"].empty());
    CHECK(choices["flashforge"]["colors"].size() == 24);
    for (const json& color : choices["flashforge"]["colors"])
        CHECK(normalize_color(color.get<std::string>()) == color.get<std::string>());
    CHECK(choices["bambu"]["types"][0] == json{{"id", "GFL99"}, {"name", "Generic PLA"}, {"material", "PLA"}});
}
