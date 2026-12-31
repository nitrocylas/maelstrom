#include "FleetPrepareSlots.hpp"

#include "FleetPresets.hpp"
#include "GUI_App.hpp"
#include "GUI_ObjectList.hpp"
#include "Plater.hpp"
#include "PresetComboBoxes.hpp"
#include "slic3r/Fleet/FleetService.hpp"
#include "slic3r/Fleet/NozzleSides.hpp"
#include "slic3r/Fleet/SlotColors.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"

#include "libslic3r/PresetBundle.hpp"

#include <boost/log/trivial.hpp>

#include <map>
#include <optional>
#include <vector>

namespace Slic3r {
namespace GUI {

namespace {

// Same keys build_filament_ams_list() gives a first unit: the flag marks the main extruder.
constexpr int MAIN_EXTRUDER = 0x10000;
// The colour type Orca writes for a plain one-colour spool.
constexpr const char* SINGLE_COLOR = "1";
// Keeps a Fleet printer's list apart from a list Orca's own device connection loaded.
constexpr const char* DEVICE_PREFIX = "fleet:";

DynamicPrintConfig tray_of(const Fleet::FilamentSlot& slot, int position, const PresetBundle& bundle)
{
    const std::string color = Fleet::normalize_color(slot.color);
    DynamicPrintConfig tray;
    tray.set_key_value("filament_id", new ConfigOptionStrings{slot.loaded ? bundle.filaments.filament_id_by_type(slot.material) : ""});
    tray.set_key_value("tag_uid", new ConfigOptionStrings{""});
    tray.set_key_value("ams_id", new ConfigOptionStrings{"0"});
    tray.set_key_value("slot_id", new ConfigOptionStrings{std::to_string(position)});
    tray.set_key_value("filament_type", new ConfigOptionStrings{slot.loaded ? slot.material : ""});
    tray.set_key_value("tray_name", new ConfigOptionStrings{slot.label});
    tray.set_key_value("filament_colour", new ConfigOptionStrings{color});
    tray.set_key_value("filament_multi_colour", new ConfigOptionStrings{});
    tray.set_key_value("filament_colour_type", new ConfigOptionStrings{SINGLE_COLOR});
    tray.set_key_value("filament_exist", new ConfigOptionBools{slot.loaded});
    tray.set_key_value("filament_slot_placeholder", new ConfigOptionBools{false});
    tray.set_key_value("filament_is_support", new ConfigOptionBools{false});
    return tray;
}

// Orca's own connection already fills the list for printers it can ask, the K2's CFS for one.
bool orca_reads_the_slots()
{
    NetworkAgent* agent = wxGetApp().getAgent();
    return agent != nullptr && agent->get_filament_sync_mode() != FilamentSyncMode::none;
}

void take_colors(const std::vector<Fleet::ColorTake>& takes)
{
    PresetBundle&       bundle = *wxGetApp().preset_bundle;
    DynamicPrintConfig& config = bundle.project_config;
    auto* head = static_cast<ConfigOptionStrings*>(config.option("filament_colour")->clone());
    auto* type = static_cast<ConfigOptionStrings*>(config.option("filament_colour_type")->clone());
    auto* pack = static_cast<ConfigOptionStrings*>(config.option("filament_multi_colour")->clone());
    for (const Fleet::ColorTake& take : takes) {
        const size_t index = size_t(take.filament);
        for (ConfigOptionStrings* option : {head, type, pack})
            if (index >= option->values.size())
                option->values.resize(index + 1);
        head->values[index] = take.color;
        type->values[index] = SINGLE_COLOR;
        pack->values[index] = take.color;
    }

    DynamicPrintConfig changed;
    changed.set_key_value("filament_colour", head);
    changed.set_key_value("filament_colour_type", type);
    changed.set_key_value("filament_multi_colour", pack);
    config.apply(changed);

    Plater* plater = wxGetApp().plater();
    plater->on_config_change(changed);
    plater->update_filament_colors_in_full_config();
    plater->update_project_dirty_from_presets();
    for (PlaterPresetComboBox* combo : plater->sidebar().combos_filament())
        combo->update();
    plater->sidebar().obj_list()->update_filament_colors();
    // Flush volumes and the rest follow a colour change the same way as when he picks one.
    for (const Fleet::ColorTake& take : takes) {
        auto* event = new wxCommandEvent(EVT_FILAMENT_COLOR_CHANGED);
        event->SetInt(take.filament);
        wxQueueEvent(plater, event);
    }
}

} // namespace

FleetPrepareSlots::FleetPrepareSlots(Fleet::FleetService& service)
    : m_service(service), m_self(std::make_shared<FleetPrepareSlots*>(this))
{
    m_service.set_status_listener(
        [self = std::weak_ptr<FleetPrepareSlots*>(m_self)](const std::string& id, const Fleet::PrinterStatus&) {
            wxGetApp().CallAfter([self, id]() {
                if (const std::shared_ptr<FleetPrepareSlots*> slots = self.lock(); slots && (*slots)->m_shown == id)
                    (*slots)->refresh(true);
            });
        },
        Fleet::FleetService::Listener::Prepare);
}

FleetPrepareSlots::~FleetPrepareSlots()
{
    m_self.reset();
    m_service.set_status_listener(nullptr, Fleet::FleetService::Listener::Prepare);
}

void FleetPrepareSlots::printer_changed()
{
    m_taken_from.clear();
    refresh(true);
}

void FleetPrepareSlots::refresh(bool take)
{
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr || wxGetApp().preset_bundle == nullptr)
        return;
    PresetBundle& bundle = *wxGetApp().preset_bundle;

    const std::optional<Fleet::PrinterRecord> printer =
        orca_reads_the_slots() ? std::nullopt : Fleet::fleet_printer_for(m_service.printers(), bundle.printers.get_selected_preset_name());
    if (!printer) {
        if (!m_shown.empty())
            plater->sidebar().load_slot_list({}, "");
        m_shown.clear();
        return;
    }

    const Fleet::PrinterStatus status = m_service.status(printer->id);
    if (m_shown != printer->id)
        m_service.poll_soon(printer->id);
    m_shown = printer->id;
    if (!status.slots_known)
        return; // the listener comes back when the printer has answered

    std::map<int, DynamicPrintConfig> list;
    for (size_t i = 0; i < status.slots.size(); ++i)
        list.emplace((status.slots[i].head == Fleet::LEFT_HEAD ? 0 : MAIN_EXTRUDER) + int(i), tray_of(status.slots[i], int(i), bundle));
    plater->sidebar().load_slot_list(std::move(list), DEVICE_PREFIX + printer->id);

    const std::string loadout = printer->id + "|" + Fleet::loadout_key(status.slots);
    if (!take || loadout == m_taken_from)
        return;
    m_taken_from = loadout;
    const std::vector<Fleet::ColorTake> takes = Fleet::colors_to_take(fleet_project_filaments(bundle), status.slots);
    if (takes.empty())
        return;
    BOOST_LOG_TRIVIAL(info) << "Fleet: " << takes.size() << " project colour(s) set to what " << printer->name << " has loaded";
    take_colors(takes);
}

} // namespace GUI
} // namespace Slic3r
