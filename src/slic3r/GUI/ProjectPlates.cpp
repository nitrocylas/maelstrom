#include "ProjectPlates.hpp"

#include "FleetPresets.hpp"
#include "PartPlate.hpp"
#include "PlateUsage.hpp"
#include "Plater.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/PresetBundle.hpp"

#include <map>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r { namespace GUI {

using nlohmann::json;

json plate_json(Plater& plater, const PresetBundle& bundle, int index)
{
    PartPlate&                                part_plate = *plater.get_partplate_list().get_plate(index);
    const bool                                has_parts  = part_plate.has_printable_instances();
    const std::vector<Fleet::ProjectFilament> filaments  = has_parts ? fleet_plate_filaments(bundle, part_plate) : std::vector<Fleet::ProjectFilament>();
    const GCodeProcessorResult*               result     = part_plate.is_slice_result_valid() ? part_plate.get_slice_result() : nullptr;
    const std::map<int, FilamentUse>          usage      = result != nullptr ? plate_usage(*result) : std::map<int, FilamentUse>();

    json   list  = json::array();
    double grams = 0, cost = 0;
    for (const Fleet::ProjectFilament& filament : filaments) {
        const auto        used = usage.find(filament.index);
        const FilamentUse use  = used != usage.end() ? used->second : FilamentUse();
        const std::string name = filament.index < int(bundle.filament_presets.size()) ? bundle.filament_presets[filament.index] : std::string();
        list.push_back(json{{"name", name}, {"type", filament.material}, {"color", filament.color}, {"grams", use.grams}, {"cost", use.cost}});
        grams += use.grams;
        cost += use.cost;
    }
    const bool   slicing = plater.is_background_process_slicing() && plater.get_partplate_list().get_curr_plate_index() == index;
    const double seconds = result != nullptr ? result->print_statistics.modes[std::size_t(PrintEstimatedStatistics::ETimeMode::Normal)].time : 0;
    return json{{"name", part_plate.get_plate_name()}, {"seconds", int(seconds)}, {"grams", grams}, {"cost", cost}, {"slicing", slicing}, {"filaments", std::move(list)}};
}

}} // namespace Slic3r::GUI
