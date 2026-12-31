#ifndef slic3r_GUI_PlateModel_hpp_
#define slic3r_GUI_PlateModel_hpp_

#include "PlatePicture.hpp"

#include <boost/filesystem/path.hpp>

#include <atomic>
#include <cstddef>

// What is on a plate as a small shape file, for the 3D view on Device (web/home/js/live_model.js).
namespace Slic3r { namespace GUI {

constexpr const char* PLATE_MODEL_FILE = "model.js";

// More than this can't be told apart on a screen, and the page would need the memory for it.
constexpr size_t MAX_MODEL_FACES = 300'000;

// A script instead of plain data, the page loads from file:// and may not read other files there.
// False when there is none: the plate is too detailed to simplify in a reasonable time, it was cancelled or the disk is full.
bool write_plate_model(const boost::filesystem::path& file, const PlateScene& scene, const std::atomic<bool>& cancelled,
                       size_t max_faces = MAX_MODEL_FACES);

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_PlateModel_hpp_
