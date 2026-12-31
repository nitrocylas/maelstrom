#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <nlohmann/json.hpp>

#include "slic3r/Fleet/FilamentMatcher.hpp"
#include "slic3r/Fleet/FleetStore.hpp"
#include "slic3r/Fleet/FleetTypes.hpp"
#include "slic3r/Fleet/HostLookup.hpp"
#include "slic3r/Fleet/PrinterLink.hpp"
#include "slic3r/Fleet/PrinterSettings.hpp"
#include "test_utils.hpp"

using namespace Slic3r::Fleet;
using Catch::Matchers::WithinAbs;

namespace {

FilamentSlot make_slot(int index, const std::string& material, const std::string& color, bool external = false)
{
    FilamentSlot slot;
    slot.index    = index;
    slot.loaded   = true;
    slot.external = external;
    slot.material = material;
    slot.color    = color;
    return slot;
}

ProjectFilament make_filament(int index, const std::string& material, const std::string& color)
{
    ProjectFilament filament;
    filament.index    = index;
    filament.material = material;
    filament.color    = color;
    return filament;
}

// The slot index given to a filament, or -1 when it got none.
int slot_for(const MatchResult& result, int filament)
{
    for (const SlotAssignment& assignment : result.assignments)
        if (assignment.filament.index == filament)
            return assignment.slot.index;
    return -1;
}

PrinterRecord make_record(const std::string& name, const std::string& host)
{
    PrinterRecord record;
    record.name        = name;
    record.kind        = LinkKind::Flashforge;
    record.host        = host;
    record.serial      = "SN123";
    record.access_code = "secret42";
    return record;
}

std::string read_text(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

} // namespace

TEST_CASE("Colours from every printer brand normalise to #RRGGBB", "[Fleet]")
{
    const auto [raw, expected] = GENERATE(table<std::string, std::string>({
        {"#FF8000", "#FF8000"},
        {"#0ff8000", "#FF8000"},
        {"0ffffff", "#FFFFFF"},
        {"ff8000FF", "#FF8000"},
        {"ff8000", "#FF8000"},
        {"00000000", ""}, // clear filament, not black
        {"-1", ""},
        {"", ""},
        {"#", ""},
        {"orange", ""},
        {"#1ff8000", ""},
    }));
    CAPTURE(raw);
    CHECK(normalize_color(raw) == expected);
}

TEST_CASE("Only an idle or finished printer can be given a job", "[Fleet]")
{
    CHECK(can_start_job(PrinterState::Idle));
    CHECK(can_start_job(PrinterState::Finished));
    const PrinterState blocked = GENERATE(PrinterState::Offline, PrinterState::NeedsAuth, PrinterState::Preparing, PrinterState::Printing,
                                          PrinterState::Paused, PrinterState::Error, PrinterState::Busy);
    CAPTURE(to_key(blocked));
    CHECK_FALSE(can_start_job(blocked));
}

TEST_CASE("Every printer kind survives a trip through its key", "[Fleet]")
{
    const LinkKind kind = GENERATE(LinkKind::Creality, LinkKind::Flashforge, LinkKind::Bambu, LinkKind::Moonraker, LinkKind::SendOnly);
    const std::optional<LinkKind> parsed = link_kind_from_key(to_key(kind));
    REQUIRE(parsed.has_value());
    CHECK(*parsed == kind);
    CHECK_FALSE(link_kind_from_key("toaster").has_value());
}

TEST_CASE("The page is told that a code is saved but not what it is", "[Fleet]")
{
    PrinterRecord        record = make_record("Creator", "10.0.0.5");
    const nlohmann::json shown  = to_public_json(record);
    CHECK(shown.at("has_code").get<bool>());
    CHECK(shown.at("kind").get<std::string>() == "flashforge");
    CHECK(shown.dump().find("secret42") == std::string::npos);

    record.access_code.clear();
    CHECK_FALSE(to_public_json(record).at("has_code").get<bool>());
}

TEST_CASE("A status without a chamber sends null for it", "[Fleet]")
{
    PrinterStatus status;
    status.state = PrinterState::Printing;
    status.nozzles.push_back({215, 220});
    status.slots.push_back(make_slot(2, "PLA", "#FF0000"));

    const nlohmann::json sent = to_json(status);
    CHECK(sent.at("state").get<std::string>() == "printing");
    CHECK(sent.at("chamber").is_null());
    CHECK(sent.at("nozzles").at(0).at("target").get<int>() == 220);
    CHECK(sent.at("slots").at(0).at("index").get<int>() == 2);

    status.chamber = Temperature{40, 45};
    CHECK(to_json(status).at("chamber").at("current").get<int>() == 40);
}

TEST_CASE("The page hears when slots are unknown, the light is missing and the last print failed", "[Fleet]")
{
    PrinterStatus  status;
    nlohmann::json sent = to_json(status);
    CHECK_FALSE(sent.at("slots_known").get<bool>());
    CHECK(sent.at("light").is_null());
    CHECK_FALSE(sent.at("last_print_failed").get<bool>());
    CHECK_FALSE(sent.at("plate_waiting").get<bool>());

    status.slots_known       = true;
    status.light             = false;
    status.last_print_failed = true;
    status.plate_waiting     = true;
    sent                     = to_json(status);
    CHECK(sent.at("slots_known").get<bool>());
    CHECK(sent.at("light").is_boolean());
    CHECK_FALSE(sent.at("light").get<bool>());
    CHECK(sent.at("last_print_failed").get<bool>());
    CHECK(sent.at("plate_waiting").get<bool>());
}

TEST_CASE("Every setting survives a trip through its key", "[Fleet][PrinterSettings]")
{
    for (const SettingKind kind : {SettingKind::Nozzle, SettingKind::Bed, SettingKind::Chamber, SettingKind::Speed, SettingKind::Flow,
                                   SettingKind::PartFan, SettingKind::SideFan, SettingKind::ChamberFan, SettingKind::HeightOffset})
        CHECK(setting_kind_from_key(to_key(kind)) == kind);
    CHECK_FALSE(setting_kind_from_key("z_offset").has_value());
}

TEST_CASE("A setting outside what the printer offers is refused", "[Fleet][PrinterSettings]")
{
    PrinterStatus status;
    status.state    = PrinterState::Printing;
    status.settings = {{SettingKind::Nozzle, 0, 220, 0, 300, {}},
                       {SettingKind::Nozzle, 1, 0, 0, 300, {}},
                       {SettingKind::Bed, 0, 60, 0, 100, {}},
                       {SettingKind::Speed, 0, 100, 50, 166, {50, 100, 124, 166}}};

    CHECK(check_setting(status, SettingKind::Bed, 0, 100).ok);
    CHECK_FALSE(check_setting(status, SettingKind::Bed, 0, 101).ok);
    CHECK_FALSE(check_setting(status, SettingKind::Bed, 0, std::nan("")).ok);
    CHECK_FALSE(check_setting(status, SettingKind::Chamber, 0, 40).ok);
    CHECK_FALSE(check_setting(status, SettingKind::Nozzle, 2, 200).ok);
    CHECK(check_setting(status, SettingKind::Speed, 0, 124).ok);
    CHECK_FALSE(check_setting(status, SettingKind::Speed, 0, 125).ok);

    // Too cold only matters for the nozzle that prints.
    CHECK_FALSE(check_setting(status, SettingKind::Nozzle, 0, 0).ok);
    CHECK(check_setting(status, SettingKind::Nozzle, 0, 200).ok);
    CHECK(check_setting(status, SettingKind::Nozzle, 1, 100).ok);
    status.state = PrinterState::Paused;
    CHECK(check_setting(status, SettingKind::Nozzle, 0, 0).ok);
}

TEST_CASE("A fan counts as set within its own steps but off means off", "[Fleet][PrinterSettings]")
{
    PrinterStatus status;
    status.settings = {{SettingKind::PartFan, 0, 47, 0, 100, {}}, {SettingKind::Bed, 0, 60, 0, 100, {}}};
    CHECK(setting_applied(status, SettingKind::PartFan, 0, 50));
    CHECK_FALSE(setting_applied(status, SettingKind::PartFan, 0, 80));
    CHECK_FALSE(setting_applied(status, SettingKind::Bed, 0, 62));

    status.settings[0].value = 5;
    CHECK_FALSE(setting_applied(status, SettingKind::PartFan, 0, 0));
    CHECK(fan_gcode(2, 100) == "M106 P2 S255");
    CHECK(fan_gcode(0, 50) == "M106 P0 S128");
}

TEST_CASE("A serial is the same however it is written", "[Fleet][HostLookup]")
{
    CHECK(same_serial("FC:EE:28:01:02:0a", "FCEE2801020A"));
    CHECK(same_serial("fc-ee-28-01-02-0a", "FC:EE:28:01:02:0A"));
    CHECK_FALSE(same_serial("FC:EE:28:01:02:0A", "FC:EE:28:01:02:0B"));
    CHECK_FALSE(same_serial("", ""));
}

TEST_CASE("A printer that went quiet is looked for after a few misses and then rarely", "[Fleet][HostLookup]")
{
    int                     searches = 0;
    const std::atomic<bool> stopping{false};
    HostLookup              lookup(
        [&searches](const std::atomic<bool>&) {
            ++searches;
            DiscoveredPrinter neighbour;
            neighbour.serial = "SN1";
            neighbour.host   = "10.0.0.8";
            DiscoveredPrinter ours;
            ours.serial = "sn2";
            ours.host   = "10.0.0.9";
            return std::vector<DiscoveredPrinter>{neighbour, ours};
        },
        {2, std::chrono::hours(1)});

    SECTION("a miss now and then means nothing")
    {
        CHECK(lookup.missed("SN2", "10.0.0.5", false, stopping).empty());
        lookup.answered();
        CHECK(lookup.missed("SN2", "10.0.0.5", false, stopping).empty());
        CHECK(searches == 0);
    }
    SECTION("it is found by its serial, and not looked for again right away")
    {
        CHECK(lookup.missed("SN2", "10.0.0.5", false, stopping).empty());
        CHECK(lookup.missed("SN2", "10.0.0.5", false, stopping) == "10.0.0.9");
        lookup.missed("SN2", "10.0.0.9", false, stopping);
        lookup.missed("SN2", "10.0.0.9", false, stopping);
        CHECK(searches == 1);
    }
    SECTION("somebody else at its address is reason enough") { CHECK(lookup.missed("SN2", "10.0.0.5", true, stopping) == "10.0.0.9"); }
    SECTION("the address it already has is no news") { CHECK(lookup.missed("SN2", "10.0.0.9", true, stopping).empty()); }
    SECTION("without a serial there is nothing to look for")
    {
        CHECK(lookup.missed("", "10.0.0.5", true, stopping).empty());
        CHECK(searches == 0);
    }
}

TEST_CASE("Marketing names don't change the material", "[Fleet][FilamentMatcher]")
{
    const auto [a, b] = GENERATE(table<std::string, std::string>({
        {"PLA", "PLA+"},
        {"PLA", "PLA Silk"},
        {"PLA", "Hyper PLA"},
        {"PLA", "pla basic"},
        {"PLA", "SILK"},
        {"PETG", "PETG HF"},
        {"PETG", "Hyper-PETG"},
        {"TPU", "TPU 95A"},
        {"TPU", "TPU95A"},
        {"PA-CF", "UltraPA-CF25"},
        {"PA6-CF", "PA6CF"},
        {"PC-ABS", "ABS/PC"},
        {"PA", "Nylon"},
        {"PLA-S", "Support for PLA"},
    }));
    CAPTURE(a, b);
    CHECK(same_material(a, b));
    CHECK(same_material(b, a));
}

TEST_CASE("Materials that print differently never count as the same", "[Fleet][FilamentMatcher]")
{
    const auto [a, b] = GENERATE(table<std::string, std::string>({
        {"PLA", "PETG"},
        {"ASA", "ABS"},
        {"PET", "PETG"},
        {"PLA", "PLA-CF"},
        {"PLA-CF", "PLA-GF"},
        {"PLA", "PLA-S"},
        {"PLA", "PLA-AERO"},
        {"ABS", "PC-ABS"},
        {"PA6", "PA12"},
        {"PLA", ""},
        {"", ""},
        {"PLA", "Mystery"},
    }));
    CAPTURE(a, b);
    CHECK_FALSE(same_material(a, b));
    CHECK_FALSE(same_material(b, a));
}

TEST_CASE("Colour distance is zero for the same colour and large for opposites", "[Fleet][FilamentMatcher]")
{
    CHECK_THAT(color_distance("#FF8000", "#ff8000"), WithinAbs(0.0, 1e-6));
    CHECK_THAT(color_distance("#000000", "#FFFFFF"), WithinAbs(100.0, 0.1));
    CHECK(color_distance("#FF0000", "#F01010") < color_distance("#FF0000", "#FF8000"));
    CHECK(color_distance("#FF0000", "#FF8000") < color_distance("#FF0000", "#00FF00"));
    // An unknown colour has to lose against any decent match.
    CHECK(color_distance("", "#FF0000") > color_distance("#FF0000", "#FF8000"));
}

TEST_CASE("A near colour doesn't take the slot another filament matches exactly", "[Fleet][FilamentMatcher]")
{
    // On its own, very dark purple is closer to the black slot than to the purple one.
    const std::string dark_purple = "#1E0A28", purple = "#7A3FB0", black = "#000000";
    REQUIRE(color_distance(dark_purple, black) < color_distance(dark_purple, purple));

    const MatchResult result = match_filaments({make_filament(0, "PLA", dark_purple), make_filament(1, "PLA", black)},
                                               {make_slot(0, "PLA", black), make_slot(1, "PLA", purple)});
    CHECK(result.complete());
    CHECK(slot_for(result, 0) == 1);
    CHECK(slot_for(result, 1) == 0);
    CHECK(result.uncertain);
}

TEST_CASE("Material decides before colour", "[Fleet][FilamentMatcher]")
{
    const MatchResult result = match_filaments({make_filament(0, "PLA", "#FF0000"), make_filament(1, "PLA-CF", "#FF8000")},
                                               {make_slot(0, "PLA-CF", "#FF0000"), make_slot(1, "PLA", "#FF8000")});
    CHECK(result.complete());
    CHECK(slot_for(result, 0) == 1);
    CHECK(slot_for(result, 1) == 0);
    CHECK(result.uncertain);
}

TEST_CASE("A filament whose material isn't loaded is reported and not replaced", "[Fleet][FilamentMatcher]")
{
    FilamentSlot empty = make_slot(2, "PETG", "#FFFFFF");
    empty.loaded       = false;

    const MatchResult result = match_filaments({make_filament(0, "PETG", "#FFFFFF"), make_filament(3, "PLA", "#FF0000")},
                                               {make_slot(0, "PLA", "#FFFFFF"), make_slot(1, "PLA", "#FF0000"), empty});
    CHECK_FALSE(result.complete());
    REQUIRE(result.unmatched.size() == 1);
    CHECK(result.unmatched.front().index == 0);
    CHECK(slot_for(result, 3) == 1);
    CHECK_FALSE(result.uncertain);
}

TEST_CASE("No slot is used twice", "[Fleet][FilamentMatcher]")
{
    const MatchResult result = match_filaments({make_filament(0, "PLA", "#000000"), make_filament(1, "PLA", "#000000")},
                                               {make_slot(0, "PLA", "#000000")});
    CHECK(result.assignments.size() == 1);
    CHECK(result.unmatched.size() == 1);
}

TEST_CASE("The external spool is used only when nothing else fits", "[Fleet][FilamentMatcher]")
{
    const FilamentSlot external = make_slot(254, "PLA", "#FF0000", true);

    SECTION("a slot of the right material wins, even in another shade")
    {
        const MatchResult result = match_filaments({make_filament(0, "PLA", "#FF0000")}, {external, make_slot(0, "PLA", "#FF8000")});
        CHECK(slot_for(result, 0) == 0);
        CHECK(result.uncertain);
    }
    SECTION("it is still better than no match")
    {
        const MatchResult result = match_filaments({make_filament(0, "PLA", "#FF0000")}, {external, make_slot(0, "PETG", "#FF0000")});
        CHECK(result.complete());
        CHECK(slot_for(result, 0) == 254);
    }
}

TEST_CASE("A slot with no reported colour matches but asks for a look", "[Fleet][FilamentMatcher]")
{
    const MatchResult result = match_filaments({make_filament(0, "PLA", "#FF0000")}, {make_slot(0, "PLA", "")});
    CHECK(result.complete());
    CHECK(result.uncertain);
}

TEST_CASE("Matching with nothing to match is complete, and with no slots nothing is", "[Fleet][FilamentMatcher]")
{
    CHECK(match_filaments({}, {make_slot(0, "PLA", "#000000")}).complete());
    CHECK(match_filaments({make_filament(0, "PLA", "#000000")}, {}).unmatched.size() == 1);
}

TEST_CASE("Sixteen filaments find their own colour among sixteen slots", "[Fleet][FilamentMatcher]")
{
    constexpr int COUNT = 16;
    const char    DIGITS[] = "0123456789ABCDEF";
    std::vector<ProjectFilament> filaments;
    std::vector<FilamentSlot>    slots;
    for (int i = 0; i < COUNT; ++i) {
        // A grey ramp, so every neighbour is tempting.
        filaments.push_back(make_filament(i, "PLA", "#" + std::string(6, DIGITS[i])));
        slots.push_back(make_slot(COUNT - 1 - i, "PLA", "#" + std::string(6, DIGITS[COUNT - 1 - i])));
    }
    const auto        started = std::chrono::steady_clock::now();
    const MatchResult result  = match_filaments(filaments, slots);
    const auto        took    = std::chrono::steady_clock::now() - started;

    REQUIRE(result.assignments.size() == std::size_t(COUNT));
    for (const SlotAssignment& assignment : result.assignments)
        CHECK(assignment.filament.index == assignment.slot.index);
    // Far more than it needs. A search that tries every pairing would take hours.
    CHECK(took < std::chrono::seconds(1));
}

TEST_CASE("A missing printer list is an empty fleet", "[Fleet][FleetStore]")
{
    const ScopedTemporaryFile path(".json");
    FleetStore                store(path.string());
    std::string               error;
    CHECK(store.load(error));
    CHECK(error.empty());
    CHECK(store.printers().empty());
}

TEST_CASE("Saved printers come back with everything they had", "[Fleet][FleetStore]")
{
    const ScopedTemporaryDir dir;
    const std::string        path = (dir.path() / "fleet.json").string();
    std::string              error;

    FleetStore    store(path);
    PrinterRecord record  = make_record("Creator \"5\"", "10.0.0.5");
    record.host_type      = "flashforge";
    record.printer_preset = "Flashforge Creator 5 Pro 0.4 nozzle";
    record.process_preset = "0.20mm Standard";
    const std::string id  = store.add(record);
    const std::string id2 = store.add(make_record("Second", "10.0.0.6"));
    CHECK(id != id2);
    REQUIRE(store.save(error));

    FleetStore again(path);
    REQUIRE(again.load(error));
    REQUIRE(again.printers().size() == 2);
    const PrinterRecord* loaded = again.find(id);
    REQUIRE(loaded != nullptr);
    CHECK(loaded->name == record.name);
    CHECK(loaded->kind == LinkKind::Flashforge);
    CHECK(loaded->host == record.host);
    CHECK(loaded->serial == record.serial);
    CHECK(loaded->access_code == record.access_code);
    CHECK(loaded->host_type == record.host_type);
    CHECK(loaded->printer_preset == record.printer_preset);
    CHECK(loaded->process_preset == record.process_preset);

    // Only the list itself is left, no half-written copy with the codes in it.
    const auto files = std::distance(boost::filesystem::directory_iterator(dir.path()), boost::filesystem::directory_iterator());
    CHECK(files == 1);
}

TEST_CASE("A broken printer list is reported and never overwritten", "[Fleet][FleetStore]")
{
    const std::string broken = GENERATE(std::string("{\"printers\": [{\"name\": \"half a fi"), std::string(),
                                        std::string(R"({"version": 99, "printers": []})"),
                                        std::string(R"({"printers": [{"kind": "toaster", "host": "10.0.0.5"}]})"));
    CAPTURE(broken);
    const ScopedTemporaryFile path(".json");
    std::ofstream(path.string(), std::ios::binary) << broken;

    FleetStore  store(path.string());
    std::string error;
    CHECK_FALSE(store.load(error));
    CHECK_FALSE(error.empty());

    store.add(make_record("New", "10.0.0.7"));
    error.clear();
    CHECK_FALSE(store.save(error));
    CHECK_FALSE(error.empty());
    CHECK(read_text(path.string()) == broken);

    // The message says to delete the file, so that has to work.
    boost::filesystem::remove(path.path());
    CHECK(store.save(error));
}

TEST_CASE("Two hand-copied entries with one id become two printers", "[Fleet][FleetStore]")
{
    const ScopedTemporaryFile path(".json");
    std::ofstream(path.string()) << R"({"printers": [
        {"id": "a", "kind": "creality", "name": "K2 left", "host": "10.0.0.1"},
        {"id": "a", "kind": "creality", "name": "K2 right", "host": "10.0.0.2"}]})";
    FleetStore  store(path.string());
    std::string error;
    REQUIRE(store.load(error));
    REQUIRE(store.printers().size() == 2);
    CHECK(store.printers()[0].id == "a");
    CHECK(store.printers()[1].id != "a");
}

TEST_CASE("Editing a printer without typing its code keeps the saved one", "[Fleet][FleetStore]")
{
    FleetStore    store("unused.json");
    PrinterRecord record = make_record("Creator", "10.0.0.5");
    record.id            = store.add(record);

    record.name = "Renamed";
    record.access_code.clear();
    REQUIRE(store.update(record));
    CHECK(store.find(record.id)->name == "Renamed");
    CHECK(store.find(record.id)->access_code == "secret42");

    record.access_code = "changed";
    REQUIRE(store.update(record));
    CHECK(store.find(record.id)->access_code == "changed");

    CHECK(store.remove(record.id));
    CHECK(store.find(record.id) == nullptr);
    CHECK_FALSE(store.remove(record.id));
    CHECK_FALSE(store.update(record));
}

TEST_CASE("A saved code goes away when asked to and never follows to another printer", "[Fleet][FleetStore]")
{
    FleetStore    store("unused.json");
    PrinterRecord record = make_record("Creator", "10.0.0.5");
    record.id            = store.add(record);
    record.access_code.clear();

    SECTION("removed on request")
    {
        REQUIRE(store.update(record, true));
        CHECK(store.find(record.id)->access_code.empty());
    }
    SECTION("another kind")
    {
        record.kind = LinkKind::Bambu;
        REQUIRE(store.update(record));
        CHECK(store.find(record.id)->access_code.empty());
    }
    SECTION("another serial")
    {
        record.serial = "SN999";
        REQUIRE(store.update(record));
        CHECK(store.find(record.id)->access_code.empty());
    }
    SECTION("the same printer at a new address keeps it")
    {
        record.host = "10.0.0.6";
        REQUIRE(store.update(record));
        CHECK(store.find(record.id)->access_code == "secret42");
    }
}

TEST_CASE("A send-only host that can't be used says why without touching the network", "[Fleet][PrinterLink]")
{
    PrinterRecord record;
    record.host      = "10.0.0.9";
    record.host_type = GENERATE(as<std::string>{}, "no_such_host", "3dprinteros", "simplyprint");
    CAPTURE(record.host_type);

    const std::unique_ptr<PrinterLink> link = make_link(record);
    REQUIRE(link != nullptr);
    const PrinterStatus status = link->poll();
    CHECK(status.state == PrinterState::Error);
    CHECK_FALSE(status.message.empty());

    const std::atomic<bool> cancelled{false};
    CHECK_FALSE(link->send({}, {}, cancelled).ok);
}

TEST_CASE("A send-only host refuses what it can't do before uploading", "[Fleet][PrinterLink]")
{
    PrinterRecord record;
    record.host      = "10.0.0.9";
    record.host_type = "flashair"; // an SD card, so there is nothing to start a print with
    const std::unique_ptr<PrinterLink> link = make_link(record);
    REQUIRE(link != nullptr);
    CHECK_FALSE(link->wants_3mf());
    CHECK_FALSE(link->can_control());
    CHECK_FALSE(link->control(JobAction::Pause).ok);

    std::atomic<bool> cancelled{false};
    SendRequest       request;
    request.file_path   = "no such file.gcode";
    request.remote_name = "part.gcode";
    CHECK_FALSE(link->send(request, {}, cancelled).ok);

    const ScopedTemporaryFile gcode(".gcode");
    std::ofstream(gcode.string()) << "G28\n";
    request.file_path = gcode.string();
    request.start     = true;
    CHECK_FALSE(link->send(request, {}, cancelled).ok);

    request.start = false;
    cancelled     = true;
    CHECK_FALSE(link->send(request, {}, cancelled).ok);
}
