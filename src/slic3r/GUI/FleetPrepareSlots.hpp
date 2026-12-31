#ifndef slic3r_FleetPrepareSlots_hpp_
#define slic3r_FleetPrepareSlots_hpp_

#include <memory>
#include <string>

namespace Slic3r {
namespace Fleet { class FleetService; }
namespace GUI {

// Shows in Prepare what the picked printer has loaded when Orca has no way to ask it (the Creator 5 Pro),
// from what Maelstrom's Fleet link reads anyway. A multicolour project takes the loaded shades the first
// time the printer is picked and whenever a spool changes. Owned by the app next to the service. UI thread only.
class FleetPrepareSlots
{
public:
    explicit FleetPrepareSlots(Fleet::FleetService& service);
    ~FleetPrepareSlots();

    FleetPrepareSlots(const FleetPrepareSlots&)            = delete;
    FleetPrepareSlots& operator=(const FleetPrepareSlots&) = delete;

    // Prepare's printer changed: show its slots and take its colours again.
    void printer_changed();

private:
    void refresh(bool take);

    Fleet::FleetService&                m_service;
    std::shared_ptr<FleetPrepareSlots*> m_self;
    std::string                         m_shown;      // Fleet id whose slots Prepare shows, empty for none
    std::string                         m_taken_from; // id and loadout the colours were last taken from
};

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_FleetPrepareSlots_hpp_
