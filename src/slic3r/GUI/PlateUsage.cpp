#include "PlateUsage.hpp"

#include "libslic3r/GCode/GCodeProcessor.hpp"

namespace Slic3r { namespace GUI {

std::map<int, FilamentUse> plate_usage(const GCodeProcessorResult& result)
{
    std::map<int, FilamentUse> usage;
    for (const auto& [filament, volume] : result.print_statistics.total_volumes_per_extruder) {
        if (volume <= 0 || filament >= result.filament_densities.size())
            continue;
        // mm3 and g/cm3, then a price per kilo
        FilamentUse& use = usage[int(filament)];
        use.grams        = volume * result.filament_densities[filament] * 0.001;
        if (filament < result.filament_costs.size())
            use.cost = use.grams * result.filament_costs[filament] * 0.001;
    }
    return usage;
}

}} // namespace Slic3r::GUI
