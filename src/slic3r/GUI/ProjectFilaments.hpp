#ifndef slic3r_ProjectFilaments_hpp_
#define slic3r_ProjectFilaments_hpp_

#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r {

class Model;

namespace GUI {

// The highest filament number (from 1) any part, painted face, support or height range of the project uses.
// 0 for a project without parts.
size_t highest_filament_used(const Model& model);

// Every printer remembers its own filament list. Taking that over as it is turned a yellow dragon black after a look
// at another printer, so the filaments the project uses (the first `needed`) keep the colours from before the switch.
// The rest of the list is the printer's.
std::vector<std::string> colours_after_switch(std::vector<std::string> remembered, const std::vector<std::string>& before, size_t needed);

}} // namespace Slic3r::GUI

#endif // slic3r_ProjectFilaments_hpp_
