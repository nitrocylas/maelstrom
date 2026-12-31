#pragma once

#include <iosfwd>
#include <string>

namespace Slic3r::Fleet {

// What the nozzles do on the prime tower, read from the finished G-code. The settings looked fine on the print whose
// tower came off the bed after 16 hours, the moves didn't.
struct TowerMoves
{
    int    layers   = 0; // with a tower
    // One nozzle only ever touches what it printed at that very height, and its tower wipes do so on every change. Several
    // never sit at quite the same height, so a low one tears at the tower. Files that don't say count as several.
    bool   one_nozzle = false;
    int    rubs     = 0; // slow ways without plastic at print height
    int    drags    = 0; // long ways over the tower at print height
    double fullest  = 0; // plastic on its fullest spot, as a part of what fits. Above 1 it grows until the nozzle hits it
    // Layers where the tower is printed into a part. Orca only warns about that and still slices: a K2 plate with the
    // tower moved onto a cover went out marked fine and the print was lost (2026-12-18).
    int    in_parts = 0;

    bool has_tower() const { return layers > 0; }
    bool is_safe() const;
};

TowerMoves  trace_tower(std::istream& gcode);
TowerMoves  trace_tower(const std::string& gcode_path); // no tower when the file can't be read

// For him, one sentence.
std::string describe(const TowerMoves& moves);

} // namespace Slic3r::Fleet
