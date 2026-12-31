#include "PrintWatch.hpp"

#include <algorithm>

namespace Slic3r::Fleet {

namespace {

using namespace std::chrono_literals;

// A router that restarts takes three to four minutes.
constexpr auto LOST_CONTACT_AFTER = 6min;
// Some printers only report whole percents. On a two day print one of those takes half an hour.
constexpr auto NO_PROGRESS_AFTER = 45min;
// Filament changes and a fan that switches on make it dip for a moment.
constexpr auto   COLD_AFTER       = 3min;
// By then he has either seen the first notice or not.
constexpr auto   REMIND_EVERY     = 1h;
constexpr double NOZZLE_MAY_DROP  = 25; // degrees
constexpr double BED_MAY_DROP     = 15;
constexpr double REACHED          = 5;

bool is_on(const PrinterStatus& status)
{
    return status.state == PrinterState::Preparing || status.state == PrinterState::Printing || status.state == PrinterState::Paused;
}

} // namespace

PrintWatch::Print PrintWatch::start(const PrinterStatus& status, Clock::time_point now)
{
    Print print;
    print.job_name = status.job_name;
    print.progress = status.progress;
    print.layer    = status.layer;
    print.moved_on = print.heard = now;
    return print;
}

bool PrintWatch::went_cold(Heater& heater, const Temperature& temperature, double allowed_drop, Clock::time_point now)
{
    if (temperature.target != heater.target) {
        // Turned down it is still hot enough, turned up it has to get there first.
        heater.was_hot = heater.was_hot && temperature.target < heater.target;
        heater.target  = temperature.target;
    }
    if (heater.target <= 0)
        heater.was_hot = false;
    else if (temperature.current >= heater.target - REACHED)
        heater.was_hot = true;

    const bool is_cold = heater.was_hot && temperature.current < heater.target - allowed_drop;
    if (is_cold && !heater.is_cold)
        heater.cold_since = now;
    heater.is_cold = is_cold;
    return is_cold && now - heater.cold_since >= COLD_AFTER;
}

bool PrintWatch::check_heaters(Print& print, const PrinterStatus& status, Clock::time_point now)
{
    bool cold = went_cold(print.heaters[BED], status.bed, BED_MAY_DROP, now);
    for (int nozzle = 0; nozzle < int(status.nozzles.size()); ++nozzle)
        cold = went_cold(print.heaters[nozzle], status.nozzles[nozzle], NOZZLE_MAY_DROP, now) || cold;
    return cold;
}

PrintTrouble PrintWatch::next(const std::string& printer, const PrinterStatus& status, Clock::time_point now)
{
    const auto known = m_prints.find(printer);
    if (status.state == PrinterState::Offline || status.state == PrinterState::NeedsAuth) {
        if (known == m_prints.end())
            return PrintTrouble::None;
        Print& print = known->second;
        if (print.told_lost_contact || now - print.heard < LOST_CONTACT_AFTER)
            return PrintTrouble::None;
        print.told_lost_contact = true;
        return PrintTrouble::LostContact;
    }
    if (status.state == PrinterState::Busy) { // between two states, which says nothing about the print
        if (known != m_prints.end())
            known->second.heard = now;
        return PrintTrouble::None;
    }
    if (!is_on(status)) {
        if (known != m_prints.end())
            m_prints.erase(known);
        return PrintTrouble::None;
    }
    // A progress that goes back is the same file started again.
    if (known == m_prints.end() || known->second.job_name != status.job_name || status.progress + 0.02 < known->second.progress) {
        Print& begun = m_prints[printer] = start(status, now);
        // It can be hot already, when the app is opened in the middle of a print.
        if (status.state == PrinterState::Printing)
            check_heaters(begun, status, now);
        return PrintTrouble::None;
    }

    Print& print = known->second;
    // While nobody could see the printer it may have moved on or not. Count from here.
    const bool was_away = now - print.heard >= LOST_CONTACT_AFTER;
    print.heard         = now;
    if (status.state != PrinterState::Printing || was_away || status.progress > print.progress || status.layer != print.layer) {
        print.progress = std::max(print.progress, status.progress);
        print.layer    = status.layer;
        print.moved_on = now;
    }
    if (status.state != PrinterState::Printing) {
        print.heaters.clear(); // a paused printer is allowed to cool down
        // Also without an error: a K2 can pause by itself and give no reason, not even in its own log.
        if (status.state != PrinterState::Paused) {
            print.stopped.reset();
            return PrintTrouble::None;
        }
        if (!print.stopped)
            print.stopped = now;
        if (now - *print.stopped < REMIND_EVERY)
            return PrintTrouble::None;
        print.stopped = now;
        return PrintTrouble::StillStopped;
    }
    print.stopped.reset();

    if (check_heaters(print, status, now) && !print.told_heat) {
        print.told_heat = true;
        return PrintTrouble::HeatLost;
    }
    if (!print.told_no_progress && now - print.moved_on >= NO_PROGRESS_AFTER) {
        print.told_no_progress = true;
        return PrintTrouble::NoProgress;
    }
    return PrintTrouble::None;
}

} // namespace Slic3r::Fleet
