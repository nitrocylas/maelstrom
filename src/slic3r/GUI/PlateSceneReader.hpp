#ifndef slic3r_GUI_PlateSceneReader_hpp_
#define slic3r_GUI_PlateSceneReader_hpp_

#include "PlatePicture.hpp"

#include <optional>
#include <string>

namespace Slic3r { namespace GUI {

class Plater;

// Copies what will be printed on a plate (counted from 0) out of the open project, in its filament colours.
// UI thread only. Empty when there is nothing on it, or more than is worth drawing.
std::optional<PlateScene> read_plate_scene(Plater& plater, int plate);

struct ProjectScene
{
    PlateScene scene;      // the most colourful plate, plain frames often sit on the others
    int        plates = 1; // in the whole project
};

// The same out of a project file, without opening it. Only in a process of its own: loading hands out object
// ids, and the open project takes its own from the same counter. Throws when the file can't be read.
std::optional<ProjectScene> read_project_scene(const std::string& file);

// What the child started by Fleet::run_project_drawing() does. Leaves a PlatePictureSet in `folder`.
bool draw_project_file(const std::string& file, const std::string& folder);

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_PlateSceneReader_hpp_
