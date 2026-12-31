#include "CostSheet.hpp"

#include "libslic3r/Utils.hpp"

#include <cmath>
#include <ios>
#include <system_error>

#include <boost/filesystem/operations.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r::Fleet {

using nlohmann::json;

namespace {
constexpr double MOST = 1000000;

bool makes_sense(double value) { return std::isfinite(value) && value >= 0 && value <= MOST; }

const std::map<std::string, double CostSheet::*> NUMBERS = {{"filament_per_kg", &CostSheet::filament_per_kg},
                                                            {"watts", &CostSheet::watts},
                                                            {"power_per_kwh", &CostSheet::power_per_kwh},
                                                            {"packing", &CostSheet::packing},
                                                            {"fee_percent", &CostSheet::fee_percent}};
} // namespace

bool CostSheet::set(const std::string& key, double value)
{
    const auto number = NUMBERS.find(key);
    if (number == NUMBERS.end() || !makes_sense(value) || (key == "fee_percent" && value > 100))
        return false;
    this->*number->second = value;
    return true;
}

bool CostSheet::load(const std::string& path, std::string& error)
{
    boost::system::error_code ignored;
    if (!boost::filesystem::exists(path, ignored))
        return true;
    try {
        boost::nowide::ifstream file(path.c_str(), std::ios::binary);
        const json              root = json::parse(file);
        for (const auto& [key, member] : NUMBERS)
            set(key, root.value(key, this->*member));
        for (const auto& [project, price] : root.value("prices", std::map<std::string, double>()))
            if (makes_sense(price))
                prices[project] = price;
        return true;
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
}

bool CostSheet::save(const std::string& path, std::string& error) const
{
    json root{{"prices", prices}};
    for (const auto& [key, member] : NUMBERS)
        root[key] = this->*member;
    const std::error_code failed = write_file_atomically(path, root.dump(1, ' ', false, json::error_handler_t::replace), true);
    if (failed)
        error = "can't write " + path + ": " + failed.message();
    return !failed;
}

} // namespace Slic3r::Fleet
