#include "ColorMemory.hpp"

#include "FleetTypes.hpp"

#include <algorithm>

#include <boost/filesystem/operations.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r::Fleet {

namespace {
constexpr std::size_t MAX_CHOICES = 6; // per project colour, more is only old spools
}

void ColorMemory::agree(const std::string& filament_color, const std::string& slot_color)
{
    const std::string wanted = normalize_color(filament_color), loaded = normalize_color(slot_color);
    if (wanted.empty() || loaded.empty())
        return;
    std::vector<std::string>& choices = m_choices[wanted];
    choices.erase(std::remove(choices.begin(), choices.end(), loaded), choices.end());
    choices.insert(choices.begin(), loaded);
    if (choices.size() > MAX_CHOICES)
        choices.pop_back();
}

int ColorMemory::rank(const std::string& filament_color, const std::string& slot_color) const
{
    const auto known = m_choices.find(normalize_color(filament_color));
    if (known == m_choices.end())
        return -1;
    const auto found = std::find(known->second.begin(), known->second.end(), normalize_color(slot_color));
    return found == known->second.end() ? -1 : int(found - known->second.begin());
}

bool ColorMemory::load(const std::string& path, std::string& error)
{
    m_choices.clear();
    boost::system::error_code ignored;
    if (!boost::filesystem::exists(path, ignored))
        return true;
    try {
        boost::nowide::ifstream file(path.c_str(), std::ios::binary);
        m_choices = nlohmann::json::parse(file).get<std::map<std::string, std::vector<std::string>>>();
        return true;
    } catch (const std::exception& ex) {
        m_choices.clear();
        error = ex.what();
        return false;
    }
}

bool ColorMemory::save(const std::string& path, std::string& error) const
{
    boost::nowide::ofstream file(path.c_str(), std::ios::binary | std::ios::trunc);
    file << nlohmann::json(m_choices).dump(2);
    file.close();
    if (file)
        return true;
    error = "can't write " + path;
    return false;
}

} // namespace Slic3r::Fleet
