#pragma once

#include <cstdint>
#include <vector>

namespace Slic3r::Fleet {

// Plain RGB, three bytes a pixel, rows from the top.
struct Picture
{
    int                  width = 0, height = 0;
    std::vector<uint8_t> rgb;

    bool empty() const { return rgb.empty(); }
};

} // namespace Slic3r::Fleet
