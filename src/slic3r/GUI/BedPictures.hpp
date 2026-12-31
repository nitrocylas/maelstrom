#ifndef slic3r_GUI_BedPictures_hpp_
#define slic3r_GUI_BedPictures_hpp_

#include "PlatePictureStore.hpp"
#include "slic3r/Fleet/FleetTypes.hpp"

#include <nlohmann/json_fwd.hpp>

#include <string>
#include <vector>

// What resources/web/home/js/scene.js draws: the parts as pictures, the bed below them as lines.
namespace Slic3r { namespace GUI {

// How much of its print a printer has done, from 0 to 1. By layer when it says so, that is how far up it is.
double                   printed_part(const Fleet::PrinterStatus& status);

// `printed` from 0 to 1. Null when there is no such set.
nlohmann::json           plate_picture_json(const boost::filesystem::path& folder, double printed, PictureSize size);
// What this printer works on. "guess" when it is only a project he knows by the same name.
nlohmann::json           printer_picture_json(const PlatePictureStore& store, const Fleet::PrinterRecord& record,
                                              const Fleet::PrinterStatus& status, PictureSize size);
nlohmann::json           empty_bed_json(const Vec2f& bed);
// The printer's own bed, with nothing on it.
nlohmann::json           printer_bed_json(const Fleet::PrinterRecord& record);

// As many of the projects he opened last as Home shows.
std::vector<std::string> recent_project_files();

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_BedPictures_hpp_
