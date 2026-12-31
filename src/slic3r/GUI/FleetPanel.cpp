#include "FleetPanel.hpp"

#include "FleetJobs.hpp"
#include "FleetNotifier.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "PageFields.hpp"
#include "Phone/PhoneHost.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Fleet/FleetService.hpp"
#include "slic3r/Fleet/SpoolEdit.hpp"

#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <boost/log/trivial.hpp>

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

json printer_presets()
{
    json                presets = json::array();
    const PresetBundle* bundle  = wxGetApp().preset_bundle;
    if (bundle == nullptr)
        return presets;
    const PrinterPresetCollection& printers = bundle->printers;
    for (const Preset& preset : printers) {
        if (!preset.is_visible || preset.printer_technology() != ptFFF)
            continue;
        const VendorProfile* vendor = printers.get_preset_with_vendor_profile(preset).vendor;
        presets.push_back(json{{"name", preset.name}, {"vendor", vendor != nullptr ? vendor->name : std::string()}});
    }
    return presets;
}

json host_types()
{
    const ConfigOptionDef* option = print_config_def.get("host_type");
    return option != nullptr ? json(option->enum_values) : json::array();
}

} // namespace

FleetPanel::FleetPanel(wxWindow* parent) : FleetView(parent, "web/fleet/index.html", Fleet::FleetService::Listener::Page) {}

FleetPanel::~FleetPanel() { shutdown(); }

void FleetPanel::shutdown()
{
    FleetView::shutdown();
    m_discovery_cancelled.store(true);
    if (m_discovery.joinable())
        m_discovery.join();
}

void FleetPanel::on_page_ready()
{
    FleetJobs* jobs = wxGetApp().fleet_jobs();
    jobs->set_listener([this](const json& update) { post(update); });
    send_state();
    jobs->repeat_all();
    for (const Fleet::PrinterRecord& record : wxGetApp().fleet_service()->printers())
        jobs->printer_changed(record.id);
    if (!wxGetApp().fleet_error().empty())
        send_error(wxGetApp().fleet_error());
    if (m_waiting_send != nullptr) {
        post(*m_waiting_send);
        m_waiting_send.reset();
    }
}

void FleetPanel::on_page_closed()
{
    if (FleetJobs* jobs = wxGetApp().fleet_jobs())
        jobs->set_listener(nullptr);
}

// He may have been in Prepare in the meantime.
void FleetPanel::on_page_back()
{
    post(json{{"type", "project"}, {"project", FleetJobs::project_json()}});
    if (FleetJobs* jobs = wxGetApp().fleet_jobs())
        jobs->repeat_reviews();
}

void FleetPanel::on_status_sent(const std::string& id)
{
    if (FleetJobs* jobs = wxGetApp().fleet_jobs())
        jobs->printer_changed(id);
}

bool FleetPanel::handle(const std::string& type, const json& message)
{
    if (type == "printer.add" || type == "printer.update") {
        if (const auto fields = message.find("printer"); fields != message.end() && fields->is_object())
            save_printer(*fields, type == "printer.add");
    } else if (type == "printer.remove")
        remove_printer(text_field(message, "id"));
    else if (type == "notify.set") {
        if (FleetNotifier* notifier = wxGetApp().fleet_notifier())
            notifier->set_enabled(bool_field(message, "value", true));
    } else if (type == "discover")
        discover();
    else if (type == "phone.get")
        send_phone();
    else if (type == "phone.set") {
        if (Phone::PhoneHost* phone = wxGetApp().phone_host())
            phone->set_enabled(bool_field(message, "value", false));
        send_phone();
    } else if (type == "phone.code") {
        if (Phone::PhoneHost* phone = wxGetApp().phone_host())
            bool_field(message, "value", true) ? phone->show_code() : phone->hide_code();
        send_phone();
    } else if (type == "phone.forget") {
        if (Phone::PhoneHost* phone = wxGetApp().phone_host())
            phone->forget(text_field(message, "phone"));
        send_phone();
    } else
        return wxGetApp().fleet_jobs()->handle(type, message);
    return true;
}

void FleetPanel::send_phone()
{
    if (const Phone::PhoneHost* phone = wxGetApp().phone_host())
        post(phone->settings_json());
}

void FleetPanel::send_state()
{
    Fleet::FleetService* service = wxGetApp().fleet_service();
    FleetJobs*           jobs    = wxGetApp().fleet_jobs();
    if (service == nullptr || jobs == nullptr)
        return;
    json printers = json::array();
    for (const Fleet::PrinterRecord& record : service->printers())
        printers.push_back(json{{"record", Fleet::to_public_json(record)},
                                {"status", Fleet::to_json(service->status(record.id))},
                                {"camera", camera_key(*service, record.id)},
                                {"queue", jobs->queue_json(record)}});
    const FleetNotifier* notifier = wxGetApp().fleet_notifier();
    post(json{{"type", "state"},
              {"printers", std::move(printers)},
              {"presets", printer_presets()},
              {"host_types", host_types()},
              {"spools", Fleet::spool_choices_json()},
              {"copies", true}, // the page may ask for several
              {"notify", notifier != nullptr && notifier->is_enabled()},
              {"project", FleetJobs::project_json()}});
}

void FleetPanel::open_send(int plate, const std::string& printer_preset)
{
    json message{{"type", "send.open"}, {"plate", plate}, {"preset", printer_preset}};
    if (is_page_ready())
        post(message);
    else
        m_waiting_send = std::make_unique<json>(std::move(message));
}

void FleetPanel::send_found(const Fleet::DiscoveredPrinter& printer)
{
    post(json{{"type", "discover.found"}, {"printer", Fleet::to_json(printer)}});
}

void FleetPanel::save_printer(const json& fields, bool is_new)
{
    const std::optional<Fleet::LinkKind> kind = Fleet::link_kind_from_key(text_field(fields, "kind"));
    if (!kind) {
        send_error("Pick what kind of printer this is.");
        return;
    }
    Fleet::PrinterRecord record;
    record.id             = is_new ? std::string() : text_field(fields, "id");
    record.name           = text_field(fields, "name");
    record.kind           = *kind;
    record.host           = text_field(fields, "host");
    record.serial         = text_field(fields, "serial");
    record.access_code    = text_field(fields, "access_code"); // empty on an update keeps the saved one
    record.host_type      = text_field(fields, "host_type");
    record.printer_preset = text_field(fields, "printer_preset");
    record.process_preset = text_field(fields, "process_preset");

    // Saving replaces the connection, so the camera on the old one has to end first.
    const std::string id         = record.id;
    const bool        had_camera = is_camera_open(id);
    close_camera(id);

    Fleet::FleetService* service = wxGetApp().fleet_service();
    std::string          error;
    const bool           saved = is_new ? !service->add(record, error).empty() :
                                           service->update(record, error, bool_field(fields, "clear_code", false));
    if (saved) {
        send_state();
        if (wxGetApp().mainframe != nullptr)
            wxGetApp().mainframe->on_fleet_changed();
    } else
        send_error(error);
    if (had_camera)
        open_camera(id);
}

void FleetPanel::remove_printer(const std::string& id)
{
    close_camera(id);
    wxGetApp().fleet_jobs()->cancel(id);
    std::string error;
    if (wxGetApp().fleet_service()->remove(id, error)) {
        wxGetApp().fleet_jobs()->forget(id);
        send_state();
        if (wxGetApp().mainframe != nullptr)
            wxGetApp().mainframe->on_fleet_changed();
    }
    else
        send_error(error);
}

void FleetPanel::discover()
{
    if (m_discovering) {
        // The page starts with an empty list every time, and each brand only answers once per search.
        for (const Fleet::DiscoveredPrinter& printer : m_discovered)
            send_found(printer);
        return;
    }
    if (m_discovery.joinable())
        m_discovery.join(); // it has already said it is done
    m_discovered.clear();
    m_discovery_cancelled.store(false);

    m_discovery = std::thread([self = weak_self(), &cancelled = m_discovery_cancelled]() {
        using Search = std::vector<Fleet::DiscoveredPrinter> (*)(const std::atomic<bool>&);
        const Search searches[] = {Fleet::discover_creality, Fleet::discover_flashforge, Fleet::discover_bambu};

        std::mutex  error_mutex;
        std::string error;
        const auto  look = [&](Search search) {
            try {
                for (const Fleet::DiscoveredPrinter& printer : search(cancelled))
                    post_to_ui(self, [printer](FleetView& view) {
                        FleetPanel& panel = static_cast<FleetPanel&>(view);
                        panel.m_discovered.push_back(printer);
                        panel.send_found(printer);
                    });
            } catch (const std::exception& ex) {
                BOOST_LOG_TRIVIAL(error) << "Fleet: looking for printers failed: " << ex.what();
                std::lock_guard<std::mutex> lock(error_mutex);
                error = std::string("Looking for printers failed: ") + ex.what();
            }
        };
        // At the same time, each of them listens to the network for a few seconds.
        std::vector<std::thread> brands;
        for (const Search search : searches) {
            try {
                brands.emplace_back(look, search);
            } catch (const std::exception&) {
                look(search); // no thread to be had, then one after another
            }
        }
        for (std::thread& brand : brands)
            brand.join();

        post_to_ui(self, [error](FleetView& view) {
            FleetPanel& panel = static_cast<FleetPanel&>(view);
            panel.m_discovering = false;
            panel.post(json{{"type", "discover.done"}, {"error", error}});
        });
    });
    m_discovering = true;
}

}} // namespace Slic3r::GUI
