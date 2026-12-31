#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

#include <boost/algorithm/string/replace.hpp>

#include "slic3r/Fleet/TowerCheck.hpp"

using namespace Slic3r::Fleet;

namespace {

// A solid 20 x 10 mm block out of 0.5 mm lines, and what the nozzle does on it in every layer.
std::string tower_gcode(const std::string& extra, double flow = 1.0, int layers = 120)
{
    std::ostringstream gcode;
    const double       e = 20 * 0.5 * 0.2 / 2.40528 * flow;
    for (int layer = 1; layer <= layers; ++layer) {
        const double z = layer * 0.2;
        gcode << ";LAYER_CHANGE\n;Z:" << z << "\n;TYPE:Outer wall\nG1 X100 Y100 F9000\nG1 Z" << z << "\nG1 X150 Y100 E2 F9000\n";
        gcode << "G1 X50 Y50 F30000\n;TYPE:Prime tower\n;WIDTH:0.5\n";
        for (int row = 0; row < 20; ++row)
            gcode << "G1 X" << (row % 2 ? 50 : 70) << " E" << e << " F3600\nG1 Y" << 50 + (row + 1) * 0.5 << "\n";
        std::string here = extra;
        for (size_t at; (at = here.find("{up}")) != std::string::npos;)
            here.replace(at, 4, std::to_string(z + 0.9));
        gcode << here << ";TYPE:Inner wall\nG1 X100 Y100 F30000\n";
    }
    return gcode.str();
}

TowerMoves trace(const std::string& gcode)
{
    std::istringstream text(gcode);
    return trace_tower(text);
}

TowerMoves tower(const std::string& extra, double flow = 1.0, int layers = 120) { return trace(tower_gcode(extra, flow, layers)); }

// The same file the way it is written for a P1S.
std::string in_bambu_spelling(std::string gcode)
{
    boost::replace_all(gcode, ";LAYER_CHANGE", "; CHANGE_LAYER");
    boost::replace_all(gcode, ";Z:", "; Z_HEIGHT: ");
    boost::replace_all(gcode, ";TYPE:", "; FEATURE: ");
    boost::replace_all(gcode, ";WIDTH:", "; LINE_WIDTH: ");
    return gcode;
}

const std::string RUB = "G1 E-0.8 F1800\nG1 X52 Y51 F600\nG1 X53.5 F240\n";

} // namespace

TEST_CASE("A P1S file is checked like any other", "[Fleet][TowerCheck]")
{
    std::string infill;
    for (int row = 0; row < 10; ++row)
        infill += "G1 X45 Y" + std::to_string(51 + row) + " F30000\nG1 X75 E1 F6000\n";
    for (const std::string& gcode : {tower_gcode(""), tower_gcode(RUB), tower_gcode("", 1.3), tower_gcode(";TYPE:Sparse infill\n" + infill)}) {
        const TowerMoves own = trace(gcode), bambu = trace(in_bambu_spelling(gcode));
        CHECK(bambu.layers == 120);
        CHECK(bambu.rubs == own.rubs);
        CHECK(bambu.drags == own.drags);
        CHECK(bambu.in_parts == own.in_parts);
        CHECK(bambu.fullest == Catch::Approx(own.fullest));
    }
}

TEST_CASE("Touching the tower is only a problem with several nozzles", "[Fleet][TowerCheck]")
{
    const std::string one = "; nozzle_diameter = 0.4\n", four = "; nozzle_diameter = 0.4,0.4,0.4,0.4\n";
    const TowerMoves  k2  = trace(tower_gcode(RUB) + one);
    CHECK(k2.is_safe());
    CHECK(describe(k2).find("rubs") == std::string::npos);
    CHECK_FALSE(trace(tower_gcode(RUB) + four).is_safe());
    CHECK_FALSE(trace(tower_gcode("G1 X70 Y58 F7200\n") + four).is_safe());
    // What ruins a print on any printer still counts.
    CHECK_FALSE(trace(tower_gcode("", 1.3) + one).is_safe());
}

TEST_CASE("A tower nobody touches is fine", "[Fleet][TowerCheck]")
{
    const TowerMoves moves = tower("");
    CHECK(moves.layers == 120);
    CHECK(moves.rubs == 0);
    CHECK(moves.drags == 0);
    CHECK(moves.fullest == Catch::Approx(1.0).margin(0.1));
    CHECK(moves.is_safe());
}

TEST_CASE("Rubbing one spot in every layer is found", "[Fleet][TowerCheck]")
{
    const TowerMoves moves = tower("G1 E-0.8 F1800\nG1 X52 Y51 F600\nG1 X53.5 F240\n");
    CHECK(moves.rubs == 240);
    CHECK_FALSE(moves.is_safe());
    CHECK(describe(moves).find("rubs") != std::string::npos);
}

TEST_CASE("Crossing the tower counts only when the nozzle isn't lifted", "[Fleet][TowerCheck]")
{
    const TowerMoves dragged = tower("G1 X70 Y58 F7200\n");
    CHECK(dragged.drags == 120);
    CHECK_FALSE(dragged.is_safe());
    CHECK(tower("G1 Z{up}\nG1 X70 Y58 F7200\n").is_safe());
}

TEST_CASE("A tower that gets too much plastic is found before it grows into the nozzle", "[Fleet][TowerCheck]")
{
    const TowerMoves moves = tower("", 1.3);
    CHECK(moves.fullest == Catch::Approx(1.3).margin(0.12));
    CHECK_FALSE(moves.is_safe());
    CHECK(describe(moves).find("too much plastic") != std::string::npos);
}

TEST_CASE("A tower printed into a part is refused", "[Fleet][TowerCheck]")
{
    // The tower block (X 50-70, Y 50-60) with a part's infill crossing right through it, like the lost K2 plate.
    std::string infill;
    for (int row = 0; row < 10; ++row)
        infill += "G1 X45 Y" + std::to_string(51 + row) + " F30000\nG1 X75 E1 F6000\n";
    const TowerMoves moves = tower(";TYPE:Sparse infill\n" + infill);
    CHECK(moves.in_parts == 120);
    CHECK_FALSE(moves.is_safe());
    CHECK(describe(moves).find("printed into a part") != std::string::npos);
}

TEST_CASE("A part right next to the tower is fine", "[Fleet][TowerCheck]")
{
    // A wall along the tower's edge shares a few squares on the line between them, nothing more.
    const TowerMoves moves = tower(";TYPE:Outer wall\nG1 X71 Y50 F30000\nG1 Y60 E1 F3000\n");
    CHECK(moves.in_parts == 0);
    CHECK(moves.is_safe());
}

TEST_CASE("The skirt may run past the tower", "[Fleet][TowerCheck]")
{
    CHECK(tower(";TYPE:Skirt\nG1 X45 Y55 F30000\nG1 X75 E1 F3000\n").in_parts == 0);
}

TEST_CASE("A print without a tower has nothing to check", "[Fleet][TowerCheck]")
{
    std::istringstream text(";Z:0.2\n;TYPE:Outer wall\nG1 X10 Y10 F600\nG1 X20 E1\n");
    CHECK_FALSE(trace_tower(text).has_tower());
    CHECK_FALSE(trace_tower(std::string("D:/nothing/here.gcode")).has_tower());
}

// Says what the check finds in a real file. Set FLEET_GCODE to it and ask for [live].
TEST_CASE("The tower of a real file", "[.][live]")
{
    const char* path = std::getenv("FLEET_GCODE");
    if (path == nullptr)
        SKIP("FLEET_GCODE isn't set");
    const TowerMoves moves = trace_tower(std::string(path));
    std::cout << moves.layers << " layers, one nozzle " << moves.one_nozzle << ", rubs " << moves.rubs << ", drags " << moves.drags << ", fullest "
              << moves.fullest << ", in parts " << moves.in_parts << ": " << (moves.is_safe() ? "fine, " : "WARNS, ") << describe(moves) << std::endl;
}
