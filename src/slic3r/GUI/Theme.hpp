#ifndef slic3r_GUI_Theme_hpp_
#define slic3r_GUI_Theme_hpp_

#include "libslic3r/Theme.hpp"

#include <wx/colour.h>

// The wxWidgets end of libslic3r/Theme.hpp, for widgets that paint with a color directly instead of going
// through StateColor.
namespace Slic3r::Theme {

inline wxColour to_wx(Rgb rgb) { return wxColour((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF); }

// Takes OrcaSlicer's color, e.g. 0x009688 for the accent.
inline wxColour colour(Rgb token) { return to_wx(from_token(token)); }
inline wxColour dark_colour(Rgb storm) { return to_wx(neutral(storm)); }

} // namespace Slic3r::Theme

#endif // slic3r_GUI_Theme_hpp_
