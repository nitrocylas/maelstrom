///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#include "../include/MoveSettings.hpp"

#include <functional>

namespace libvgcode {

uint32_t MoveSettingsList::add(const MoveSettings& settings)
{
    if (m_sets[m_last] == settings)
        return m_last;
    const auto [it, added] = m_ids.try_emplace(settings, static_cast<uint32_t>(m_sets.size()));
    if (added)
        m_sets.emplace_back(settings);
    return m_last = it->second;
}

size_t MoveSettingsList::Hash::operator () (const MoveSettings& settings) const
{
    size_t hash = 0;
    for (float value : { settings.fan_speed, settings.temperature, settings.pressure_advance, settings.acceleration, settings.jerk })
        hash = hash * 31 + std::hash<float>()(value);
    return hash;
}

} // namespace libvgcode
