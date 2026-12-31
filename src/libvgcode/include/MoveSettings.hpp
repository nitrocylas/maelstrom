///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#ifndef VGCODE_MOVESETTINGS_HPP
#define VGCODE_MOVESETTINGS_HPP

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace libvgcode {

//
// What stays the same over thousands of moves. A big print has over ten million vertices and
// these five in each of them cost 200 MB, so a vertex only holds the number of its set.
//
struct MoveSettings
{
    float fan_speed{ 0.0f };         // percentage
    float temperature{ 0.0f };       // Celsius degrees
    float pressure_advance{ 0.0f };
    float acceleration{ 0.0f };      // mm/s^2
    float jerk{ 0.0f };              // mm/s

    bool operator == (const MoveSettings& other) const {
        return fan_speed == other.fan_speed && temperature == other.temperature && pressure_advance == other.pressure_advance &&
            acceleration == other.acceleration && jerk == other.jerk;
    }
};

class MoveSettingsList
{
public:
    //
    // The number of the given set, a new one if it wasn't seen before.
    //
    uint32_t add(const MoveSettings& settings);
    //
    // Number 0 always exists and has everything at zero, for vertices that were given no settings.
    //
    const MoveSettings& operator [] (uint32_t id) const { return id < m_sets.size() ? m_sets[id] : m_sets.front(); }
    size_t size() const { return m_sets.size(); }

private:
    struct Hash { size_t operator () (const MoveSettings& settings) const; };

    std::vector<MoveSettings> m_sets{ MoveSettings() };
    std::unordered_map<MoveSettings, uint32_t, Hash> m_ids{ { MoveSettings(), 0 } };
    // Moves mostly repeat the one before, which saves the lookup.
    uint32_t m_last{ 0 };
};

} // namespace libvgcode

#endif // VGCODE_MOVESETTINGS_HPP
