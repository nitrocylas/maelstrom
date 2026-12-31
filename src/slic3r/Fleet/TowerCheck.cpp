#include "TowerCheck.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <istream>
#include <map>
#include <set>
#include <utility>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/nowide/fstream.hpp>

namespace Slic3r::Fleet {

namespace {

constexpr double LONG_WAY       = 4.0;  // mm. Shorter ones are the steps between its own lines
constexpr double SLOW           = 900;  // mm/min, nothing travels that slowly unless it is meant to rub
constexpr double ABOVE          = 0.3;  // mm over the layer, so it is lifted
constexpr double CELL           = 1.0;  // mm, of the grid the plastic is added up on
constexpr double STEP           = 0.25; // mm
constexpr double FILAMENT_AREA  = 3.14159265358979 * 1.75 * 1.75 / 4.;
constexpr int    LAYERS_AT_ONCE = 50;   // the lines change direction, a single layer says nothing
// The odd move in thousands of layers doesn't pull a tower down, one in every layer does.
constexpr double OFTEN          = 0.05; // per layer
constexpr double TOO_FULL       = 1.15;
// 1 mm squares the tower and a part may share on one layer. A tower standing right next to a part shares a few along
// the edge; one printed into a part shares hundreds (793 on the lost K2 plate).
constexpr size_t SHARED_SQUARES = 10;

struct Words
{
    double x, y, z, e = 0, f;
    bool   has_e = false;
};

Words read_words(const std::string& line, Words words)
{
    words.e     = 0;
    words.has_e = false;
    for (const char* at = line.c_str() + 2; *at != '\0' && *at != ';'; ++at) {
        double* to = *at == 'X' ? &words.x : *at == 'Y' ? &words.y : *at == 'Z' ? &words.z : *at == 'F' ? &words.f : *at == 'E' ? &words.e : nullptr;
        if (to == nullptr)
            continue;
        words.has_e |= *at == 'E';
        *to = std::strtod(at + 1, nullptr);
    }
    return words;
}

class Plastic
{
public:
    void add(const Words& from, const Words& to, double way, double width)
    {
        const int    steps = std::max(1, int(way / STEP)), across = std::max(1, int(std::lround(width / STEP)));
        const double side_x = -(to.y - from.y) / way, side_y = (to.x - from.x) / way;
        const double share = to.e * FILAMENT_AREA / steps / across;
        for (int i = 0; i < steps; ++i)
            for (int j = 0; j < across; ++j) {
                const double along = (i + 0.5) / steps, side = ((j + 0.5) / across - 0.5) * width;
                m_cells[{int(std::floor((from.x + (to.x - from.x) * along + side_x * side) / CELL)),
                         int(std::floor((from.y + (to.y - from.y) * along + side_y * side) / CELL))}] += share;
            }
    }

    double fullest(double room) const
    {
        double most = 0;
        for (const auto& [cell, volume] : m_cells)
            most = std::max(most, volume);
        return room > 0 ? most / (CELL * CELL * room) : 0;
    }

    void clear() { m_cells.clear(); }

private:
    std::map<std::pair<int, int>, double> m_cells; // mm3
};

using Squares = std::set<std::pair<int, int>>;

void mark(Squares& squares, const Words& from, const Words& to, double way)
{
    const int steps = std::max(1, int(way / (CELL / 2)));
    for (int i = 0; i <= steps; ++i) {
        const double along = double(i) / steps;
        squares.insert({int(std::floor((from.x + (to.x - from.x) * along) / CELL)), int(std::floor((from.y + (to.y - from.y) * along) / CELL))});
    }
}

// What follows a label, in the slicer's own spelling or in the one for Bambu's printers. Null for another line.
const char* after_label(const std::string& line, const char* own, const char* bambu)
{
    for (const char* label : {own, bambu})
        if (boost::starts_with(line, label))
            return line.c_str() + std::strlen(label);
    return nullptr;
}

// Skirt and brim go around everything and may run past the tower, and custom moves are the printer's own.
bool is_part(const std::string& type) { return !type.empty() && type != "Skirt" && type != "Brim" && type != "Custom"; }

} // namespace

bool TowerMoves::is_safe() const
{
    const bool untouched = one_nozzle || (rubs <= layers * OFTEN && drags <= layers * OFTEN);
    return untouched && fullest <= TOO_FULL && in_parts == 0;
}

TowerMoves trace_tower(std::istream& gcode)
{
    TowerMoves  found;
    Plastic     plastic;
    Words       at{};
    std::string line;
    bool        in_tower = false, seen_on_layer = false;
    std::string type;
    double      layer_z = 0, room_from = 0, width = 0.5;
    int         layers = 0;
    Squares     tower_squares, part_squares;
    const auto  finish_layer = [&] {
        size_t shared = 0;
        for (const auto& square : tower_squares)
            shared += part_squares.count(square);
        if (shared > SHARED_SQUARES)
            ++found.in_parts;
        tower_squares.clear();
        part_squares.clear();
    };
    const auto  finish_block = [&] {
        found.fullest = std::max(found.fullest, plastic.fullest(layer_z - room_from));
        plastic.clear();
        room_from = layer_z;
        layers    = 0;
    };
    while (std::getline(gcode, line)) {
        if (const char* label = after_label(line, ";TYPE:", "; FEATURE: ")) {
            type = label;
            if (!type.empty() && type.back() == '\r')
                type.pop_back();
            in_tower = type == "Prime tower";
        } else if (const char* label = after_label(line, ";WIDTH:", "; LINE_WIDTH: "))
            width = std::atof(label);
        else if (const char* label = after_label(line, "; nozzle_diameter = ", "; nozzle_diameter = "))
            found.one_nozzle = std::strchr(label, ',') == nullptr;
        else if (const char* label = after_label(line, ";Z:", "; Z_HEIGHT: ")) {
            if (layers == LAYERS_AT_ONCE)
                finish_block();
            finish_layer();
            layer_z       = std::atof(label);
            seen_on_layer = false;
            ++layers;
        } else if (line.size() > 3 && line[0] == 'G' && line[1] >= '1' && line[1] <= '3' && line[2] == ' ') {
            const Words  to  = read_words(line, at);
            const double way = std::hypot(to.x - at.x, to.y - at.y);
            if (!in_tower && way > 0 && to.e > 0 && is_part(type))
                mark(part_squares, at, to, way);
            if (in_tower && way > 0) {
                if (to.e > 0) {
                    mark(tower_squares, at, to, way);
                    if (!std::exchange(seen_on_layer, true))
                        ++found.layers;
                    plastic.add(at, to, way, width);
                } else if (!to.has_e && to.z <= layer_z + ABOVE) {
                    if (to.f <= SLOW)
                        ++found.rubs;
                    else if (way > LONG_WAY)
                        ++found.drags;
                }
            }
            at = to;
        }
    }
    finish_layer();
    finish_block();
    return found;
}

TowerMoves trace_tower(const std::string& gcode_path)
{
    boost::nowide::ifstream file(gcode_path.c_str(), std::ios::binary);
    return file ? trace_tower(file) : TowerMoves();
}

std::string describe(const TowerMoves& moves)
{
    if (moves.in_parts > 0)
        return "The prime tower is printed into a part on " + std::to_string(moves.in_parts) +
               " layers. Move the tower to a clear spot on the plate, then slice again.";
    if (!moves.one_nozzle && moves.rubs > moves.layers * OFTEN)
        return "The nozzle rubs the tower " + std::to_string(moves.rubs) + " times and can pull it off the bed. Don't print this one.";
    if (!moves.one_nozzle && moves.drags > moves.layers * OFTEN)
        return "The nozzle drags over the tower " + std::to_string(moves.drags) + " times without lifting. Check the Z hop of every nozzle.";
    if (moves.fullest > TOO_FULL)
        return "One spot of it gets " + std::to_string(int(std::lround((moves.fullest - 1) * 100))) + " % too much plastic, so it grows until the nozzle hits it.";
    return "Checked all " + std::to_string(moves.layers) + " layers of it";
}

} // namespace Slic3r::Fleet
