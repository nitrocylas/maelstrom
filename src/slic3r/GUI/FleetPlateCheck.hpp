#ifndef slic3r_FleetPlateCheck_hpp_
#define slic3r_FleetPlateCheck_hpp_

#include "slic3r/Fleet/ColorMemory.hpp"
#include "slic3r/Fleet/FleetTypes.hpp"
#include "slic3r/Fleet/SliceNotes.hpp"

#include <optional>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

// Looks at a plate and a printer before anything is sliced, so he sees at once which printer has the
// right colours loaded. A first impression only: the slicer and the pairing afterwards decide.

// Millimetres. Of everything on a plate together, or of the room a printer has.
struct PlateSize
{
    double width  = 0;
    double depth  = 0;
    double height = 0;
};

enum class PlateVerdict {
    Ready,   // every filament is loaded
    Close,   // the materials are, but not quite the colours
    Missing, // some filament has no slot
    Unknown, // the printer doesn't say what is loaded
    TooBig
};

struct PlateCheck
{
    PlateVerdict                        verdict = PlateVerdict::Unknown;
    std::vector<Fleet::ProjectFilament> missing;
};

// `room` is empty when the printer's preset doesn't say how big it is.
PlateCheck check_plate(const std::vector<Fleet::ProjectFilament>& filaments, const PlateSize& plate, const std::optional<PlateSize>& room,
                       const Fleet::PrinterStatus& status, const Fleet::ColorMemory& agreed = {});

const char* to_key(PlateVerdict verdict);

// Both are build plates as curr_bed_type spells them, empty when that isn't known.
bool is_other_bed(const std::string& sliced_for, const std::string& on_printer);
// A Bambu looks at its plate only after the start and then pauses when it is the wrong one, so this is said before.
// Nothing when the job doesn't know its plate.
std::optional<Fleet::SliceCheck> check_bed_type(const std::string& sliced_for, const std::string& on_printer);

}} // namespace Slic3r::GUI

#endif // slic3r_FleetPlateCheck_hpp_
