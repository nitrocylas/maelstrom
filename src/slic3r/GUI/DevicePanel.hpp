#ifndef slic3r_DevicePanel_hpp_
#define slic3r_DevicePanel_hpp_

#include "FleetView.hpp"
#include "Lazy.hpp"

#include <string>

namespace Slic3r { namespace GUI {

// The Device tab: one printer with what is on its bed or its camera, and everything that can be changed while it
// prints. The page is resources/web/device. Starting a print and adding printers stay in Fleet.
class DevicePanel : public FleetView, public LazyInstance<DevicePanel>
{
public:
    explicit DevicePanel(wxWindow* parent);

    // Also when the page still has to load.
    void show_printer(const std::string& id);
    // True while he is looking at this one.
    bool is_showing(const std::string& id) const { return is_on_screen() && m_chosen == id; }

protected:
    void on_page_ready() override;
    void on_page_back() override;
    bool handle(const std::string& type, const nlohmann::json& message) override;
    void add_to_status(nlohmann::json& message, const std::string& id) override;

private:
    void send_state();

    std::string m_chosen; // by the page, which remembers it
    std::string m_wanted; // by show_printer(), until the page is there
};

}} // namespace Slic3r::GUI

#endif // slic3r_DevicePanel_hpp_
