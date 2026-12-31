#include "BedPictures.hpp"

#include "FleetPresets.hpp"
#include "PlateModel.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"

#include <optional>
#include <utility>

#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr size_t MAX_PROJECTS = 12;

json lines_json(const Vec2f& bed, float height)
{
    json fine = json::array(), strong = json::array(), edge = json::array();
    for (const BedLine& line : bed_lines(bed, height))
        (line.kind == BedLine::Kind::Edge ? edge : line.kind == BedLine::Kind::Strong ? strong : fine).push_back(line.ends);
    return json{{"fine", std::move(fine)}, {"strong", std::move(strong)}, {"edge", std::move(edge)}};
}

// The stamp makes the page load it again when the next job gets the same name.
std::string stamped_url(const fs::path& file) { return into_u8(file_url_from_path(file)) + "?" + file_stamp(file); }

std::string picture_url(const fs::path& folder, int stage, PictureSize size) { return stamped_url(folder / plate_stage_file(stage, size)); }

} // namespace

double printed_part(const Fleet::PrinterStatus& status)
{
    if (status.state == Fleet::PrinterState::Finished)
        return 1.;
    return status.total_layers > 0 ? double(status.layer) / status.total_layers : status.progress;
}

json plate_picture_json(const fs::path& folder, double printed, PictureSize size)
{
    const std::optional<PlatePictureSet> set = read_plate_set(folder);
    if (!set)
        return nullptr;
    if (!set->has_big) // drawn before Device needed them
        size = PictureSize::Small;
    const int      stage = plate_stage_at(printed);
    const fs::path model = folder / PLATE_MODEL_FILE;
    return json{{"now", stage > 0 ? picture_url(folder, stage, size) : std::string()},
                {"full", picture_url(folder, PlatePictureSet::STAGES, size)},
                {"model", file_stamp(model).empty() ? std::string() : stamped_url(model)},
                {"bed", lines_json(set->bed, set->height)}};
}

std::vector<std::string> recent_project_files()
{
    std::vector<std::string> files = wxGetApp().app_config->get_recent_projects();
    if (files.size() > MAX_PROJECTS)
        files.resize(MAX_PROJECTS);
    return files;
}

json printer_picture_json(const PlatePictureStore& store, const Fleet::PrinterRecord& record, const Fleet::PrinterStatus& status, PictureSize size)
{
    if (status.job_name.empty())
        return nullptr;
    const double printed = printed_part(status);
    if (const auto set = read_plate_set(store.printer(record.id)); set && is_same_job(status.job_name, set->title))
        return plate_picture_json(store.printer(record.id), printed, size);
    // Started from the printer's screen, or before there were pictures. He may know the project all the same.
    for (const std::string& file : recent_project_files()) {
        if (!is_same_job(status.job_name, printer_file_title(into_u8(from_path(into_path(from_u8(file)).stem())), 1, 1)))
            continue;
        const std::optional<PlatePictureSet> project = read_plate_set(store.project(file));
        if (!project || project->plates != 1)
            continue;
        json picture     = plate_picture_json(store.project(file), printed, size);
        picture["guess"] = true; // he may have changed the project since
        return picture;
    }
    return nullptr;
}

json empty_bed_json(const Vec2f& bed) { return lines_json(bed, 0.f); }

json printer_bed_json(const Fleet::PrinterRecord& record)
{
    const PresetBundle*            bundle = wxGetApp().preset_bundle;
    const std::optional<PlateSize> room   = bundle != nullptr ? fleet_printer_room(*bundle, record.printer_preset) : std::nullopt;
    return empty_bed_json(room ? Vec2f(float(room->width), float(room->depth)) : PlateScene().bed);
}

}} // namespace Slic3r::GUI
