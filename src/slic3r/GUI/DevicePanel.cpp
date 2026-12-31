#include "DevicePanel.hpp"

#include "BedPictures.hpp"
#include "FleetJobs.hpp"
#include "slic3r/Fleet/SpoolEdit.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "PageFields.hpp"

#include <utility>

namespace Slic3r { namespace GUI {

using nlohmann::json;

DevicePanel::DevicePanel(wxWindow* parent) : FleetView(parent, "web/device/index.html", Fleet::FleetService::Listener::Device) {}

void DevicePanel::show_printer(const std::string& id)
{
    if (is_page_ready())
        post(json{{"type", "select"}, {"id", id}});
    else
        m_wanted = id;
}

void DevicePanel::on_page_ready()
{
    send_state();
    if (!m_wanted.empty())
        post(json{{"type", "select"}, {"id", std::exchange(m_wanted, {})}});
}

// He may have added a printer in Fleet in the meantime.
void DevicePanel::on_page_back() { send_state(); }

bool DevicePanel::handle(const std::string& type, const json& message)
{
    if (type == "chosen")
        m_chosen = text_field(message, "id");
    else if (type == "fleet.open")
        wxGetApp().mainframe->request_select_tab(TAB_ID_FLEET);
    else
        return false;
    return true;
}

void DevicePanel::send_state()
{
    json printers = json::array();
    for (const Fleet::PrinterRecord& record : wxGetApp().fleet_service()->printers()) {
        json printer{{"record", Fleet::to_public_json(record)}};
        add_to_status(printer, record.id);
        printers.push_back(std::move(printer));
    }
    post(json{{"type", "state"}, {"printers", std::move(printers)}, {"spools", Fleet::spool_choices_json()}});
    // The rest of it, status and camera, is the same as when the printers report by themselves.
    for (const Fleet::PrinterRecord& record : wxGetApp().fleet_service()->printers())
        send_status(record.id);
}

void DevicePanel::add_to_status(json& message, const std::string& id)
{
    const Fleet::FleetService* service = wxGetApp().fleet_service();
    const FleetJobs*           jobs    = wxGetApp().fleet_jobs();
    for (const Fleet::PrinterRecord& record : service->printers()) {
        if (record.id != id)
            continue;
        message["queue"]   = jobs->queue_json(record);
        message["picture"] = printer_picture_json(jobs->pictures(), record, service->status(id), PictureSize::Big);
        message["bed"]     = printer_bed_json(record);
        return;
    }
}

}} // namespace Slic3r::GUI
