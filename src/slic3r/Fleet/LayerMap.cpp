#include "LayerMap.hpp"

#include <algorithm>
#include <cstdint>
#include <istream>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r::Fleet {

namespace {

// Both spellings the slicer writes, the second one for the profiles that go by Bambu's.
constexpr const char* LAYER_STARTS[] = {";LAYER_CHANGE", "; CHANGE_LAYER"};
constexpr const char* STARTS_KEY     = "starts";

} // namespace

LayerMap LayerMap::read_gcode(std::istream& gcode)
{
    std::vector<std::uint64_t> starts;
    std::uint64_t              at = 0;
    std::string                line;
    while (std::getline(gcode, line)) {
        if (!line.empty() && line.front() == ';' &&
            std::any_of(std::begin(LAYER_STARTS), std::end(LAYER_STARTS), [&line](const char* start) { return boost::starts_with(line, start); }))
            starts.push_back(at);
        at += line.size() + 1; // binary, so a \r is still part of the line
    }
    LayerMap map;
    for (const std::uint64_t start : starts)
        map.m_starts.push_back(double(start) / double(at));
    return map;
}

LayerMap LayerMap::read_gcode(const std::string& path)
{
    boost::nowide::ifstream file(path.c_str(), std::ios::binary);
    return file ? read_gcode(file) : LayerMap();
}

LayerMap LayerMap::load(const std::string& path)
{
    LayerMap                map;
    boost::nowide::ifstream file(path.c_str(), std::ios::binary);
    if (!file)
        return map; // an older print, or one from somewhere else
    try {
        map.m_starts = nlohmann::json::parse(file).at(STARTS_KEY).get<std::vector<double>>();
        if (!std::is_sorted(map.m_starts.begin(), map.m_starts.end()))
            map.m_starts.clear();
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: the layers of a print couldn't be read: " << ex.what();
        map.m_starts.clear();
    }
    return map;
}

bool LayerMap::save(const std::string& path) const
{
    boost::nowide::ofstream file(path.c_str(), std::ios::binary | std::ios::trunc);
    file << nlohmann::json{{STARTS_KEY, m_starts}}.dump();
    file.close();
    return file.good();
}

int LayerMap::started(double progress) const { return int(std::upper_bound(m_starts.begin(), m_starts.end(), progress) - m_starts.begin()); }

int LayerMap::layer_at(double progress, double step, int reported) const
{
    return std::clamp(reported, started(progress - step / 2), started(progress + step / 2));
}

} // namespace Slic3r::Fleet
