#include "PlateFingerprint.hpp"

#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <set>

#include <boost/algorithm/string/predicate.hpp>

namespace Slic3r { namespace GUI {

namespace {

constexpr double SAME_PLACE = 0.001; // mm, what a project file rounds to is far below

// Names and addresses, and what the slicer or Fleet decides by itself.
bool says_nothing(const std::string& key)
{
    static const std::set<std::string> KEYS = {"inherits", "inherits_group", "different_settings_to_system", "filament_ids", "print_host",
                                               "filament_map", "filament_volume_map", "filament_nozzle_map", "wipe_tower_x", "wipe_tower_y"};
    return KEYS.count(key) > 0 || boost::ends_with(key, "_settings_id") || boost::starts_with(key, "compatible_") ||
           boost::starts_with(key, "printhost_");
}

void add_settings(std::string& text, const ConfigBase& config)
{
    for (const std::string& key : config.keys())
        // Reading a project back writes down the filament of every part, see add_volume() for that one.
        if (key != "extruder" && !says_nothing(key))
            text += key + "=" + config.option(key)->serialize() + "\n";
}

void add_painting(std::string& text, const FacetsAnnotation& painting)
{
    const auto& data = painting.get_data();
    if (!data.triangles_to_split.empty())
        text += std::to_string(data.triangles_to_split.size()) + "/" + std::to_string(std::hash<std::vector<bool>>{}(data.bitstream));
    text += ";";
}

void add_volume(PlateFingerprint& print, const ModelVolume& volume)
{
    print.parts += "part " + std::to_string(int(volume.type())) + " " + std::to_string(volume.extruder_id()) + " " +
                   std::to_string(volume.mesh().facets_count()) + "\n";
    add_settings(print.parts, volume.config.get());
    for (const FacetsAnnotation* painting : {&volume.supported_facets, &volume.seam_facets, &volume.mmu_segmentation_facets, &volume.fuzzy_skin_facets})
        add_painting(print.parts, *painting);
    const Vec3d size = volume.mesh().bounding_box().size();
    print.places.insert(print.places.end(), {size.x(), size.y(), size.z()});
}

} // namespace

PlateFingerprint take_fingerprint(const Model& model, const std::vector<std::pair<int, int>>& instances, const Vec3d& origin,
                                  const DynamicPrintConfig& presets, const DynamicPrintConfig& plate)
{
    PlateFingerprint print;
    add_settings(print.settings, presets);
    add_settings(print.settings, plate);
    int last = -1;
    for (const auto& [object_index, instance_index] : instances) {
        const ModelObject& object = *model.objects[size_t(object_index)];
        if (object_index != last) {
            last = object_index;
            print.parts += "object\n";
            add_settings(print.parts, object.config.get());
            for (const ModelVolume* volume : object.volumes)
                add_volume(print, *volume);
            for (const auto& [range, config] : object.layer_config_ranges) {
                print.parts += "range\n";
                print.places.insert(print.places.end(), {range.first, range.second});
                add_settings(print.parts, config.get());
            }
            const std::vector<coordf_t>& heights = object.layer_height_profile.get();
            print.places.insert(print.places.end(), heights.begin(), heights.end());
            for (const BrimPoint& point : object.brim_points)
                print.places.insert(print.places.end(), {point.pos.x(), point.pos.y(), point.pos.z(), point.head_front_radius});
        }
        print.parts += "copy\n";
        const Transform3d placed = Geometry::translation_transform(-origin) * object.instances[size_t(instance_index)]->get_matrix();
        for (const ModelVolume* volume : object.volumes) {
            const Transform3d place = placed * volume->get_matrix();
            for (int row = 0; row < 3; ++row)
                for (int column = 0; column < 4; ++column)
                    print.places.push_back(place(row, column));
        }
    }
    return print;
}

bool is_same_plate(const PlateFingerprint& sliced, const PlateFingerprint& now)
{
    if (sliced.project != now.project)
        return true;
    if (sliced.parts != now.parts)
        return false;
    if (sliced.printer_preset != now.printer_preset)
        return true;
    return sliced.settings == now.settings && std::equal(sliced.places.begin(), sliced.places.end(), now.places.begin(), now.places.end(),
                                                         [](double a, double b) { return std::abs(a - b) <= SAME_PLACE; });
}

}} // namespace Slic3r::GUI
