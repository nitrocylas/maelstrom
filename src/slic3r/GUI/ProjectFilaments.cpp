#include "ProjectFilaments.hpp"

#include <algorithm>

#include "libslic3r/Model.hpp"

namespace Slic3r { namespace GUI {

namespace {

constexpr const char* UNKNOWN_COLOUR = "#26A69A"; // what PresetBundle gives a slot without a colour

size_t highest_in(const ModelConfig& config)
{
    int highest = 0;
    for (const char* key : {"extruder", "support_filament", "support_interface_filament"})
        if (config.has(key))
            highest = std::max(highest, config.opt_int(key));
    return size_t(highest);
}

} // namespace

size_t highest_filament_used(const Model& model)
{
    size_t highest = 0;
    for (const ModelObject* object : model.objects) {
        highest = std::max(highest, highest_in(object->config));
        for (const auto& range : object->layer_config_ranges)
            highest = std::max(highest, highest_in(range.second));
        for (const ModelVolume* volume : object->volumes) {
            highest = std::max(highest, highest_in(volume->config));
            for (int filament : volume->get_extruders()) // includes the painted faces
                highest = std::max(highest, size_t(std::max(filament, 0)));
        }
    }
    return highest;
}

std::vector<std::string> colours_after_switch(std::vector<std::string> remembered, const std::vector<std::string>& before, size_t needed)
{
    remembered.resize(std::max(remembered.size(), needed));
    for (size_t slot = 0; slot < needed; ++slot)
        if (slot < before.size() && !before[slot].empty())
            remembered[slot] = before[slot];
    std::replace(remembered.begin(), remembered.end(), std::string(), std::string(UNKNOWN_COLOUR));
    return remembered;
}

}} // namespace Slic3r::GUI
