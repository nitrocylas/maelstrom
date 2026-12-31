#pragma once

#include <cstddef>
#include <iosfwd>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

// Where in a G-code file each layer starts. The printers are bad at counting layers: the Creator divides the height
// by that of the first layer, the K2 counts the lift between two parts as layers. How far they are in the file is right.
class LayerMap
{
public:
    static LayerMap read_gcode(std::istream& gcode);
    static LayerMap read_gcode(const std::string& path); // empty when it can't be read

    static LayerMap load(const std::string& path);
    bool            save(const std::string& path) const;

    bool empty() const { return m_starts.empty(); }
    int  count() const { return int(m_starts.size()); }

    // The layer being printed, 0 before the first. `progress` is the part of the file that is done, exact to `step`.
    // Within that the printer's own count decides.
    int  layer_at(double progress, double step, int reported) const;

private:
    int  started(double progress) const;

    std::vector<double> m_starts; // 0..1 of the file, in order
};

} // namespace Slic3r::Fleet
