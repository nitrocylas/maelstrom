#ifndef slic3r_FleetAlerts_hpp_
#define slic3r_FleetAlerts_hpp_

#include "slic3r/Fleet/FleetTypes.hpp"
#include "slic3r/Fleet/PrintWatch.hpp"

#include <chrono>
#include <map>
#include <optional>
#include <string>

namespace Slic3r { namespace GUI {

// Decides when a printer has news worth a notification. The showing is FleetNotifier's job, this
// part has no window and can be tested.
enum class FleetAlert { None, Finished, Failed, Paused, NeedsAttention, UnclearedError, LostContact, NoProgress, HeatLost, StillStopped, MaybeSpaghetti, Spaghetti };

FleetAlert alert_for(Fleet::PrintTrouble trouble);

// What there is to tell about a printer that went from `before` to `now`.
FleetAlert alert_between(const Fleet::PrinterStatus& before, const Fleet::PrinterStatus& now);

// False when the printer has started another one since `before`, also when it is the same file again.
bool is_same_print(const Fleet::PrinterStatus& before, const Fleet::PrinterStatus& now);

// Remembers the last thing each printer clearly said. A printer that drops off the network for a
// moment, or is between two states, hasn't said anything.
class FleetAlertTracker
{
public:
    using Clock = std::chrono::steady_clock;

    // The first status of a printer is only news when it waits for him. It may have finished hours before the app was opened.
    FleetAlert next(const std::string& printer, const Fleet::PrinterStatus& status, Clock::time_point now = Clock::now());

private:
    struct Known
    {
        Fleet::PrinterStatus             status; // with the last error, also after the printer dropped it for a moment
        bool                             paused_with_error = false;
        bool                             told_as_new       = false; // and it never paused since
        bool                             told_uncleared    = false;
        std::optional<Clock::time_point> uncleared_since;
    };

    static FleetAlert check_uncleared(Known& known, const Fleet::PrinterStatus& status, Clock::time_point now);

    std::map<std::string, Known> m_last;
};

struct FleetAlertText
{
    std::string title;
    std::string body;
};

// The Fleet page doesn't show these, and each is told only once. So also while he has the page open.
bool is_told_anyway(FleetAlert alert);

FleetAlertText describe_alert(FleetAlert alert, const std::string& printer_name, const Fleet::PrinterStatus& status);

}} // namespace Slic3r::GUI

#endif // slic3r_FleetAlerts_hpp_
