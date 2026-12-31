#include "FleetAlerts.hpp"

namespace Slic3r { namespace GUI {

using Fleet::PrinterState;
using Fleet::PrinterStatus;

namespace {

// Some printers drop the number a moment after Retry was pressed.
constexpr auto   UNCLEARED_AFTER  = std::chrono::seconds(90);
constexpr double STARTED_OVER     = 0.02; // a progress that goes back is the same file started again

bool has_print(PrinterState state)
{
    return state == PrinterState::Preparing || state == PrinterState::Printing || state == PrinterState::Paused;
}

// Busy is also what a K2 says while it is pausing or stopping.
bool says_nothing(PrinterState state)
{
    return state == PrinterState::Offline || state == PrinterState::NeedsAuth || state == PrinterState::Busy;
}

} // namespace

bool is_same_print(const PrinterStatus& before, const PrinterStatus& now)
{
    return has_print(before.state) && has_print(now.state) && now.progress + STARTED_OVER >= before.progress &&
           (before.job_name == now.job_name || before.job_name.empty() || now.job_name.empty());
}

namespace {

// The same number for another slot is another jam. A slot the printer leaves out for a moment isn't.
bool is_new_error(const PrinterStatus& before, const PrinterStatus& now)
{
    if (now.error_code.empty())
        return false;
    return now.error_code != before.error_code ||
           (!now.error_slot.empty() && !before.error_slot.empty() && now.error_slot != before.error_slot);
}

} // namespace

FleetAlert alert_for(Fleet::PrintTrouble trouble)
{
    switch (trouble) {
    case Fleet::PrintTrouble::None: break;
    case Fleet::PrintTrouble::LostContact: return FleetAlert::LostContact;
    case Fleet::PrintTrouble::NoProgress: return FleetAlert::NoProgress;
    case Fleet::PrintTrouble::HeatLost: return FleetAlert::HeatLost;
    case Fleet::PrintTrouble::StillStopped: return FleetAlert::StillStopped;
    }
    return FleetAlert::None;
}

FleetAlert alert_between(const PrinterStatus& before, const PrinterStatus& now)
{
    const bool was_printing = has_print(before.state);
    if (was_printing && now.state == PrinterState::Finished)
        return now.last_print_failed ? FleetAlert::Failed : FleetAlert::Finished;
    if (was_printing && now.state == PrinterState::Error)
        return FleetAlert::Failed;
    // Also without having seen the print: one that fails right away can fit between two polls. After
    // an error it is the same failure again, with the message cleared.
    if (now.last_print_failed && !before.last_print_failed && before.state != PrinterState::Error)
        return FleetAlert::Failed;
    if (now.state == PrinterState::Paused && before.state != PrinterState::Paused)
        return FleetAlert::Paused;
    if (was_printing && has_print(now.state) && is_new_error(before, now))
        return FleetAlert::NeedsAttention;
    return FleetAlert::None;
}

FleetAlert FleetAlertTracker::check_uncleared(Known& known, const PrinterStatus& status, Clock::time_point now)
{
    if (!status.may_miss_jams) {
        known.uncleared_since.reset();
        return FleetAlert::None;
    }
    if (!known.uncleared_since)
        known.uncleared_since = now;
    if (known.told_uncleared || known.told_as_new || now - *known.uncleared_since < UNCLEARED_AFTER)
        return FleetAlert::None;
    known.told_uncleared = true;
    return FleetAlert::UnclearedError;
}

FleetAlert FleetAlertTracker::next(const std::string& printer, const PrinterStatus& status, Clock::time_point now)
{
    if (says_nothing(status.state))
        return FleetAlert::None;
    const auto found = m_last.find(printer);
    if (found == m_last.end()) {
        Known& first            = m_last[printer];
        first.status            = status;
        first.paused_with_error = status.state == PrinterState::Paused && !status.error_code.empty();
        check_uncleared(first, status, now);
        // Restarting the app once hid an empty spool for an hour: the pause was told just before and not again.
        return status.state == PrinterState::Paused ? FleetAlert::StillStopped : FleetAlert::None;
    }
    Known&              known  = found->second;
    const PrinterStatus before = known.status;
    const FleetAlert    alert  = alert_between(before, status);
    known.status               = status;

    if (!is_same_print(before, status) || is_new_error(before, status)) {
        known.told_uncleared = known.told_as_new = false;
        known.paused_with_error                  = false;
        known.uncleared_since.reset();
    } else if (status.error_code.empty()) {
        // A warning that comes and goes during one print is told once. One that stopped the print and was cleared is
        // over, so the same jam later is told again.
        if (known.paused_with_error && status.state != PrinterState::Paused)
            known.paused_with_error = false;
        else {
            known.status.error_code = before.error_code;
            known.status.error_slot = before.error_slot;
        }
    } else if (status.error_slot.empty())
        known.status.error_slot = before.error_slot;

    if (status.state == PrinterState::Paused) {
        known.told_as_new       = false;
        known.paused_with_error = known.paused_with_error || !status.error_code.empty();
    } else if (alert == FleetAlert::NeedsAttention)
        known.told_as_new = true; // that notice says it too

    const FleetAlert uncleared = check_uncleared(known, status, now);
    return alert == FleetAlert::None ? uncleared : alert;
}

bool is_told_anyway(FleetAlert alert)
{
    return alert == FleetAlert::HeatLost || alert == FleetAlert::NoProgress || alert == FleetAlert::LostContact ||
           alert == FleetAlert::UnclearedError;
}

FleetAlertText describe_alert(FleetAlert alert, const std::string& printer_name, const PrinterStatus& status)
{
    // For these the printer itself has nothing to say.
    const auto own_words = [&printer_name](const char* title, const std::string& body) { return FleetAlertText{printer_name + title, body}; };
    const std::string job = status.job_name.empty() ? "The print" : status.job_name;

    FleetAlertText text;
    switch (alert) {
    case FleetAlert::None: return text;
    case FleetAlert::Finished:
        text.title = printer_name + " finished";
        text.body  = job + " is done.";
        return text;
    case FleetAlert::Failed:
        text.title = printer_name + " stopped";
        text.body  = job + " didn't finish.";
        break;
    case FleetAlert::Paused:
        text.title = printer_name + " paused";
        text.body  = job + " is waiting.";
        break;
    case FleetAlert::NeedsAttention:
        // The reason for a pause can come after the pause itself.
        text.title = printer_name + (status.state == PrinterState::Paused ? " paused" : " needs a look");
        text.body  = job + (status.state == PrinterState::Paused ? " is waiting." : " is still going.");
        break;
    case FleetAlert::UnclearedError:
        text.title = printer_name + " has an old error";
        text.body  = job + " is still going.";
        break;
    case FleetAlert::StillStopped:
        text.title = printer_name + " is still paused";
        text.body  = job + " can't go on without you.";
        break;
    case FleetAlert::LostContact:
        return own_words(" can't be reached", "It was in the middle of a print. Check its power and the Wi-Fi.");
    case FleetAlert::NoProgress: return own_words(" isn't getting on", job + " hasn't moved for 45 minutes.");
    case FleetAlert::HeatLost: return own_words(" went cold", "The nozzle or the bed is far below its temperature while it prints " + job + ".");
    case FleetAlert::MaybeSpaghetti: return own_words(" may be failing", job + " looks like loose strands on the camera. Have a look.");
    case FleetAlert::Spaghetti: return own_words(" is failing", job + " looks like spaghetti on the camera.");
    }
    if (!status.message.empty())
        text.body += " " + status.message;
    // A printer that prints on with a warning has another message, or none.
    if (!status.error_text.empty() && status.message.find(status.error_text) == std::string::npos)
        text.body += " " + status.error_text;
    else if (status.message.empty() && !status.error_code.empty())
        text.body += " The printer shows " + status.error_code + ".";
    return text;
}

}} // namespace Slic3r::GUI
