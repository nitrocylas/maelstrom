#pragma once

// What can be told about a print that goes wrong without looking at it. The printers report their own errors,
// this is for the times they don't: a K2 whose nozzle is stuck keeps saying "printing" for hours.

#include "FleetTypes.hpp"

#include <chrono>
#include <map>
#include <optional>
#include <string>

namespace Slic3r::Fleet {

enum class PrintTrouble {
    None,
    LostContact, // gone from the network in the middle of a print
    NoProgress,  // says it prints, but nothing moves on
    HeatLost,    // the nozzle or the bed went cold
    StillStopped // paused for an hour, and nobody came
};

class PrintWatch
{
public:
    using Clock = std::chrono::steady_clock;

    // Each trouble comes out once per print, only StillStopped comes again every hour. A K2 once stood there from half
    // past four in the morning until the afternoon, because the one notice about it was gone.
    PrintTrouble next(const std::string& printer, const PrinterStatus& status, Clock::time_point now);

private:
    struct Heater
    {
        double            target      = 0;
        bool              was_hot     = false; // at this target. Warming up isn't trouble
        bool              is_cold     = false;
        Clock::time_point cold_since;
    };

    struct Print
    {
        std::string                job_name;
        double                     progress = 0;
        int                        layer    = 0;
        Clock::time_point          moved_on;
        Clock::time_point          heard;
        std::optional<Clock::time_point> stopped; // since when, or since the last reminder
        std::map<int, Heater>      heaters; // by nozzle, the bed is BED
        bool told_lost_contact = false, told_no_progress = false, told_heat = false;
    };

    static constexpr int BED = -1;

    static Print start(const PrinterStatus& status, Clock::time_point now);
    static bool  went_cold(Heater& heater, const Temperature& temperature, double allowed_drop, Clock::time_point now);
    static bool  check_heaters(Print& print, const PrinterStatus& status, Clock::time_point now); // true = one is cold

    std::map<std::string, Print> m_prints; // only printers with a print
};

} // namespace Slic3r::Fleet
