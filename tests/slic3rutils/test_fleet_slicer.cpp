// The parts of the Fleet slicer that work without starting a slicer: the command line it
// builds, and what it reads back out of a sliced 3mf.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/Fleet/FleetSlicer.hpp"
#include "test_utils.hpp"

#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Fleet;
using Catch::Matchers::WithinAbs;

namespace {

void write_text(const ScopedTemporaryFile& file, const std::string& text)
{
    boost::nowide::ofstream out(file.string());
    out << text;
}

// The value after a "--key value" pair, or nothing.
std::string value_of(const std::vector<std::string>& arguments, const std::string& key)
{
    const auto it = std::find(arguments.begin(), arguments.end(), key);
    return it == arguments.end() || it + 1 == arguments.end() ? std::string() : *(it + 1);
}

bool contains(const std::vector<std::string>& arguments, const std::string& argument)
{
    return std::find(arguments.begin(), arguments.end(), argument) != arguments.end();
}

void write_sliced_3mf(const std::string& path, const std::string& entry, const std::string& text)
{
    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    REQUIRE(open_zip_writer(&archive, path));
    REQUIRE(mz_zip_writer_add_mem(&archive, entry.c_str(), text.data(), text.size(), MZ_DEFAULT_COMPRESSION));
    REQUIRE(mz_zip_writer_finalize_archive(&archive));
    REQUIRE(close_zip_writer(&archive));
}

const char* const TWO_PLATES = R"(<?xml version="1.0" encoding="UTF-8"?>
<config>
  <header><header_item key="X-BBL-Client-Type" value="slicer"/></header>
  <plate>
    <metadata key="index" value="1"/>
    <metadata key="prediction" value="60"/>
    <metadata key="weight" value="1.00"/>
    <filament id="1" type="PLA" color="#111111" used_m="0.3" used_g="1.00"/>
  </plate>
  <plate>
    <metadata key="index" value="2"/>
    <metadata key="prediction" value="5400"/>
    <metadata key="weight" value="42.50"/>
    <filament id="2" type="PETG" color="#ff8800" used_m="10" used_g="30.25"/>
    <filament id="4" type="PLA" color="#FFFFFF" used_m="4" used_g="12.25"/>
  </plate>
</config>)";

} // namespace

TEST_CASE("The slice command names the plate, the presets and the project", "[Fleet]")
{
    SliceRequest request;
    request.project_path   = "C:\\My Jobs\\benchy.3mf";
    request.work_dir       = "C:\\My Jobs\\job-1";
    request.machine_json   = "C:\\My Jobs\\job-1\\machine.json";
    request.process_json   = "C:\\My Jobs\\job-1\\process.json";
    request.filament_jsons = {"C:/jobs/filament_1.json", "C:/jobs/filament_2.json"};
    request.plate          = 3;

    const std::vector<std::string> arguments = slice_arguments(request);

    CHECK(value_of(arguments, "--slice") == "3");
    CHECK(value_of(arguments, "--outputdir") == "C:/My Jobs/job-1");
    CHECK(value_of(arguments, "--load-filaments") == "C:/jobs/filament_1.json;C:/jobs/filament_2.json");
    CHECK(arguments.back() == "C:/My Jobs/benchy.3mf");

    std::vector<std::string> settings;
    REQUIRE(unescape_strings_cstyle(value_of(arguments, "--load-settings"), settings));
    CHECK(settings == std::vector<std::string>{"C:/My Jobs/job-1/machine.json", "C:/My Jobs/job-1/process.json"});
}

TEST_CASE("The slice command passes on the project's colours", "[Fleet]")
{
    ScopedTemporaryFile black(".json"), white(".json");
    write_text(black, R"({"name": "Generic PLA", "filament_colour": ["#000000"]})");
    write_text(white, R"({"name": "Generic PLA", "filament_colour": ["#FFFFFF"]})");

    SliceRequest request;
    request.filament_jsons = {black.string(), white.string()};

    std::vector<std::string> colors;
    REQUIRE(unescape_strings_cstyle(value_of(slice_arguments(request), "--filament-colour"), colors));
    CHECK(colors == std::vector<std::string>{"#000000", "#FFFFFF"});
}

TEST_CASE("The slice command leaves colours out when one of them is missing", "[Fleet]")
{
    ScopedTemporaryFile black(".json"), unknown(".json");
    write_text(black, R"({"filament_colour": ["#000000"]})");
    write_text(unknown, R"({"name": "Generic PLA"})");

    SliceRequest request;
    request.filament_jsons = {black.string(), unknown.string()};

    CHECK_FALSE(contains(slice_arguments(request), "--filament-colour"));
}

TEST_CASE("The slice command overrides the build plate only when the process file names one", "[Fleet]")
{
    ScopedTemporaryFile with_bed(".json"), without_bed(".json");
    write_text(with_bed, R"({"curr_bed_type": "Textured PEI Plate"})");
    write_text(without_bed, R"({"layer_height": "0.2"})");

    SliceRequest request;
    request.process_json = with_bed.string();
    CHECK(contains(slice_arguments(request), "--curr-bed-type=Textured PEI Plate"));

    request.process_json = without_bed.string();
    const std::vector<std::string> arguments = slice_arguments(request);
    CHECK(std::none_of(arguments.begin(), arguments.end(),
                       [](const std::string& argument) { return argument.rfind("--curr-bed-type", 0) == 0; }));
}

TEST_CASE("Slice info is read for the plate that was sliced, with filaments counted from zero", "[Fleet]")
{
    ScopedTemporaryFile file(".gcode.3mf");
    write_sliced_3mf(file.string(), "Metadata/slice_info.config", TWO_PLATES);

    SliceOutput output;
    REQUIRE(read_slice_info(file.string(), 2, output));

    CHECK(output.seconds == 5400);
    CHECK_THAT(output.grams, WithinAbs(42.5, 1e-6));
    REQUIRE(output.filaments.size() == 2);
    CHECK(output.filaments[0].index == 1);
    CHECK(output.filaments[0].material == "PETG");
    CHECK(output.filaments[0].color == "#FF8800");
    CHECK_THAT(output.filaments[0].grams, WithinAbs(30.25, 1e-6));
    CHECK(output.filaments[1].index == 3);
}

TEST_CASE("The waste of a slice is the purge and the tower of every filament", "[Fleet]")
{
    ScopedTemporaryFile file(".json");
    write_text(file, R"({
        "layers": [{"z": 0.2, "features": {"Prime tower": {"weight": 99}}}],
        "objects": [],
        "summary": {"filament_changes": 84, "filaments": [
            {"id": 1, "prime_tower": {"volume": 1, "weight": 4.5}, "flush": {"volume": 1, "weight": 10}},
            {"id": 3, "prime_tower": {"volume": 1, "weight": 1.5}, "flush": {"volume": 0, "weight": 0}}]}})");

    SliceOutput output;
    REQUIRE(read_waste(file.string(), output));
    CHECK(output.filament_changes == 84);
    CHECK_THAT(output.waste_grams, WithinAbs(16, 1e-6));
}

TEST_CASE("Statistics that are missing or incomplete leave the waste unknown", "[Fleet]")
{
    ScopedTemporaryFile other(".json"), cut_off(".json");
    write_text(other, R"({"summary": {"filament_changes": 2, "filaments": [{"id": 1}]}})");
    write_text(cut_off, R"({"summary": {"filament_ch)");

    SliceOutput output;
    CHECK_FALSE(read_waste(other.string(), output));
    CHECK_FALSE(read_waste(cut_off.string(), output));
    CHECK_FALSE(read_waste("no such file.json", output));
    CHECK(output.waste_grams < 0);
    CHECK(output.filament_changes < 0);
}

TEST_CASE("The slice command asks for the statistics", "[Fleet]")
{
    CHECK(contains(slice_arguments(SliceRequest()), "--export-statistics=1"));
}

TEST_CASE("A second slice starts only with enough free memory", "[Fleet]")
{
    constexpr std::uint64_t GIGABYTE = 1024ull * 1024 * 1024;
    CHECK(may_start_slice(0, GIGABYTE));
    CHECK(may_start_slice(1, 16 * GIGABYTE));
    CHECK_FALSE(may_start_slice(1, 3 * GIGABYTE));
    CHECK(may_start_slice(1, std::nullopt));
    CHECK_FALSE(may_start_slice(2, 64 * GIGABYTE));
}

TEST_CASE("Slice info of a plate that isn't in the file is refused", "[Fleet]")
{
    ScopedTemporaryFile file(".gcode.3mf");
    write_sliced_3mf(file.string(), "Metadata/slice_info.config", TWO_PLATES);

    SliceOutput output;
    CHECK_FALSE(read_slice_info(file.string(), 7, output));
    CHECK(output.filaments.empty());
}

TEST_CASE("Slice info that is missing or cut off is refused", "[Fleet]")
{
    SliceOutput output;

    ScopedTemporaryFile unsliced(".3mf");
    write_sliced_3mf(unsliced.string(), "3D/3dmodel.model", "<model/>");
    CHECK_FALSE(read_slice_info(unsliced.string(), 1, output));

    ScopedTemporaryFile cut_off(".3mf");
    write_sliced_3mf(cut_off.string(), "Metadata/slice_info.config", "<config><plate><metadata key=");
    CHECK_FALSE(read_slice_info(cut_off.string(), 1, output));

    CHECK_FALSE(read_slice_info("no such file.gcode.3mf", 1, output));
}

TEST_CASE("The slicer says what it moved", "[Fleet]")
{
    std::istringstream moved("[2026-12-19 18:00:00] [warning] plate 1\n" + std::string(TOWER_MOVED_MARK) + "\r\nmore\n");
    CHECK(was_said(moved, TOWER_MOVED_MARK));
    CHECK_FALSE(was_said(moved, PARTS_MOVED_MARK));
    CHECK(was_said(moved, TOWER_MOVED_MARK)); // asked again, after reading to the end
    std::istringstream silent("[2026-12-19 18:00:00] [warning] plate 1\nmore\n");
    CHECK_FALSE(was_said(silent, TOWER_MOVED_MARK));
}

TEST_CASE("The slicer says how many nozzle changes went unprimed", "[Fleet]")
{
    std::istringstream said("[warning] plate 1\n" + std::string(UNPRIMED_MARK) + " 3189 3303\r\nmore\n");
    const UnprimedChanges deadpool = read_unprimed(said);
    CHECK(deadpool.unprimed == 3189);
    CHECK(deadpool.swaps == 3303);

    std::istringstream silent("[warning] plate 1\nmore\n");
    CHECK(read_unprimed(silent).unprimed == 0);
    CHECK(read_unprimed(silent).swaps == 0);

    // Numbers that can't be right are ignored
    std::istringstream broken(std::string(UNPRIMED_MARK) + " 40 12\n" + UNPRIMED_MARK + " lots\n");
    CHECK(read_unprimed(broken).unprimed == 0);
}

TEST_CASE("The slicer's own warnings are picked out of its log", "[Fleet]")
{
    CHECK(read_warning("[2026-12-21 16:12:21] [warning] got warnings: bottom frame is too close to others, and collisions may be caused.\r") ==
          "bottom frame is too close to others, and collisions may be caused.");
    CHECK(read_warning("plate 1: found NON_CRITICAL slicing warnings: It seems object lid has large overhangs.") ==
          "It seems object lid has large overhangs.");
    CHECK(read_warning("plate 1: found slicing warnings: An empty layer was found, no_check=0") == "An empty layer was found");

    CHECK(read_warning("default_status_callback: percent=15, warning_step=-1, message=Generating walls, message_type=0").empty());
    // Told with its numbers by check_priming()
    CHECK(read_warning("plate 1: found NON_CRITICAL slicing warnings: 971 of 2909 nozzle changes have too little room to prime, the first at height 85.85.").empty());
}

TEST_CASE("A warning of several lines arrives whole", "[Fleet]")
{
    const std::string text = "The XY compensation isn't used.\nThe object is painted.";
    CHECK(read_warning("plate 1: found NON_CRITICAL slicing warnings: " + on_one_line(text)) == "The XY compensation isn't used. The object is painted.");
}

TEST_CASE("A conflict names the two that would print into each other", "[Fleet][H2C]")
{
    CHECK(read_conflict("[error] gcode path conflicts found between bottom frame and Gears top frame one colour\r") ==
          "bottom frame and Gears top frame one colour would print into each other, or their supports would. Move them further apart.");
    CHECK(read_conflict("gcode path conflicts found between WipeTower and PS5 Slim Cover") ==
          "The prime tower and PS5 Slim Cover would print into each other. Move them further apart.");
    CHECK(read_conflict("gcode path conflicts check takes 0.2 secs.").empty());
}

TEST_CASE("The part a nozzle can't reach is read from the slicer's errors", "[Fleet][H2C]")
{
    std::istringstream said("warning: something else\n[fleet] out of reach: top frame is too tall.\r\n");
    CHECK(read_out_of_reach(said) == "top frame is too tall.");
    std::istringstream silent("[fleet] prime tower moved to a free spot\n");
    CHECK(read_out_of_reach(silent).empty());
}

TEST_CASE("The slice command says which head prints what", "[Fleet][H2C]")
{
    SliceRequest request;
    CHECK_FALSE(contains(slice_arguments(request), "--filament-map"));
    request.heads = {1, 2, 2};
    CHECK(value_of(slice_arguments(request), "--filament-map-mode") == "Manual");
    CHECK(value_of(slice_arguments(request), "--filament-map") == "1,2,2");
}

TEST_CASE("Slice info tells the head and the nozzle group of every colour", "[Fleet][H2C]")
{
    ScopedTemporaryFile file(".gcode.3mf");
    write_sliced_3mf(file.string(), "Metadata/slice_info.config", R"(<?xml version="1.0" encoding="UTF-8"?>
<config><plate><metadata key="index" value="1"/><metadata key="filament_maps" value="2 1 2"/>
<filament id="1" type="PLA" color="#C8102E" used_g="5" group_id="1"/><filament id="2" type="PLA" color="#FFFFFF" used_g="5" group_id="0"/>
<nozzle id="0" extruder_id="1" nozzle_diameter="0.4" volume_type="Standard"/>
<nozzle id="1" extruder_id="2" nozzle_diameter="0.4" volume_type="High Flow"/></plate></config>)");
    SliceOutput output;
    REQUIRE(read_slice_info(file.string(), 1, output));
    REQUIRE(output.filaments.size() == 2);
    CHECK(output.filaments[0].head == 0); // right
    CHECK(output.filaments[1].head == 1); // left
    CHECK(output.filaments[0].nozzle_group == 1);
    CHECK(output.filaments[1].nozzle_group == 0);
    REQUIRE(output.nozzle_groups.size() == 2);
    CHECK(output.nozzle_groups[1].extruder == 2);
    CHECK(output.nozzle_groups[1].diameter == "0.4");
    CHECK(output.nozzle_groups[1].flow == "High Flow");
}
