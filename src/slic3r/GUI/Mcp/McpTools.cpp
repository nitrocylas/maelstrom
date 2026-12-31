#include "McpTools.hpp"

#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Fleet/FleetService.hpp"
#include "slic3r/Fleet/SpoolEdit.hpp"
#include "slic3r/GUI/BackgroundSlicingProcess.hpp"
#include "slic3r/GUI/FleetAlerts.hpp"
#include "slic3r/GUI/FleetJobs.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Tab.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <wx/msgdlg.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace Slic3r::GUI::Mcp {

namespace {

// Long enough for the user to read the question and walk over from the printer.
constexpr auto ASK_LIMIT      = std::chrono::minutes(10);
constexpr auto UI_LIMIT       = std::chrono::seconds(60);
constexpr auto PRINTER_LIMIT  = std::chrono::seconds(90);
constexpr int  SLICE_WAIT_MAX = 55;  // s, AI apps give up on a tool call after about a minute
constexpr int  SLICE_WAIT_DEF = 45;
constexpr auto SLICE_POLL     = std::chrono::milliseconds(500);
constexpr int  FOUND_MAX      = 40;
constexpr std::size_t TOOLTIP_MAX = 300;

json object_schema(json properties, std::vector<std::string> required = {})
{
    return json{{"type", "object"}, {"properties", std::move(properties)}, {"required", required}, {"additionalProperties", false}};
}

const json PLATE = {{"type", "integer"}, {"minimum", 1}, {"description", "Plate number, counted from 1. Leave out for the plate that is selected."}};

std::string text_arg(const json& arguments, const char* key)
{
    const auto it = arguments.find(key);
    if (it == arguments.end() || !it->is_string() || it->get<std::string>().empty())
        throw std::invalid_argument(std::string("Needs \"") + key + "\" as text");
    return it->get<std::string>();
}

std::string squeeze(std::string text)
{
    text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c); }), text.end());
    return boost::algorithm::to_lower_copy(text);
}

// Which preset a setting lives in, or nothing when it isn't one an AI may change.
std::optional<Preset::Type> preset_of(const std::string& key)
{
    const auto has = [&key](const std::vector<std::string>& keys) { return std::find(keys.begin(), keys.end(), key) != keys.end(); };
    if (has(Preset::print_options()))
        return Preset::TYPE_PRINT;
    if (has(Preset::printer_options()))
        return Preset::TYPE_PRINTER;
    if (has(Preset::filament_options()))
        return Preset::TYPE_FILAMENT;
    return std::nullopt;
}

const char* preset_name(Preset::Type type)
{
    switch (type) {
    case Preset::TYPE_PRINT: return "process";
    case Preset::TYPE_PRINTER: return "printer";
    case Preset::TYPE_FILAMENT: return "filament";
    default: return "other";
    }
}

std::string value_of(const DynamicPrintConfig& config, const std::string& key)
{
    const ConfigOption* option = config.option(key);
    return option != nullptr ? option->serialize() : std::string();
}

Fleet::FleetService& fleet()
{
    Fleet::FleetService* service = wxGetApp().fleet_service();
    if (service == nullptr)
        throw std::runtime_error("The printers aren't running in this window");
    return *service;
}

Plater& plater()
{
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr)
        throw std::runtime_error("The main window isn't ready yet");
    return *plater;
}

constexpr const char* OPENING_PROJECT = "Maelstrom is just opening a project. Try again in a moment.";

// Until then the plate and the settings belong to neither project.
void refuse_while_opening()
{
    if (wxGetApp().mainframe == nullptr || wxGetApp().mainframe->is_opening_project())
        throw std::runtime_error(OPENING_PROJECT);
}

// He sees this in Maelstrom, not the AI. Yes is never the default, so a stray Enter says no.
bool user_allows(const wxString& question)
{
    MainFrame*      parent = wxGetApp().mainframe;
    if (parent != nullptr && parent->IsIconized())
        parent->Restore();
    if (parent != nullptr)
        parent->Raise();
    wxMessageDialog dialog(parent, question, _L("An AI app is asking"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
    return dialog.ShowModal() == wxID_YES;
}

void tell_user(const std::string& text)
{
    wxMessageDialog(wxGetApp().mainframe, from_u8(text), _L("An AI app is asking"), wxOK | wxICON_INFORMATION).ShowModal();
}

json overview()
{
    Plater&             plate_owner = plater();
    const PresetBundle& bundle      = *wxGetApp().preset_bundle;
    PartPlateList&      plates      = plate_owner.get_partplate_list();
    const DynamicPrintConfig full   = bundle.full_config();

    json filaments = json::array();
    const auto* colours = bundle.project_config.option<ConfigOptionStrings>("filament_colour");
    const auto* types   = full.option<ConfigOptionStrings>("filament_type");
    for (std::size_t i = 0; i < bundle.filament_presets.size(); ++i)
        filaments.push_back(json{{"number", i + 1},
                                 {"preset", bundle.filament_presets[i]},
                                 {"type", types != nullptr && i < types->values.size() ? types->values[i] : ""},
                                 {"colour", colours != nullptr && i < colours->values.size() ? colours->values[i] : ""}});

    json plate_list = json::array();
    for (int i = 0; i < plates.get_plate_count(); ++i) {
        PartPlate* plate   = plates.get_plate(i);
        json       objects = json::array();
        for (const ModelObject* object : plate->get_objects_on_this_plate())
            objects.push_back(object->name);
        plate_list.push_back(json{{"number", i + 1}, {"name", plate->get_plate_name()}, {"objects", objects},
                                  {"sliced", plate->is_slice_result_valid()}});
    }

    return json{{"project", into_u8(plate_owner.get_project_name())},
                {"file", into_u8(plate_owner.get_project_filename(".3mf"))},
                {"unsaved_changes", plate_owner.is_project_dirty() || plate_owner.is_presets_dirty()},
                {"printer_preset", bundle.printers.get_edited_preset().name},
                {"process_preset", bundle.prints.get_edited_preset().name},
                {"filaments", filaments},
                {"plates", plate_list},
                {"selected_plate", plates.get_curr_plate_index() + 1}};
}

json printers()
{
    Fleet::FleetService& service = fleet();
    json                 list    = json::array();
    for (const Fleet::PrinterRecord& record : service.printers()) {
        json entry = Fleet::to_public_json(record);
        // The AI has no use for where the printer is on the network or its serial number.
        for (const char* key : {"host", "serial", "has_code", "host_type"})
            entry.erase(key);
        entry["status"] = Fleet::to_json(service.status(record.id));
        list.push_back(std::move(entry));
    }
    return json{{"printers", list}};
}

json find_settings(const json& arguments)
{
    const std::string wanted = boost::algorithm::to_lower_copy(text_arg(arguments, "text"));
    const DynamicPrintConfig full = wxGetApp().preset_bundle->full_config();
    json found = json::array();
    for (const auto& [key, definition] : print_config_def.options) {
        const std::optional<Preset::Type> type = preset_of(key);
        if (!type)
            continue;
        const std::string label = definition.label.empty() ? definition.full_label : definition.label;
        if (boost::algorithm::to_lower_copy(key).find(wanted) == std::string::npos &&
            boost::algorithm::to_lower_copy(label).find(wanted) == std::string::npos &&
            boost::algorithm::to_lower_copy(definition.tooltip).find(wanted) == std::string::npos)
            continue;
        json entry{{"key", key}, {"label", label}, {"category", definition.category}, {"preset", preset_name(*type)},
                   {"value", value_of(full, key)}, {"about", definition.tooltip.substr(0, TOOLTIP_MAX)}};
        if (!definition.enum_values.empty())
            entry["choices"] = definition.enum_values;
        found.push_back(std::move(entry));
        if (int(found.size()) >= FOUND_MAX)
            break;
    }
    return json{{"settings", found}, {"more_left_out", int(found.size()) >= FOUND_MAX}};
}

json get_settings(const json& arguments)
{
    const auto keys = arguments.find("keys");
    if (keys == arguments.end() || !keys->is_array() || keys->empty())
        throw std::invalid_argument("Needs \"keys\", a list of setting keys. find_settings gives them.");
    const DynamicPrintConfig full = wxGetApp().preset_bundle->full_config();
    json values = json::object();
    for (const json& key : *keys) {
        if (!key.is_string() || !full.has(key.get<std::string>()))
            throw std::invalid_argument("There is no setting " + key.dump());
        values[key.get<std::string>()] = value_of(full, key);
    }
    return json{{"values", values}};
}

json set_settings(const json& arguments)
{
    const auto settings = arguments.find("settings");
    if (settings == arguments.end() || !settings->is_object() || settings->empty())
        throw std::invalid_argument("Needs \"settings\", an object of setting key to new value");

    std::map<Preset::Type, std::vector<std::pair<std::string, std::string>>> by_preset;
    for (const auto& [key, value] : settings->items()) {
        const std::optional<Preset::Type> type = preset_of(key);
        if (!type)
            throw std::invalid_argument("There is no setting " + key + " that can be changed. find_settings gives the keys.");
        // The filament tab edits one filament at a time, the one picked there, so a change could land on the wrong one.
        if (*type == Preset::TYPE_FILAMENT)
            throw std::invalid_argument(key + " is a filament setting. Those can't be changed from here yet, ask the user to change it in Maelstrom.");
        by_preset[*type].emplace_back(key, setting_text(value));
    }
    refuse_while_opening();
    std::vector<SettingsGroup> groups;
    for (const auto& entry : by_preset) {
        const auto& values = entry.second;
        Tab*        tab    = wxGetApp().get_tab(entry.first);
        if (tab == nullptr)
            throw std::runtime_error(std::string("The ") + preset_name(entry.first) + " settings aren't open");
        groups.push_back({preset_name(entry.first), [tab, &values] { tab->check_preset_config_values(values); },
                          [tab, &values] { tab->apply_preset_config_values(values); }}); // all of one preset or none of it, see there
    }
    apply_together(groups);

    const DynamicPrintConfig full = wxGetApp().preset_bundle->full_config();
    json now = json::object();
    for (const auto& [key, value] : settings->items())
        now[key] = value_of(full, key);
    return json{{"changed", now}, {"note", "Only the open project changed, nothing is saved. Slice again to see what it does."}};
}

// The plate's numbers once it is sliced, or what stops it.
json slice_report(int plate_number)
{
    PartPlateList& plates = plater().get_partplate_list();
    PartPlate*     plate  = plates.get_plate(plate_number - 1);
    json           report{{"plate", plate_number}};
    const bool     running = plater().background_process().running();

    std::vector<std::string> warnings;
    std::set<std::string>    seen;
    if (const Print* print = plate->fff_print(); print != nullptr) {
        const auto take = [&](const PrintStateBase::StateWithWarnings& state) {
            for (const PrintStateBase::Warning& warning : state.warnings)
                if (seen.insert(warning.message).second)
                    warnings.push_back(warning.message);
        };
        for (int step = 0; step < int(psCount); ++step)
            take(print->step_state_with_warnings(PrintStep(step)));
        for (const PrintObject* object : print->objects())
            for (int step = 0; step < int(posCount); ++step)
                take(object->step_state_with_warnings(PrintObjectStep(step)));
    }
    // The ones about the finished G-code, like a bed that is hot for its filament, are kept apart from the steps' own.
    if (plate->is_slice_result_valid() && plate->get_slice_result() != nullptr)
        for (GCodeProcessorResult::SliceWarning warning : plate->get_slice_result()->warnings) {
            const std::string text = into_u8(Plater::get_slice_warning_string(warning));
            if (!text.empty() && seen.insert(text).second)
                warnings.push_back(text);
        }
    report["warnings"] = warnings;

    if (!plate->is_slice_result_valid() || plate->get_slice_result() == nullptr) {
        report["state"] = running ? "slicing" : "not sliced";
        if (!running)
            if (Print* print = plate->fff_print(); print != nullptr && !print->empty())
                if (const StringObjectException problem = print->validate(); !problem.string.empty())
                    report["problem"] = problem.string;
        return report;
    }

    const GCodeProcessorResult& result     = *plate->get_slice_result();
    const auto&                 statistics = result.print_statistics;
    const DynamicPrintConfig    full       = wxGetApp().preset_bundle->full_config();
    const auto*                 density    = full.option<ConfigOptionFloats>("filament_density");
    json   grams = json::object();
    double total = 0;
    for (const auto& [filament, volume] : statistics.total_volumes_per_extruder) {
        const double per_cm3 = density != nullptr && filament < density->values.size() ? density->values[filament] : 1.24;
        const double weight  = volume * per_cm3 / 1000.;
        grams[std::to_string(filament + 1)] = std::round(weight * 10) / 10;
        total += weight;
    }
    const double seconds = statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time;
    report["state"]            = "sliced";
    report["print_time"]       = duration_text(seconds);
    report["print_seconds"]    = std::lround(seconds);
    report["grams"]            = std::round(total * 10) / 10;
    report["grams_by_filament"] = grams;
    report["filament_changes"] = statistics.total_filament_changes;
    return report;
}

json send(const json& arguments)
{
    refuse_while_opening();
    const auto names = arguments.find("printers");
    if (names == arguments.end() || !names->is_array() || names->empty())
        throw std::invalid_argument("Needs \"printers\", a list of printer names");
    FleetJobs* jobs = wxGetApp().fleet_jobs();
    if (jobs == nullptr)
        throw std::runtime_error("The printers aren't running in this window");

    const std::vector<Fleet::PrinterRecord> records = fleet().printers();
    std::vector<std::string> ids, chosen;
    for (const json& name : *names) {
        if (!name.is_string())
            throw std::invalid_argument("Printer names are text");
        const Fleet::PrinterRecord& record = find_printer(records, name.get<std::string>());
        ids.push_back(record.id);
        chosen.push_back(record.name);
    }
    PartPlateList& plates = plater().get_partplate_list();
    const int      plate  = plate_argument(arguments, plates.get_plate_count(), plates.get_curr_plate_index() + 1);

    // Each printer gets the plate sliced for itself and then waits on the Fleet tab, where he looks it
    // over and presses Send. Nothing goes out from here.
    wxGetApp().mainframe->select_tab(wxString(TAB_ID_FLEET));
    jobs->prepare(ids, plate);
    return json{{"state", "waiting for the user"},
                {"printers", chosen},
                {"plate", plate},
                {"note", "Maelstrom slices the plate for each printer and shows it on its Fleet tab. Nothing is sent until "
                         "the user presses Send there, so don't tell them it is printing."}};
}

} // namespace

std::vector<ToolSpec> McpTools::specs() const
{
    const json text  = {{"type", "string"}};
    return {
        {"get_overview", "The open project: its file, printer and process presets, filaments with colours, and the plates with their objects and whether they are sliced.",
         object_schema(json::object()), true},
        {"list_printers", "Every printer Maelstrom runs: name, kind, preset, and live status (state, job, progress, layer, temperatures, filament slots with colours).",
         object_schema(json::object()), true},
        {"find_settings", "Finds slicer settings whose key, name or description contains the text, with their current value and allowed choices. Use it to get the key before get_settings or set_settings.",
         object_schema({{"text", {{"type", "string"}, {"description", "For example \"support\", \"z hop\" or \"prime tower\""}}}}, {"text"}), true},
        {"get_settings", "Current values of settings by key, as Maelstrom writes them (one value per filament or nozzle, comma separated).",
         object_schema({{"keys", {{"type", "array"}, {"items", text}}}}, {"keys"}), true},
        {"set_settings", "Changes process or printer settings of the open project, the same as editing them by hand. All or nothing: one bad value and none change. Nothing is saved to the user's files.",
         object_schema({{"settings", {{"type", "object"}, {"description", "Setting key to new value, e.g. {\"support_threshold_angle\": 25}"}}}}, {"settings"}), false},
        {"slice", "Slices a plate and waits up to wait_seconds for it. Gives print time, grams, filament changes and the slicer's warnings. If it is still slicing, call get_slice_result later.",
         object_schema({{"plate", PLATE}, {"wait_seconds", {{"type", "integer"}, {"minimum", 0}, {"maximum", SLICE_WAIT_MAX}}}}), false},
        {"get_slice_result", "The last slice of a plate: state, print time, grams, filament changes, warnings, or what stops it from slicing.",
         object_schema({{"plate", PLATE}}), true},
        {"save_copy", "Saves the whole project, with the changed settings, as a new .3mf. Never writes over a file that is already there.",
         object_schema({{"path", {{"type", "string"}, {"description", "Full path ending in .3mf"}}}}, {"path"}), false},
        {"send_to_printers", "Gets a plate ready for printers: Maelstrom slices it for each and shows it on its Fleet tab. The user checks it there and presses Send themself; this tool never starts a print.",
         object_schema({{"printers", {{"type", "array"}, {"items", text}}}, {"plate", PLATE}}, {"printers"}), false},
        {"control_print", "Pauses, resumes or cancels the print running on a printer. Maelstrom asks the user first and only does it if they say yes.",
         object_schema({{"printer", text}, {"action", {{"type", "string"}, {"enum", {"pause", "resume", "cancel"}}}}}, {"printer", "action"}), false},
        {"set_slot", "Tells a printer which filament type and colour is in one of its slots. Maelstrom asks the user first. Not while that printer is printing.",
         object_schema({{"printer", text}, {"slot", {{"type", "string"}, {"description", "Label as list_printers shows it, e.g. 1A"}}},
                        {"type", {{"type", "string"}, {"description", "Filament type as the printer names it, e.g. Generic PLA"}}},
                        {"color", {{"type", "string"}, {"description", "#RRGGBB"}}}},
                       {"printer", "slot", "type", "color"}),
         false},
    };
}

json McpTools::on_ui(std::function<json()> work, std::chrono::seconds limit, std::shared_ptr<UiCall> call)
{
    auto promise = std::make_shared<std::promise<json>>();
    std::future<json> answer = promise->get_future();
    wxGetApp().CallAfter([promise, call, work = std::move(work)] {
        if (!call->begin())
            return;
        try {
            promise->set_value(work());
        } catch (...) {
            promise->set_exception(std::current_exception());
        }
    });
    const auto end = std::chrono::steady_clock::now() + limit;
    while (answer.wait_for(std::chrono::milliseconds(200)) != std::future_status::ready) {
        if (m_stopping) {
            call->give_up();
            throw std::runtime_error("Maelstrom is closing");
        }
        if (std::chrono::steady_clock::now() > end)
            throw std::runtime_error(call->give_up() ? "Maelstrom didn't get to it in time, it may be busy. Nothing was done. Try again." :
                                                       "Maelstrom is still working on it and it may still happen. Check before you try again.");
    }
    return answer.get(); // rethrows what the work threw
}

json McpTools::slice(const json& arguments)
{
    const int wait = arguments.contains("wait_seconds") && arguments["wait_seconds"].is_number_integer() ?
                         std::clamp(arguments["wait_seconds"].get<int>(), 0, SLICE_WAIT_MAX) : SLICE_WAIT_DEF;
    const int plate = on_ui([arguments] {
                          PartPlateList& plates = plater().get_partplate_list();
                          const int number = plate_argument(arguments, plates.get_plate_count(), plates.get_curr_plate_index() + 1);
                          const bool is_shown = plates.get_curr_plate_index() == number - 1;
                          switch (slice_start(wxGetApp().mainframe->is_opening_project(), plater().is_background_process_slicing(), is_shown)) {
                          case SliceStart::Loading: throw std::runtime_error(OPENING_PROJECT);
                          case SliceStart::OtherPlate: throw std::runtime_error("Another plate is being sliced. Wait until it is done, then try again.");
                          case SliceStart::Wait: break;
                          case SliceStart::Start:
                              if (!is_shown)
                                  plater().select_plate(number - 1);
                              plater().reslice();
                          }
                          return json(number);
                      }, UI_LIMIT).get<int>();

    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(wait);
    json report;
    do {
        std::this_thread::sleep_for(SLICE_POLL);
        report = on_ui([plate] { return slice_report(plate); }, UI_LIMIT);
    } while (report["state"] == "slicing" && std::chrono::steady_clock::now() < end && !m_stopping);
    return report;
}

json McpTools::ask_and_send(std::function<Question()> ask)
{
    auto promise = std::make_shared<std::promise<Fleet::Result>>();
    std::future<Fleet::Result> answer = promise->get_future();
    auto       call    = std::make_shared<UiCall>();
    const json refused = on_ui([promise, call, ask = std::move(ask)] {
        const Question question = ask();
        if (!user_allows(from_u8(question.text)))
            return json{{"done", false}, {"note", "The user said no."}};
        // Sent from here and not after the wait, so that his Yes can't get lost in between.
        const std::string problem = call->given_up() ? "Your answer came too late, the AI app no longer waits for it." : question.problem();
        if (!problem.empty()) {
            tell_user(problem + "\n\nNothing was sent to the printer.");
            return json{{"done", false}, {"note", problem + " Nothing was sent."}};
        }
        if (!question.send([promise](const Fleet::Result& result) { promise->set_value(result); }))
            throw std::runtime_error("That printer isn't connected");
        return json();
    }, ASK_LIMIT, call);
    if (!refused.is_null())
        return refused;
    const auto end = std::chrono::steady_clock::now() + PRINTER_LIMIT;
    while (answer.wait_for(std::chrono::milliseconds(200)) != std::future_status::ready) {
        if (m_stopping || std::chrono::steady_clock::now() > end)
            return json{{"done", false}, {"note", "Asked the printer, but it hasn't answered yet. Check list_printers."}};
    }
    const Fleet::Result result = answer.get();
    return result.ok ? json{{"done", true}} : json{{"done", false}, {"error", result.error}};
}

json McpTools::control(const json& arguments)
{
    const std::optional<Fleet::JobAction> action = job_action(text_arg(arguments, "action"));
    if (!action)
        throw std::invalid_argument("action is pause, resume or cancel");
    const std::string wanted = text_arg(arguments, "printer");
    return ask_and_send([=] {
        const Fleet::PrinterRecord record = find_printer(fleet().printers(), wanted);
        const Fleet::PrinterStatus status = fleet().status(record.id);
        const wxString what = *action == Fleet::JobAction::Pause ? _L("pause") : *action == Fleet::JobAction::Resume ? _L("resume") : _L("CANCEL");
        const wxString question = wxString::Format(_L("An AI app wants to %s the print on %s (%s).\n\nDo you want that?"), what,
                                                   from_u8(record.name), from_u8(status.job_name.empty() ? std::string("no job name") : status.job_name));
        return Question{into_u8(question),
                        [id = record.id, status, action] { return late_yes_problem(status, fleet().status(id), *action); },
                        [id = record.id, action](std::function<void(const Fleet::Result&)> done) { return fleet().control(id, *action, std::move(done)); }};
    });
}

json McpTools::set_slot(const json& arguments)
{
    const std::string wanted = text_arg(arguments, "printer"), label = text_arg(arguments, "slot");
    const std::string type = text_arg(arguments, "type"), color = Fleet::normalize_color(text_arg(arguments, "color"));
    if (color.empty())
        throw std::invalid_argument("color is #RRGGBB");
    return ask_and_send([=] {
        const Fleet::PrinterRecord record = find_printer(fleet().printers(), wanted);
        const Fleet::PrinterStatus status = fleet().status(record.id);
        const std::optional<Fleet::FilamentSlot> slot = find_slot(status.slots, label);
        if (!slot)
            throw std::invalid_argument(record.name + " has no slot " + label + ". list_printers shows the labels.");
        const Fleet::SpoolEdit edit{slot->unit, slot->index, type, color};
        if (const Fleet::Result check = Fleet::check_spool_edit(record.kind, status, edit); !check.ok)
            throw std::invalid_argument(check.error);
        const wxString question = wxString::Format(_L("An AI app wants to set slot %s on %s to %s %s.\n\nDo you want that?"),
                                                   from_u8(slot->label), from_u8(record.name), from_u8(type), from_u8(color));
        return Question{into_u8(question),
                        // A print may have started while he was looking at it.
                        [record, edit] { return Fleet::check_spool_edit(record.kind, fleet().status(record.id), edit).error; },
                        [id = record.id, edit](std::function<void(const Fleet::Result&)> done) { return fleet().set_spool(id, edit, std::move(done)); }};
    });
}

ToolResult McpTools::run(const std::string& name, const json& arguments)
{
    BOOST_LOG_TRIVIAL(info) << "AI app ran " << name;
    if (name == "get_overview")
        return {on_ui(overview, UI_LIMIT)};
    if (name == "list_printers")
        return {on_ui(printers, UI_LIMIT)};
    if (name == "find_settings")
        return {on_ui([arguments] { return find_settings(arguments); }, UI_LIMIT)};
    if (name == "get_settings")
        return {on_ui([arguments] { return get_settings(arguments); }, UI_LIMIT)};
    if (name == "set_settings")
        return {on_ui([arguments] { return set_settings(arguments); }, UI_LIMIT)};
    if (name == "slice")
        return {slice(arguments)};
    if (name == "get_slice_result")
        return {on_ui([arguments] {
                    PartPlateList& plates = plater().get_partplate_list();
                    return slice_report(plate_argument(arguments, plates.get_plate_count(), plates.get_curr_plate_index() + 1));
                }, UI_LIMIT)};
    if (name == "save_copy") {
        const boost::filesystem::path path(text_arg(arguments, "path"));
        if (!path.is_absolute() || boost::algorithm::to_lower_copy(path.extension().string()) != ".3mf")
            throw std::invalid_argument("path must be a full path ending in .3mf");
        if (boost::filesystem::exists(path))
            throw std::invalid_argument("There is already a file there. Pick a new name, this never writes over one.");
        if (!boost::filesystem::is_directory(path.parent_path()))
            throw std::invalid_argument("That folder doesn't exist");
        const bool saved = on_ui([path] {
            refuse_while_opening();
            return json(plater().export_3mf_copy(path));
        }, std::chrono::minutes(5)).get<bool>();
        return saved ? ToolResult{json{{"saved", path.string()}}} : ToolResult{"Saving failed", true};
    }
    if (name == "send_to_printers")
        return {on_ui([arguments] { return send(arguments); }, UI_LIMIT)};
    if (name == "control_print")
        return {control(arguments)};
    if (name == "set_slot")
        return {set_slot(arguments)};
    throw std::invalid_argument("There is no tool called " + name);
}

const Fleet::PrinterRecord& find_printer(const std::vector<Fleet::PrinterRecord>& printers, const std::string& wanted)
{
    const std::string key = squeeze(wanted);
    for (const Fleet::PrinterRecord& record : printers)
        if (record.id == wanted || squeeze(record.name) == key)
            return record;
    std::string names;
    for (const Fleet::PrinterRecord& record : printers)
        names += (names.empty() ? "" : ", ") + record.name;
    throw std::invalid_argument("There is no printer called \"" + wanted + "\". There are: " + (names.empty() ? "none" : names));
}

std::optional<Fleet::FilamentSlot> find_slot(const std::vector<Fleet::FilamentSlot>& slots, const std::string& label)
{
    const std::string key = squeeze(label);
    for (const Fleet::FilamentSlot& slot : slots)
        if (squeeze(slot.label) == key)
            return slot;
    return std::nullopt;
}

std::string setting_text(const json& value)
{
    if (value.is_string())
        return value.get<std::string>();
    if (value.is_boolean())
        return value.get<bool>() ? "1" : "0";
    if (value.is_number_integer())
        return std::to_string(value.get<long long>());
    if (value.is_number()) {
        std::ostringstream out;
        out.precision(10);
        out << value.get<double>();
        return out.str();
    }
    throw std::invalid_argument("A setting is text, a number or true/false, not " + value.dump());
}

std::optional<Fleet::JobAction> job_action(const std::string& word)
{
    const std::string key = squeeze(word);
    if (key == "pause")
        return Fleet::JobAction::Pause;
    if (key == "resume")
        return Fleet::JobAction::Resume;
    if (key == "cancel" || key == "stop")
        return Fleet::JobAction::Cancel;
    return std::nullopt;
}

std::string duration_text(double seconds)
{
    long long left = std::llround(std::max(0., seconds));
    const long long days = left / 86400, hours = left % 86400 / 3600, minutes = left % 3600 / 60;
    std::string text;
    if (days > 0)
        text += std::to_string(days) + "d ";
    if (days > 0 || hours > 0)
        text += std::to_string(hours) + "h ";
    return text + std::to_string(minutes) + "m";
}

bool UiCall::begin()
{
    m_begun = true;
    return !m_given_up;
}

bool UiCall::give_up()
{
    m_given_up = true;
    return !m_begun;
}

std::string late_yes_problem(const Fleet::PrinterStatus& asked, const Fleet::PrinterStatus& now, Fleet::JobAction action)
{
    if (!is_same_print(asked, now))
        return "The printer is no longer on the print you were asked about.";
    if (action != Fleet::JobAction::Cancel && asked.state != now.state)
        return "The print was paused or resumed in the meantime.";
    return {};
}

SliceStart slice_start(bool is_opening, bool is_slicing, bool same_plate)
{
    if (is_opening)
        return SliceStart::Loading;
    if (is_slicing)
        return same_plate ? SliceStart::Wait : SliceStart::OtherPlate;
    return SliceStart::Start;
}

void apply_together(const std::vector<SettingsGroup>& groups)
{
    for (const SettingsGroup& group : groups)
        group.check();
    std::string changed;
    for (const SettingsGroup& group : groups) {
        try {
            group.apply();
        } catch (const std::exception& failed) {
            if (changed.empty())
                throw;
            throw std::runtime_error(std::string(failed.what()) + " The " + changed + " settings did change.");
        }
        changed += (changed.empty() ? "" : " and ") + group.name;
    }
}

int plate_argument(const json& arguments, int plate_count, int current)
{
    const auto it = arguments.find("plate");
    if (it == arguments.end() || it->is_null())
        return current;
    if (!it->is_number_integer() || it->get<int>() < 1 || it->get<int>() > plate_count)
        throw std::invalid_argument("plate is a number from 1 to " + std::to_string(plate_count));
    return it->get<int>();
}

} // namespace Slic3r::GUI::Mcp
