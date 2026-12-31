#ifndef slic3r_GUI_LayerFix_hpp_
#define slic3r_GUI_LayerFix_hpp_

#include "PlatePictureStore.hpp"
#include "slic3r/Fleet/FleetService.hpp"

namespace Slic3r { namespace GUI {

// Next to the pictures of the print, see Fleet::LayerMap.
constexpr const char* LAYERS_FILE = "layers.json";

// Puts the right layer into what a printer reports, for prints that were sent from here.
Fleet::FleetService::Corrector layer_fix(PlatePictureStore pictures);

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_LayerFix_hpp_
