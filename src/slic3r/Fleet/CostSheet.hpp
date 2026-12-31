#pragma once

#include <map>
#include <string>

namespace Slic3r::Fleet {

// What printing costs him apart from the filament of a job. The page does the sums, this only keeps the numbers.
struct CostSheet
{
    // Somewhere to start. He puts in his own.
    double filament_per_kg = 20; // for filament that isn't in his list or has no price there
    double watts           = 150;
    double power_per_kwh   = 0.17;
    double packing         = 0;
    double fee_percent     = 0;
    std::map<std::string, double> prices; // what he sells a project for, by its file

    // False when there is no number of that name, or the value makes no sense.
    bool set(const std::string& key, double value);

    bool load(const std::string& path, std::string& error); // a missing file is fine
    bool save(const std::string& path, std::string& error) const;
};

} // namespace Slic3r::Fleet
