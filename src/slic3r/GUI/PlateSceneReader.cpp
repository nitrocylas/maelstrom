#include "PlateSceneReader.hpp"

#include "FleetPresets.hpp"
#include "GUI_App.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "PlatePictureStore.hpp"
#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

// A scan this dense would take seconds to copy, and minutes to draw at every height.
constexpr size_t        MAX_TRIANGLES = 4'000'000;
constexpr std::uint32_t NO_COLOR      = 0x9A9A9A;

std::uint32_t parse_color(const std::string& color) // "#RRGGBB", with or without alpha behind it
{
    return std::uint32_t(std::strtoul(color.substr(1, 6).c_str(), nullptr, 16));
}

std::map<int, std::uint32_t> filament_colors(const PresetBundle& bundle)
{
    std::map<int, std::uint32_t> colors; // counted from 1, like the extruders
    for (const Fleet::ProjectFilament& filament : fleet_project_filaments(bundle))
        if (filament.color.size() >= 7)
            colors[filament.index + 1] = parse_color(filament.color);
    return colors;
}

std::uint32_t color_of(const std::map<int, std::uint32_t>& colors, int extruder)
{
    const auto found = colors.find(std::max(extruder, 1));
    return found != colors.end() ? found->second : NO_COLOR;
}

// False when the scene got too big to draw.
bool add_instance(PlateScene& scene, size_t& triangles, const ModelObject& object, const ModelInstance& instance, const Vec3d& to_corner,
                  const std::map<int, std::uint32_t>& colors)
{
    for (const ModelVolume* volume : object.volumes) {
        if (!volume->is_model_part())
            continue;
        // Painted ones come apart into one shape per colour, the first is what nobody painted.
        std::vector<indexed_triangle_set> shapes;
        if (volume->is_mm_painted())
            volume->mmu_segmentation_facets.get_facets(*volume, shapes);
        else
            shapes.push_back(volume->mesh().its);

        const Transform3f place = (Geometry::translation_transform(to_corner) * instance.get_matrix() * volume->get_matrix()).cast<float>();
        for (size_t painted = 0; painted < shapes.size(); ++painted) {
            indexed_triangle_set& shape = shapes[painted];
            if (shape.indices.empty())
                continue;
            triangles += shape.indices.size();
            if (triangles > MAX_TRIANGLES)
                return false;
            const bool mirrored = place.linear().determinant() < 0.f;
            for (Vec3f& vertex : shape.vertices)
                vertex = place * vertex;
            if (mirrored)
                for (stl_triangle_vertex_indices& triangle : shape.indices)
                    std::swap(triangle[0], triangle[1]);
            const int extruder = std::max(painted == 0 ? volume->extruder_id() : int(painted), 1);
            scene.parts.push_back({std::move(shape), color_of(colors, extruder), extruder - 1});
        }
    }
    return true;
}

// A project as it lies in its file.
struct StoredProject
{
    Model                        model;
    PlateDataPtrs                plates;
    std::vector<Preset*>         presets;
    BoundingBoxf                 room;
    std::map<int, std::uint32_t> colors;

    ~StoredProject()
    {
        release_PlateData_list(plates);
        for (Preset* preset : presets)
            delete preset;
    }
};

void load_project(const std::string& file, StoredProject& project)
{
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::EnableSilent};
    bool                      from_bambu = false, from_orca = false;
    Semver                    version;
    if (!load_bbs_3mf(file.c_str(), &config, &substitutions, &project.model, &project.plates, &project.presets, &from_bambu, &from_orca, &version,
                      nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig))
        throw RuntimeError("the project couldn't be read");
    const auto* area = config.option<ConfigOptionPoints>("printable_area");
    if (area == nullptr || area->values.empty())
        throw RuntimeError("the project doesn't say which bed it is for");
    project.room = BoundingBoxf(area->values);
    if (const auto* colors = config.option<ConfigOptionStrings>("filament_colour"))
        for (size_t i = 0; i < colors->values.size(); ++i)
            if (colors->values[i].size() >= 7)
                project.colors[int(i) + 1] = parse_color(colors->values[i]);
}

// Where PartPlateList puts the plates, side by side in a square with a fifth of a plate between them.
Vec2d plate_origin(int plate, int plate_count, const Vec2d& size)
{
    constexpr double GAP     = 1. / 5.;
    const int        columns = compute_colum_count(plate_count);
    return Vec2d((plate % columns) * size.x() * (1. + GAP), -(plate / columns) * size.y() * (1. + GAP));
}

std::optional<PlateScene> stored_plate(const StoredProject& project, int plate, int plate_count)
{
    const Vec2d size   = project.room.size();
    const Vec2d corner = plate_origin(plate, plate_count, size) + project.room.min;

    PlateScene scene;
    scene.bed        = size.cast<float>();
    size_t triangles = 0;
    for (const ModelObject* object : project.model.objects)
        for (size_t i = 0; object->printable && i < object->instances.size(); ++i) {
            const ModelInstance& instance = *object->instances[i];
            // Parts parked next to the plate are not printed.
            const BoundingBoxf3 box  = object->instance_bounding_box(i);
            const bool          here = box.min.x() < corner.x() + size.x() && box.max.x() > corner.x() &&
                                       box.min.y() < corner.y() + size.y() && box.max.y() > corner.y();
            if (instance.printable && here && !add_instance(scene, triangles, *object, instance, Vec3d(-corner.x(), -corner.y(), 0.), project.colors))
                return std::nullopt;
        }
    if (scene.parts.empty())
        return std::nullopt;
    return scene;
}

} // namespace

std::optional<PlateScene> read_plate_scene(Plater& plater, int plate)
{
    PartPlateList&      plates = plater.get_partplate_list();
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr || plate < 0 || plate >= plates.get_plate_count())
        return std::nullopt;

    PartPlate&                         part_plate = *plates.get_plate(plate);
    const BoundingBoxf                 room       = plater.build_volume().bounding_volume2d();
    const std::map<int, std::uint32_t> colors     = filament_colors(*bundle);

    PlateScene scene;
    scene.bed = room.size().cast<float>();
    const Vec3d to_corner(-part_plate.get_origin().x() - room.min.x(), -part_plate.get_origin().y() - room.min.y(), 0.);

    size_t       triangles = 0;
    const Model& model     = plater.model();
    for (size_t i = 0; i < model.objects.size(); ++i) {
        const ModelObject& object = *model.objects[i];
        for (size_t j = 0; object.printable && j < object.instances.size(); ++j)
            if (object.instances[j]->printable && part_plate.contain_instance(int(i), int(j)) &&
                !add_instance(scene, triangles, object, *object.instances[j], to_corner, colors))
                return std::nullopt;
    }
    if (scene.parts.empty())
        return std::nullopt;
    return scene;
}

std::optional<ProjectScene> read_project_scene(const std::string& file)
{
    StoredProject project;
    load_project(file, project);

    ProjectScene found;
    found.plates = std::max(1, int(project.plates.size()));
    for (int plate = 0; plate < found.plates; ++plate)
        if (std::optional<PlateScene> scene = stored_plate(project, plate, found.plates);
            scene && (found.scene.parts.empty() || scene->color_count() > found.scene.color_count()))
            found.scene = std::move(*scene);
    if (found.scene.parts.empty())
        return std::nullopt;
    return found;
}

bool draw_project_file(const std::string& file, const std::string& folder)
{
    const boost::filesystem::path path(file);
    PlatePictureSet               set;
    set.source = file_stamp(path); // before reading, if he saves in between it is drawn again
    const std::optional<ProjectScene> project = read_project_scene(file);
    if (!project || set.source.empty())
        return false;
    set.plates = project->plates;
    return draw_plate_set(folder, project->scene, set, std::atomic<bool>(false));
}

}} // namespace Slic3r::GUI
