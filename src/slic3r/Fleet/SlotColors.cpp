#include "SlotColors.hpp"

#include "FilamentMatcher.hpp"

#include <algorithm>

namespace Slic3r::Fleet {

std::optional<PrinterRecord> fleet_printer_for(const std::vector<PrinterRecord>& printers, const std::string& printer_preset)
{
    if (printer_preset.empty())
        return std::nullopt;
    std::optional<PrinterRecord> found;
    for (const PrinterRecord& printer : printers) {
        if (printer.printer_preset != printer_preset)
            continue;
        if (found)
            return std::nullopt;
        found = printer;
    }
    return found;
}

std::vector<ColorTake> colors_to_take(const std::vector<ProjectFilament>& filaments, const std::vector<FilamentSlot>& slots)
{
    std::vector<ColorTake> takes;
    if (filaments.size() < 2)
        return takes;

    std::vector<FilamentSlot> loaded;
    std::copy_if(slots.begin(), slots.end(), std::back_inserter(loaded),
                 [](const FilamentSlot& slot) { return slot.loaded && !normalize_color(slot.color).empty(); });
    if (loaded.empty())
        return takes;

    const auto take = [&takes](const ProjectFilament& filament, const FilamentSlot& slot) {
        const std::string spool = normalize_color(slot.color);
        if (spool != normalize_color(filament.color))
            takes.push_back({filament.index, spool});
    };

    // Near colours pair up first, so black stays black.
    const MatchResult match = match_filaments(filaments, loaded);
    std::vector<bool> used(loaded.size(), false);
    for (const SlotAssignment& assignment : match.assignments) {
        take(assignment.filament, assignment.slot);
        for (size_t i = 0; i < loaded.size(); ++i)
            if (!used[i] && loaded[i].unit == assignment.slot.unit && loaded[i].index == assignment.slot.index) {
                used[i] = true;
                break;
            }
    }
    // He wants the model to show what is loaded, so a colour nothing comes near takes the nearest spool left over.
    for (const ProjectFilament& filament : match.unmatched) {
        int    best          = -1;
        double best_distance = 0;
        for (size_t i = 0; i < loaded.size(); ++i) {
            if (used[i] || !same_material(filament.material, loaded[i].material))
                continue;
            const double distance = color_distance(normalize_color(filament.color), normalize_color(loaded[i].color));
            if (best < 0 || distance < best_distance) {
                best          = int(i);
                best_distance = distance;
            }
        }
        if (best < 0)
            continue; // more colours than spools of that material: the rest stay as they are
        used[size_t(best)] = true;
        take(filament, loaded[size_t(best)]);
    }
    std::sort(takes.begin(), takes.end(), [](const ColorTake& a, const ColorTake& b) { return a.filament < b.filament; });
    return takes;
}

std::string loadout_key(const std::vector<FilamentSlot>& slots)
{
    std::string key;
    for (const FilamentSlot& slot : slots) {
        key += std::to_string(slot.unit) + "/" + std::to_string(slot.index) + ":";
        if (slot.loaded)
            key += slot.material + normalize_color(slot.color);
        key += ";";
    }
    return key;
}

} // namespace Slic3r::Fleet
