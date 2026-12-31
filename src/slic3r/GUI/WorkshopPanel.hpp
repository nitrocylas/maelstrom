#ifndef slic3r_WorkshopPanel_hpp_
#define slic3r_WorkshopPanel_hpp_

#include "FleetView.hpp"
#include "Lazy.hpp"
#include "slic3r/Fleet/CostSheet.hpp"
#include "slic3r/Fleet/FilamentCatalogue.hpp"

#include <string>

namespace Slic3r { namespace GUI {

// The Workshop tab: his spools and where they are, what went well and what didn't, what a print costs, and all
// nozzles of the chosen printer next to each other. The page is resources/web/workshop. Nothing here starts a print.
class WorkshopPanel : public FleetView, public LazyInstance<WorkshopPanel>
{
public:
    explicit WorkshopPanel(wxWindow* parent);
    ~WorkshopPanel() override;

    void shutdown() override;

protected:
    void on_page_ready() override;
    void on_page_closed() override;
    void on_page_back() override;
    bool handle(const std::string& type, const nlohmann::json& message) override;

private:
    // Sends what changed since the last time. The project, the prints and the presets all change without telling this tab.
    void           refresh();
    nlohmann::json state_json() const;
    nlohmann::json project_json() const;
    // The spools nearest to a colour, and what to buy when none of them is near.
    nlohmann::json advice_json(const std::string& color, const std::string& material) const;

    void save_spool(const nlohmann::json& fields);
    void send_run(const std::string& id);
    void change_nozzles(const std::string& type, const nlohmann::json& message);
    void set_cost(const nlohmann::json& message);

    wxTimer                  m_refresh_timer;
    std::string              m_last_state;
    std::string              m_costs_path;
    Fleet::CostSheet         m_costs;
    Fleet::FilamentCatalogue m_catalogue;
};

}} // namespace Slic3r::GUI

#endif // slic3r_WorkshopPanel_hpp_
