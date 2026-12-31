#ifndef slic3r_FleetPanel_hpp_
#define slic3r_FleetPanel_hpp_

#include "FleetView.hpp"
#include "Lazy.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace Slic3r { namespace GUI {

// The Fleet tab: every printer in the house on one page, adding and finding them, and sending a plate to them.
// The page is resources/web/fleet.
class FleetPanel : public FleetView, public LazyInstance<FleetPanel>
{
public:
    explicit FleetPanel(wxWindow* parent);
    ~FleetPanel() override;

    void shutdown() override;
    // Opens the send dialog for a plate (1-based), also when the page still has to load. A printer that uses
    // `printer_preset` is ticked already.
    void open_send(int plate, const std::string& printer_preset);

protected:
    void on_page_ready() override;
    void on_page_closed() override;
    void on_page_back() override;
    bool handle(const std::string& type, const nlohmann::json& message) override;
    void on_status_sent(const std::string& id) override;

private:
    void send_state();
    void send_phone();
    void send_found(const Fleet::DiscoveredPrinter& printer);
    void save_printer(const nlohmann::json& fields, bool is_new);
    void remove_printer(const std::string& id);
    void discover();

    std::thread                           m_discovery;
    bool                                  m_discovering = false;
    std::unique_ptr<nlohmann::json>       m_waiting_send; // an open_send() the page wasn't ready for
    std::vector<Fleet::DiscoveredPrinter> m_discovered;   // by the last search
    std::atomic<bool>                     m_discovery_cancelled{false};
};

}} // namespace Slic3r::GUI

#endif // slic3r_FleetPanel_hpp_
