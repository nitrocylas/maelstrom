#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <fstream>
#include <string>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include "slic3r/Fleet/SliceNotes.hpp"
#include "test_utils.hpp"

using namespace Slic3r::Fleet;

namespace {

// What his Creator 5 Pro had when the Mortal Kombat cover tore its tower off: one nozzle at 0.9, the others at 0.4.
SliceNotes creator(const std::string& z_hop, const std::string& wall = "rib")
{
    return {{"nozzle_diameter", "0.4, 0.4, 0.4, 0.4"}, {"z_hop", z_hop}, {"enable_prime_tower", "1"}, {"wipe_tower_wall_type", wall}, {"prime_tower_width", "40"}};
}

bool is_fine(const std::vector<SliceCheck>& checks, const std::string& key)
{
    const auto found = std::find_if(checks.begin(), checks.end(), [&key](const SliceCheck& check) { return check.key == key; });
    REQUIRE(found != checks.end());
    CHECK_FALSE(found->title.empty());
    return found->ok;
}

std::string write(const boost::filesystem::path& path, const std::string& text)
{
    std::ofstream(path.string(), std::ios::binary) << text;
    return path.string();
}

} // namespace

TEST_CASE("Nozzles that lift unevenly are pointed out", "[Fleet][SliceNotes]")
{
    CHECK_FALSE(is_fine(check_slice(creator("0.9, 0.4, 0.4, 0.4"), 3, 180), "z_hop"));
    CHECK(is_fine(check_slice(creator("0.9, 0.9, 0.9, 0.9"), 3, 180), "z_hop"));

    // A filament's own lift goes before the nozzle's.
    SliceNotes own        = creator("0.9, 0.4, 0.4, 0.4");
    own["filament_z_hop"] = "0.8, 0.8, 0.8";
    CHECK(is_fine(check_slice(own, 3, 180), "z_hop"));
    own["filament_z_hop"] = "nil, 0.9, nil";
    CHECK_FALSE(is_fine(check_slice(own, 3, 180), "z_hop"));
}

TEST_CASE("Without a tower it says where the colours start", "[Fleet][SliceNotes]")
{
    SliceNotes notes            = creator("0.9");
    notes["enable_prime_tower"] = "0";
    const auto in_supports      = [&notes] {
        for (const SliceCheck& check : check_slice(notes, 3, 180))
            if (check.key == "tower")
                return check.text.find("in the supports") != std::string::npos;
        return false;
    };
    CHECK_FALSE(in_supports());
    notes["enable_support"]     = "1";
    notes["flush_into_support"] = "1";
    notes["support_filament"]   = "0";
    CHECK(in_supports());
    notes["support_filament"] = "2";
    CHECK_FALSE(in_supports());
    CHECK_FALSE(is_fine(check_slice(notes, 3, 180), "tower"));
}

TEST_CASE("A tower that may come loose is pointed out", "[Fleet][SliceNotes]")
{
    CHECK(is_fine(check_slice(creator("0.9"), 3, 180), "tower"));
    CHECK_FALSE(is_fine(check_slice(creator("0.9", "rectangle"), 3, 50), "tower"));

    SliceNotes k2         = creator("0.4", "rectangle");
    k2["nozzle_diameter"] = "0.4";
    CHECK(is_fine(check_slice(k2, 3, 180), "tower"));
    k2["prime_tower_width"] = "15";
    CHECK_FALSE(is_fine(check_slice(k2, 3, 180), "tower"));
    k2["enable_prime_tower"] = "0";
    CHECK_FALSE(is_fine(check_slice(k2, 3, 180), "tower"));
}

TEST_CASE("One filament needs no checks", "[Fleet][SliceNotes]")
{
    CHECK(check_slice(creator("0.9, 0.4, 0.4, 0.4"), 1, 180).empty());
    CHECK(check_slice({}, 3, 180).empty());
}

TEST_CASE("Settings are read for the filaments that print", "[Fleet][SliceNotes]")
{
    ScopedTemporaryDir dir;
    SliceRequest       request;
    request.machine_json   = write(dir.path() / "machine.json", R"({"name": "Creator", "z_hop": ["0.9", "0.4"], "nozzle_diameter": ["0.4", "0.4"]})");
    request.process_json   = write(dir.path() / "process.json", R"({"name": "0.2 fast", "layer_height": "0.2", "enable_prime_tower": "1"})");
    request.filament_jsons = {write(dir.path() / "1.json", R"({"nozzle_temperature": ["210"], "hot_plate_temp": ["55"]})"),
                              write(dir.path() / "2.json", R"({"nozzle_temperature": ["240"], "hot_plate_temp": ["70"]})"),
                              write(dir.path() / "3.json", R"({"nozzle_temperature": ["220"], "hot_plate_temp": ["65"]})")};
    const SliceNotes notes = read_slice_notes(request, {0, 2});
    CHECK(notes.at("z_hop") == "0.9, 0.4");
    CHECK(notes.at("nozzle_temperature") == "210, 220");
    CHECK(notes.at("layer_height") == "0.2");
    CHECK(notes.at("printer_preset") == "Creator");
    CHECK(notes.count("wall_loops") == 0);

    request.process_json = (dir.path() / "gone.json").string();
    CHECK_NOTHROW(read_slice_notes(request, {0, 7}));
}

TEST_CASE("Only what changed between two prints is listed", "[Fleet][SliceNotes]")
{
    const std::vector<NoteDifference> found = compare_notes({{"z_hop", "0.4"}, {"layer_height", "0.2"}}, {{"z_hop", "0.9"}, {"layer_height", "0.2"}, {"brim_width", "5"}});
    REQUIRE(found.size() == 2);
    CHECK(found[0].key == "brim_width");
    CHECK(found[0].before.empty());
    CHECK(found[1].before == "0.4");
    CHECK(found[1].after == "0.9");
}

TEST_CASE("Unprimed nozzle changes are asked about", "[Fleet][SliceNotes]")
{
    CHECK_FALSE(check_priming({}, 0, 3303));
    CHECK_FALSE(check_priming({}, 0, 0));

    // The Deadpool covers that came loose
    const std::optional<SliceCheck> deadpool = check_priming({}, 3189, 3303);
    REQUIRE(deadpool);
    CHECK(deadpool->key == "unprimed");
    CHECK_FALSE(deadpool->ok);
    CHECK(deadpool->text.find("3189 of 3303") == 0);
    CHECK(deadpool->text.find("prime tower") != std::string::npos);

    // A handful passes, one in 20 of them too
    CHECK(check_priming({}, 10, 40)->ok);
    CHECK_FALSE(check_priming({}, 11, 40)->ok);
    CHECK(check_priming({}, 150, 3000)->ok);
    CHECK_FALSE(check_priming({}, 151, 3000)->ok);
}

TEST_CASE("Unprimed nozzle changes come with what helps on that plate", "[Fleet][SliceNotes]")
{
    const auto text = [](const SliceNotes& notes) { return check_priming(notes, 300, 300)->text; };
    const std::string thin_supports = text({{"enable_support", "1"}, {"flush_into_support", "1"}, {"print_sequence", "by layer"}});
    CHECK(thin_supports.find("too thin") != std::string::npos);
    CHECK(thin_supports.find("Honeycomb walls") != std::string::npos);
    // They were not asked to take any
    CHECK(text({{"enable_support", "1"}, {"flush_into_support", "0"}}).find("too thin") == std::string::npos);
    CHECK(text({{"enable_support", "0"}, {"flush_into_support", "1"}}).find("too thin") == std::string::npos);

    const std::string by_object = text({{"print_sequence", "by object"}, {"enable_support", "1"}, {"flush_into_support", "1"}});
    CHECK(by_object.find("Print by layer") != std::string::npos);
    CHECK(by_object.find("purge block") == std::string::npos);
}
