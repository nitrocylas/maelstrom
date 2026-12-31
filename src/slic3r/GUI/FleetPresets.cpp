#include "FleetPresets.hpp"

#include "PartPlate.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r_version.h"
#include "slic3r/Fleet/FilamentMatcher.hpp"
#include "slic3r/Fleet/NozzleSides.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r { namespace GUI {

namespace {

constexpr double SAME_LAYER_HEIGHT = 1e-4;

// What the user decides about the model, not about the machine. These always go along to another printer, changed or
// not: he picked them by looking at the slice, and a project on the Bambu profile once came out of a K2 with normal
// supports instead of the tree ones it showed. Speeds, temperatures and widths stay with the profile made for that printer.
constexpr const char* MODEL_SETTINGS[] = {
    "layer_height", "wall_loops", "top_shell_layers", "top_shell_thickness", "bottom_shell_layers", "bottom_shell_thickness",
    "sparse_infill_density", "sparse_infill_pattern", "infill_direction", "top_surface_pattern", "bottom_surface_pattern",
    "wall_generator", "wall_sequence", "only_one_wall_top", "seam_position", "spiral_mode", "spiral_mode_smooth",
    "enable_support", "support_type", "support_style", "support_threshold_angle", "support_on_build_plate_only",
    "support_filament", "support_interface_filament", "support_top_z_distance", "support_bottom_z_distance",
    "support_interface_top_layers", "support_interface_bottom_layers", "raft_layers",
    "brim_type", "brim_width", "brim_object_gap", "skirt_loops", "ironing_type", "ironing_pattern",
    "fuzzy_skin", "fuzzy_skin_thickness", "fuzzy_skin_point_distance", "xy_hole_compensation", "xy_contour_compensation",
    "elefant_foot_compensation", "print_sequence", "enable_prime_tower",
    "outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id", "internal_solid_filament_id",
    "top_surface_filament_id", "bottom_surface_filament_id"
};

// Set by the extruder that pushes the plastic. Temperatures, cooling and the speed limit stay with the filament: a silk
// or a matte PLA wants its own.
constexpr const char* PRINTER_TUNED_SETTINGS[] = {"filament_flow_ratio", "enable_pressure_advance", "pressure_advance"};

// Where a printer is and how to log in to it. The slicer has no use for it and the files sit in the temp folder.
constexpr const char* HOST_SETTINGS[] = {
    "print_host", "print_host_webui", "printhost_apikey", "printhost_cafile", "printhost_port", "printhost_authorization_type",
    "printhost_user", "printhost_password", "printhost_ssl_ignore_revoke", "flashforge_serial_number"
};

// How well a filament profile of the target printer stands in for the project's one.
enum FilamentScore {
    SCORE_VISIBLE        = 1, // only breaks ties
    SCORE_GENERIC        = 2,
    SCORE_SAME_VENDOR    = 4,
    SCORE_EXACT_MATERIAL = 8,
    SCORE_SAME_ALIAS     = 16,
    SCORE_SAME_NAME      = 32
};

std::string text_option(const DynamicPrintConfig& config, const char* key)
{
    if (const auto* single = config.option<ConfigOptionString>(key))
        return single->value;
    const auto* list = config.option<ConfigOptionStrings>(key);
    return list != nullptr && !list->values.empty() ? list->values.front() : std::string();
}

double layer_height(const Preset& process)
{
    const auto* height = process.config.option<ConfigOptionFloat>("layer_height");
    return height != nullptr ? height->value : 0.;
}

// Profiles that name no printer at all are the library's, which fit everywhere.
bool is_made_for_a_printer(const Preset& filament)
{
    const auto* printers = filament.config.option<ConfigOptionStrings>("compatible_printers");
    return printers != nullptr && !printers->values.empty();
}

bool is_support_material(const Preset& filament)
{
    const auto* support = filament.config.option<ConfigOptionBools>("filament_is_support");
    return support != nullptr && !support->values.empty() && support->get_at(0);
}

std::string project_color(const PresetBundle& bundle, size_t index)
{
    const auto* colors = bundle.project_config.option<ConfigOptionStrings>("filament_colour");
    return colors != nullptr && index < colors->values.size() ? Fleet::normalize_color(colors->values[index]) : std::string();
}

// The preset as it is on screen: with the unsaved changes if it happens to be the selected one.
const Preset* as_edited(const PresetCollection& presets, const std::string& name)
{
    return name == presets.get_selected_preset_name() ? &presets.get_edited_preset() : presets.find_preset(name, false);
}

const Preset* pick_process(const PresetBundle& bundle, const Preset& machine, bool is_selected_printer, const std::string& wanted,
                           std::string& error)
{
    const PresetWithVendorProfile machine_profile = bundle.printers.get_preset_with_vendor_profile(machine);
    const auto fits = [&](const Preset& process) {
        return is_compatible_with_printer(bundle.prints.get_preset_with_vendor_profile(process), machine_profile);
    };

    // What he sliced and looked at in Prepare is what has to come out, whatever is saved for the printer.
    const Preset& project_process = bundle.prints.get_edited_preset();
    if (is_selected_printer)
        return &project_process;

    if (!wanted.empty()) {
        const Preset* process = as_edited(bundle.prints, wanted);
        if (process == nullptr)
            error = "The print profile \"" + wanted + "\" doesn't exist any more. Pick another one in the printer's settings.";
        else if (!fits(*process)) {
            error   = "The print profile \"" + wanted + "\" isn't made for " + machine.name + ". Pick another one in the printer's settings.";
            process = nullptr;
        }
        return process;
    }

    const double height         = layer_height(project_process);
    const auto   is_same_height = [height](const Preset& process) { return std::abs(layer_height(process) - height) < SAME_LAYER_HEIGHT; };

    const Preset* standard = bundle.prints.find_preset(text_option(machine.config, "default_print_profile"), false);
    if (standard != nullptr && !fits(*standard))
        standard = nullptr;
    if (standard != nullptr && is_same_height(*standard))
        return standard;

    // The printer's own 0.2 mm default is the wrong start for a project set up for 0.12 mm.
    const Preset* same_height = nullptr;
    const Preset* any         = nullptr;
    for (const Preset& process : bundle.prints) {
        if (!fits(process))
            continue;
        if (is_same_height(process) && (same_height == nullptr || (process.is_visible && !same_height->is_visible)))
            same_height = &process;
        if (any == nullptr)
            any = &process;
    }
    if (same_height != nullptr)
        return same_height;
    if (standard == nullptr && any == nullptr)
        error = "There is no print profile for " + machine.name + ".";
    return standard != nullptr ? standard : any;
}


const Preset* pick_filament(const PresetBundle& bundle, const std::vector<const Preset*>& candidates, const Preset& wanted)
{
    const std::string material = text_option(wanted.config, "filament_type");
    const std::string vendor   = text_option(wanted.config, "filament_vendor");
    const bool        support  = is_support_material(wanted);

    const Preset* best       = nullptr;
    int           best_score = -1;
    for (const Preset* candidate : candidates) {
        const std::string candidate_material = text_option(candidate->config, "filament_type");
        if (!Fleet::same_material(candidate_material, material) || is_support_material(*candidate) != support)
            continue;
        const std::string candidate_vendor = text_option(candidate->config, "filament_vendor");

        int score = candidate->is_visible ? SCORE_VISIBLE : 0;
        if (candidate_material == material)
            score += SCORE_EXACT_MATERIAL;
        if (!vendor.empty() && candidate_vendor == vendor)
            score += SCORE_SAME_VENDOR;
        else if (candidate_vendor == "Generic")
            score += SCORE_GENERIC;
        if (candidate->name == wanted.name)
            score += SCORE_SAME_NAME;
        else if (!wanted.alias.empty() && candidate->alias == wanted.alias)
            score += SCORE_SAME_ALIAS;
        if (score > best_score) {
            best_score = score;
            best       = candidate;
        }
    }
    return best;
}

// The build plate that printer was last set up with, the way the sidebar picks it when the printer is selected.
std::string bed_type_of(const Preset& machine, AppConfig& app_config)
{
    Preset     copy     = machine; // get_default_bed_type() isn't const
    BedType    bed_type = copy.get_default_bed_type(nullptr);
    const auto* several = machine.config.option<ConfigOptionBool>("support_multi_bed_types");
    if ((several != nullptr && several->value) || boost::starts_with(text_option(machine.config, "printer_model"), "Bambu Lab")) {
        const int saved = std::atoi(app_config.get_printer_setting(machine.name, "curr_bed_type").c_str());
        if (saved > int(btDefault) && saved < int(btCount))
            bed_type = BedType(saved);
    }
    return ConfigOptionEnum<BedType>(bed_type).serialize();
}

// The command line wants to know what it is given, and goes looking for parents unless "inherits" is gone.
nlohmann::json flattened(const DynamicPrintConfig& config, const std::string& name, const char* type)
{
    std::ostringstream text;
    config.save_to_json(text, name, "system", SLIC3R_VERSION, true);
    nlohmann::json preset = nlohmann::json::parse(text.str());
    preset["type"]        = type;
    preset.erase("inherits");
    return preset;
}

std::string write_preset(const boost::filesystem::path& path, const nlohmann::json& preset)
{
    boost::nowide::ofstream out(path.string(), std::ios::binary | std::ios::trunc);
    out << preset.dump();
    out.close();
    if (!out)
        throw std::runtime_error("can't write " + path.string());
    return path.string();
}

bool write_presets(const PresetBundle& bundle, AppConfig& app_config, const Fleet::PrinterRecord& printer, Fleet::SliceRequest& request,
                   std::string& error)
{
    if (printer.printer_preset.empty()) {
        error = "Pick a printer preset for " + printer.name + " first.";
        return false;
    }
    const Preset* machine = as_edited(bundle.printers, printer.printer_preset);
    if (machine == nullptr) {
        error = "The printer preset \"" + printer.printer_preset + "\" isn't installed. Pick another one in the printer's settings.";
        return false;
    }
    if (machine->printer_technology() != ptFFF) {
        error = "\"" + machine->name + "\" isn't a filament printer.";
        return false;
    }
    const bool is_selected_printer = machine == &bundle.printers.get_edited_preset();
    // What he saw in Prepare has to be what prints. Slicing again here for another printer once turned his tree
    // supports into normal ones without a word, so another printer is refused instead.
    if (!is_selected_printer) {
        error = prepare_mismatch(bundle.printers.get_edited_preset().name, printer.name, machine->name);
        return false;
    }

    const Preset* process = pick_process(bundle, *machine, is_selected_printer, printer.process_preset, error);
    if (process == nullptr)
        return false;
    if (const auto* scripts = process->config.option<ConfigOptionStrings>("post_process");
        scripts != nullptr && std::any_of(scripts->values.begin(), scripts->values.end(), [](const std::string& s) { return !s.empty(); })) {
        error = "The print profile \"" + process->name + "\" runs post-processing scripts, which don't work from here. Pick another print profile in Prepare.";
        return false;
    }

    // Checking compatibility can mean evaluating an expression, so do it once and not per filament.
    std::vector<const Preset*> fitting;
    if (!is_selected_printer) {
        const PresetWithVendorProfile machine_profile = bundle.printers.get_preset_with_vendor_profile(*machine);
        for (const Preset& filament : bundle.filaments)
            if (is_compatible_with_printer(bundle.filaments.get_preset_with_vendor_profile(filament), machine_profile))
                fitting.push_back(&filament);
    }

    const boost::filesystem::path folder(request.work_dir);
    const nlohmann::json          this_machine = nlohmann::json::array({machine->name});

    request.filament_jsons.clear();
    for (size_t i = 0; i < bundle.filament_presets.size(); ++i) {
        const Preset* mine = as_edited(bundle.filaments, bundle.filament_presets[i]);
        if (mine == nullptr) {
            error = "The project's filament \"" + bundle.filament_presets[i] + "\" isn't installed.";
            return false;
        }
        const Preset* filament = is_selected_printer ? mine : pick_filament(bundle, fitting, *mine);
        if (filament == nullptr) {
            error = "There is no " + text_option(mine->config, "filament_type") + " profile for " + machine->name + ". Add one in the filament list first.";
            return false;
        }
        DynamicPrintConfig filament_config = filament->config;
        if (const Preset* tuned = is_selected_printer ? nullptr : printer_tuning_for(*filament, fitting); tuned != nullptr) {
            take_printer_tuning(filament_config, tuned->config);
            BOOST_LOG_TRIVIAL(info) << "Fleet: \"" << filament->name << "\" takes flow and pressure advance from \"" << tuned->name << "\"";
        }
        nlohmann::json preset = flattened(filament_config, filament->name, "filament");
        preset["filament_id"] = filament->filament_id;
        preset["compatible_printers"]           = this_machine;
        preset["compatible_printers_condition"] = "";
        preset["compatible_prints"]             = nlohmann::json::array();
        preset["compatible_prints_condition"]   = "";
        if (const std::string color = project_color(bundle, i); !color.empty())
            preset["filament_colour"] = nlohmann::json::array({color});
        request.filament_jsons.push_back(write_preset(folder / ("filament_" + std::to_string(i + 1) + ".json"), preset));
    }
    if (request.filament_jsons.empty()) {
        error = "The project has no filaments.";
        return false;
    }

    DynamicPrintConfig process_config = process->config;
    // Already in there when it is the very profile he is editing.
    if (process != &bundle.prints.get_edited_preset())
        carry_over_model_settings(bundle.prints.get_edited_preset().config, process_config);
    nlohmann::json process_preset = flattened(process_config, process->name, "process");
    process_preset["compatible_printers"]           = this_machine;
    process_preset["compatible_printers_condition"] = "";
    if (!is_selected_printer)
        process_preset["curr_bed_type"] = bed_type_of(*machine, app_config);
    request.process_json = write_preset(folder / "process.json", process_preset);

    nlohmann::json machine_preset = flattened(machine->config, machine->name, "machine");
    for (const char* key : HOST_SETTINGS)
        machine_preset.erase(key);
    Fleet::fit_to_hotends(machine_preset, request.hotends);
    request.machine_json = write_preset(folder / "machine.json", machine_preset);

    BOOST_LOG_TRIVIAL(info) << "Fleet: slicing for \"" << machine->name << "\" with \"" << process->name << "\"";
    return true;
}

} // namespace

void carry_over_model_settings(const DynamicPrintConfig& edited, DynamicPrintConfig& process)
{
    for (const char* key : MODEL_SETTINGS) {
        const ConfigOption* mine = edited.option(key);
        // Lists hold one value per nozzle, and the other printer can have a different number of them.
        if (mine != nullptr && mine->is_scalar())
            process.set_key_value(key, mine->clone());
    }
}

std::string prepare_mismatch(const std::string& prepare_printer, const std::string& printer_name, const std::string& printer_preset)
{
    if (printer_preset == prepare_printer)
        return {};
    return "Prepare is set up for " + prepare_printer + ", not for " + printer_name + " (" + printer_preset +
           "). Nothing was sent. Pick " + printer_preset + " in Prepare, slice, and send again.";
}

bool is_prepared_for(const PresetBundle& bundle, const Fleet::PrinterRecord& printer)
{
    const Preset* machine = printer.printer_preset.empty() ? nullptr : as_edited(bundle.printers, printer.printer_preset);
    return machine == nullptr || machine == &bundle.printers.get_edited_preset();
}

const Preset* printer_tuning_for(const Preset& chosen, const std::vector<const Preset*>& candidates)
{
    // His own profiles have a parent or were made by hand. What he set in them is meant.
    if (!chosen.is_system || is_made_for_a_printer(chosen))
        return nullptr;
    const std::string material = text_option(chosen.config, "filament_type");
    for (const Preset* candidate : candidates)
        if (candidate->is_system && is_made_for_a_printer(*candidate) && text_option(candidate->config, "filament_vendor") == "Generic" &&
            text_option(candidate->config, "filament_type") == material && is_support_material(*candidate) == is_support_material(chosen))
            return candidate;
    return nullptr;
}

void take_printer_tuning(DynamicPrintConfig& filament, const DynamicPrintConfig& tuned)
{
    for (const char* key : PRINTER_TUNED_SETTINGS) {
        const auto* from = dynamic_cast<const ConfigOptionVectorBase*>(tuned.option(key));
        auto*       to   = dynamic_cast<ConfigOptionVectorBase*>(filament.option(key));
        if (from == nullptr || to == nullptr || from->empty())
            continue;
        // One value per nozzle variant, and the two profiles don't have to list the same ones.
        for (size_t i = 0; i < to->size(); ++i)
            to->set_at(from, i, 0);
    }
}

std::vector<Fleet::ProjectFilament> fleet_project_filaments(const PresetBundle& bundle)
{
    std::vector<Fleet::ProjectFilament> filaments;
    for (size_t i = 0; i < bundle.filament_presets.size(); ++i) {
        Fleet::ProjectFilament filament;
        filament.index = int(i);
        filament.color = project_color(bundle, i);
        if (const Preset* preset = as_edited(bundle.filaments, bundle.filament_presets[i]))
            filament.material = text_option(preset->config, "filament_type");
        filaments.push_back(std::move(filament));
    }
    return filaments;
}

std::vector<Fleet::ProjectFilament> fleet_plate_filaments(const PresetBundle& bundle, const PartPlate& plate)
{
    std::vector<Fleet::ProjectFilament> filaments = fleet_project_filaments(bundle);
    const std::vector<int>              used      = plate.get_extruders(true); // these count from 1
    if (!used.empty())
        filaments.erase(std::remove_if(filaments.begin(), filaments.end(),
                                       [&used](const Fleet::ProjectFilament& filament) {
                                           return std::find(used.begin(), used.end(), filament.index + 1) == used.end();
                                       }),
                        filaments.end());
    return filaments;
}

std::optional<PlateSize> fleet_printer_room(const PresetBundle& bundle, const std::string& printer_preset)
{
    const Preset* machine = printer_preset.empty() ? nullptr : as_edited(bundle.printers, printer_preset);
    if (machine == nullptr)
        return std::nullopt;
    const auto* area   = machine->config.option<ConfigOptionPoints>("printable_area");
    const auto* height = machine->config.option<ConfigOptionFloat>("printable_height");
    if (area == nullptr || area->values.empty() || height == nullptr)
        return std::nullopt;
    const Vec2d bed = BoundingBoxf(area->values).size();
    return PlateSize{bed.x(), bed.y(), height->value};
}

bool write_fleet_presets(const PresetBundle& bundle, AppConfig& app_config, const Fleet::PrinterRecord& printer,
                         Fleet::SliceRequest& request, std::string& error)
{
    try {
        return write_presets(bundle, app_config, printer, request, error);
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: preparing the profiles failed: " << ex.what();
        error = std::string("The profiles couldn't be prepared: ") + ex.what();
        return false;
    }
}

}} // namespace Slic3r::GUI
