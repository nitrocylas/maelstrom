#pragma once

#include "Picture.hpp"

#include <string>

namespace Slic3r::Fleet {

// Empty when it can't be written. Made smaller first when it is wider than most_width.
std::string to_jpeg(const Picture& picture, int most_width);

} // namespace Slic3r::Fleet
