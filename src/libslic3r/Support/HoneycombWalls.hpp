// Maelstrom: honeycomb wall supports.
//
// Thin upright walls in a honeycomb instead of a filled support body. The cells sit at the same place on every layer, so
// each wall stands on the one below it and the whole thing is a light box of walls that snaps off. Every wall is a plain
// support line, so a nozzle that was just swapped in can prime into it the way it primes into any support.
#pragma once

#include "../ExPolygon.hpp"
#include "../Polyline.hpp"

namespace Slic3r {

// The walls of one support layer inside `region`. `cell` is the distance between two opposite walls of a cell, scaled.
// The honeycomb is fixed to the bed, not to the region, which is what lines the layers up. A strip of support too thin for
// a cell gets one wall down its middle instead, so a narrow overhang is still held.
Polylines honeycomb_wall_lines(const ExPolygons& region, coord_t cell);

} // namespace Slic3r
