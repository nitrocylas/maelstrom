#pragma once

#include "FleetTypes.hpp"

#include <optional>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

// Prepare shows what a printer has loaded only when Orca can ask the printer itself, which it can't for the
// Creator 5 Pro. Maelstrom's own link reads those slots anyway, so these decide what Prepare gets from it.

// The Fleet printer Prepare's printer preset belongs to. Empty when none does, or when several share the
// preset: then there's no telling whose spools to show.
std::optional<PrinterRecord> fleet_printer_for(const std::vector<PrinterRecord>& printers, const std::string& printer_preset);

struct ColorTake
{
    int         filament = 0; // ProjectFilament::index
    std::string color;        // "#RRGGBB" of the loaded spool
};

// The project colours that should become the colour of a loaded spool, for a multicolour project. Near colours
// pair up first; any other colour takes the nearest spool still free of the same material. With more colours than
// spools the rest stay as he set them.
std::vector<ColorTake> colors_to_take(const std::vector<ProjectFilament>& filaments, const std::vector<FilamentSlot>& slots);

// Changes when a spool goes in, comes out or gets another colour, so the colours are taken again only then.
std::string loadout_key(const std::vector<FilamentSlot>& slots);

} // namespace Slic3r::Fleet
