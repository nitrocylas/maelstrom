#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <sstream>
#include <string>

#include <boost/filesystem/operations.hpp>
#include <nlohmann/json.hpp>

#include "slic3r/Fleet/LayerMap.hpp"
#include "slic3r/GUI/LayerFix.hpp"
#include "test_utils.hpp"

using namespace Slic3r;
using namespace Slic3r::Fleet;

namespace {

// 100 bytes of start code, then layers of 100 bytes each.
std::string gcode(int layers, const std::string& marker = ";LAYER_CHANGE")
{
    std::string text = std::string(99, 'M') + "\n";
    for (int layer = 0; layer < layers; ++layer)
        text += marker + "\n" + std::string(98 - marker.size(), 'G') + "\n";
    return text;
}

LayerMap nine_layers()
{
    std::istringstream text(gcode(9));
    return LayerMap::read_gcode(text);
}

} // namespace

TEST_CASE("The layer follows from how far the file is", "[Fleet][LayerMap]")
{
    const LayerMap map = nine_layers();
    REQUIRE(map.count() == 9);
    CHECK(map.layer_at(0.05, 0, 3) == 0); // still warming up, whatever the printer says
    CHECK(map.layer_at(0.1, 0, 0) == 1);
    CHECK(map.layer_at(0.55, 0, 2) == 5);
    CHECK(map.layer_at(1., 0, 4) == 9);
}

TEST_CASE("With a rounded percentage the printer's own count decides within it", "[Fleet][LayerMap]")
{
    const LayerMap map = nine_layers();
    CHECK(map.layer_at(0.5, 0.2, 5) == 5);
    CHECK(map.layer_at(0.5, 0.2, 4) == 4);
    CHECK(map.layer_at(0.5, 0.2, 9) == 6);
    CHECK(map.layer_at(0.5, 0.2, 1) == 4);
}

TEST_CASE("Layers are found in both kinds of G-code and survive being saved", "[Fleet][LayerMap]")
{
    std::istringstream text(gcode(4, "; CHANGE_LAYER"));
    const LayerMap     map = LayerMap::read_gcode(text);
    REQUIRE(map.count() == 4);

    ScopedTemporaryDir dir;
    const std::string  path = (dir.path() / "layers.json").string();
    REQUIRE(map.save(path));
    const LayerMap same = LayerMap::load(path);
    REQUIRE(same.count() == 4);
    CHECK(same.layer_at(0.5, 0, 0) == map.layer_at(0.5, 0, 0));

    CHECK(LayerMap::load((dir.path() / "nothing.json").string()).empty());
    std::ofstream(path) << "{\"starts\": [0.5, 0.2]}";
    CHECK(LayerMap::load(path).empty());
    std::ofstream(path) << "half a fi";
    CHECK(LayerMap::load(path).empty());
}

TEST_CASE("A printer's count is corrected for the print we sent, and only for that", "[Fleet][LayerFix]")
{
    ScopedTemporaryDir           dir;
    const GUI::PlatePictureStore store(dir.path());
    PrinterRecord                record;
    record.id         = "creator";
    record.kind       = LinkKind::Flashforge;
    const auto folder = store.printer(record.id);
    boost::filesystem::create_directories(folder);
    std::ofstream((folder / "set.json").string()) << nlohmann::json{{"title", "cover"}, {"source", ""}, {"bed", {256, 256}}, {"height", 2}, {"plates", 1}}.dump();
    REQUIRE(nine_layers().save((folder / GUI::LAYERS_FILE).string()));
    const auto fix = GUI::layer_fix(store);

    PrinterStatus status;
    status.state        = PrinterState::Printing;
    status.job_name     = "cover.gcode.3mf";
    status.progress     = 0.75;
    status.layer        = 4;
    status.total_layers = 9;
    SECTION("ours")
    {
        fix(record, status);
        CHECK(status.layer == 7);
        status.progress = 0.85;
        fix(record, status);
        CHECK(status.layer == 8);
    }
    SECTION("another print")
    {
        status.job_name = "grip.gcode.3mf";
        fix(record, status);
        CHECK(status.layer == 4);
    }
    SECTION("the same name sliced differently")
    {
        status.total_layers = 20;
        fix(record, status);
        CHECK(status.layer == 4);
    }
    SECTION("a printer whose percentage is one of the time")
    {
        record.kind = LinkKind::Bambu;
        fix(record, status);
        CHECK(status.layer == 4);
    }
    SECTION("the next print on the same printer")
    {
        fix(record, status);
        std::istringstream other(gcode(4));
        REQUIRE(LayerMap::read_gcode(other).save((folder / GUI::LAYERS_FILE).string()));
        status.total_layers = 4;
        fix(record, status);
        CHECK(status.layer == 3);
    }
}
