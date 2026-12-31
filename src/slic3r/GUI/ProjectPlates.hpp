#ifndef slic3r_GUI_ProjectPlates_hpp_
#define slic3r_GUI_ProjectPlates_hpp_

#include <nlohmann/json_fwd.hpp>

namespace Slic3r {

class PresetBundle;

namespace GUI {

class Plater;

// What one plate (counted from 0) of the open project takes, for the Project and Workshop pages: time, weight and
// filaments. Weights are 0 until it is sliced. UI thread only.
nlohmann::json plate_json(Plater& plater, const PresetBundle& bundle, int index);

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_ProjectPlates_hpp_
