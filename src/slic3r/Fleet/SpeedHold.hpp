#pragma once

#include "FleetTypes.hpp"

#include <optional>
#include <string>

namespace Slic3r::Fleet {

// Keeps the speed he picked during a print. Files sliced elsewhere, and ours from before December 2026, carry a
// "M220 S100" in every colour change, which puts it back to 100 % each time.
// Anything but 100 % that turns up is him at the printer's own screen, so that wins.
class SpeedHold
{
public:
    void                  choose(const std::string& job, double percent); // once the printer has taken it
    // The speed to send again, nothing when all is well. Counts as an attempt until the printer shows the speed.
    std::optional<double> put_back(const PrinterStatus& status);
    bool                  is_holding() const { return m_percent.has_value(); }

private:
    std::string           m_job;
    std::optional<double> m_percent;
    int                   m_resets   = 0; // seen in a row without it working
};

} // namespace Slic3r::Fleet
