#ifndef slic3r_FleetPresets_hpp_
#define slic3r_FleetPresets_hpp_

#include "FleetPlateCheck.hpp"
#include "slic3r/Fleet/FleetSlicer.hpp"
#include "slic3r/Fleet/FleetTypes.hpp"

#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

class AppConfig;
class DynamicPrintConfig;
class Preset;
class PresetBundle;

namespace GUI {

class PartPlate;

// Works out which presets the open project should be sliced with on one of the Fleet's printers,
// and writes them as files for the slicer child process. Reads the app's presets and changes
// nothing about them or about what is selected. UI thread only.

// Every filament of the open project, whether a plate uses it or not.
std::vector<Fleet::ProjectFilament> fleet_project_filaments(const PresetBundle& bundle);
// The project can have more filaments than this plate needs.
std::vector<Fleet::ProjectFilament> fleet_plate_filaments(const PresetBundle& bundle, const PartPlate& plate);

// How much room a printer preset has, empty when it isn't installed or doesn't say.
std::optional<PlateSize> fleet_printer_room(const PresetBundle& bundle, const std::string& printer_preset);

// The filament library's "Bambu PLA Silk @System" and the like fit every printer because nobody tuned them for one.
// This finds the target printer's own generic profile of the same material; `candidates` are the filaments that fit
// that printer. Null when `chosen` is made for the printer already, or the printer has no such profile.
const Preset* printer_tuning_for(const Preset& chosen, const std::vector<const Preset*>& candidates);

// Takes over what belongs to the machine and not to the plastic: flow and pressure advance.
void take_printer_tuning(DynamicPrintConfig& filament, const DynamicPrintConfig& tuned);

// Copies every model choice of the open project (supports, walls, infill...) into the profile picked for another
// printer, so the model prints the way it was sliced.
void carry_over_model_settings(const DynamicPrintConfig& edited, DynamicPrintConfig& process);

// Empty when Prepare is set up for the printer preset of the Fleet printer being sent to, else why nothing goes out.
std::string prepare_mismatch(const std::string& prepare_printer, const std::string& printer_name, const std::string& printer_preset);

// The same question before anything is sliced. True too when the preset isn't known here, sending explains that better.
bool is_prepared_for(const PresetBundle& bundle, const Fleet::PrinterRecord& printer);

// Fills in machine_json, process_json and filament_jsons of `request`, inside request.work_dir.
// false: `error` says what is missing, in words for the user.
bool write_fleet_presets(const PresetBundle& bundle, AppConfig& app_config, const Fleet::PrinterRecord& printer,
                         Fleet::SliceRequest& request, std::string& error);

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_FleetPresets_hpp_
