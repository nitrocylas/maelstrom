#include "FleetPlateCheck.hpp"

#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Fleet/FilamentMatcher.hpp"

#include <algorithm>
#include <utility>

namespace Slic3r { namespace GUI {

namespace {

// A model drawn to fill the bed exactly still fits, whatever rounding made of it.
constexpr double SIZE_TOLERANCE = 0.1;

// The slicer doesn't turn the plate, so neither does this.
bool fits(const PlateSize& plate, const PlateSize& room)
{
    return plate.width <= room.width + SIZE_TOLERANCE && plate.depth <= room.depth + SIZE_TOLERANCE &&
           plate.height <= room.height + SIZE_TOLERANCE;
}

// The name he picks in Prepare. "High Temp Plate" is the smooth one there.
std::string bed_label(const std::string& bed_type)
{
    const ConfigOptionDef* def = print_config_def.get("curr_bed_type");
    if (def == nullptr)
        return bed_type;
    const auto value = std::find(def->enum_values.begin(), def->enum_values.end(), bed_type);
    const auto place = std::size_t(value - def->enum_values.begin());
    return place < def->enum_labels.size() ? def->enum_labels[place] : bed_type;
}

} // namespace

PlateCheck check_plate(const std::vector<Fleet::ProjectFilament>& filaments, const PlateSize& plate, const std::optional<PlateSize>& room,
                       const Fleet::PrinterStatus& status, const Fleet::ColorMemory& agreed)
{
    PlateCheck check;
    if (room && !fits(plate, *room)) {
        check.verdict = PlateVerdict::TooBig;
        return check;
    }
    if (!status.slots_known || status.slots.empty())
        return check;

    Fleet::MatchResult match = Fleet::match_filaments(filaments, status.slots, agreed);
    if (!match.complete()) {
        check.verdict = PlateVerdict::Missing;
        check.missing = std::move(match.unmatched);
    } else
        check.verdict = match.uncertain ? PlateVerdict::Close : PlateVerdict::Ready;
    return check;
}

const char* to_key(PlateVerdict verdict)
{
    switch (verdict) {
    case PlateVerdict::Ready: return "ready";
    case PlateVerdict::Close: return "close";
    case PlateVerdict::Missing: return "missing";
    case PlateVerdict::TooBig: return "too_big";
    case PlateVerdict::Unknown: break;
    }
    return "unknown";
}

bool is_other_bed(const std::string& sliced_for, const std::string& on_printer)
{
    return !sliced_for.empty() && !on_printer.empty() && sliced_for != on_printer;
}

std::optional<Fleet::SliceCheck> check_bed_type(const std::string& sliced_for, const std::string& on_printer)
{
    if (sliced_for.empty())
        return std::nullopt;
    const std::string wanted = bed_label(sliced_for);
    if (is_other_bed(sliced_for, on_printer))
        // Only what it last saw: he may have swapped the plate since.
        return Fleet::SliceCheck{"bed_type", false, "The wrong build plate may be on it",
                                 "The printer last saw the " + bed_label(on_printer) + ", but this was sliced for the " + wanted +
                                     ". Swap the plate, or pick the right one in Prepare and slice again."};
    return Fleet::SliceCheck{"bed_type", true, "Sliced for the " + wanted,
                             on_printer.empty() ? "Check that this plate is on the printer." : "The printer last saw this plate."};
}

}} // namespace Slic3r::GUI
