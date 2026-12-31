#ifndef slic3r_PlateFingerprint_hpp_
#define slic3r_PlateFingerprint_hpp_

#include "libslic3r/Point.hpp"

#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;
class Model;

namespace GUI {

// What one plate looked like when it was sliced for a printer, to tell later whether he changed it since. Made from
// what is on the plate and not from counters, ids or times: those also move when nothing did, and a warning that is
// wrong half of the time is one he stops reading.
struct PlateFingerprint
{
    int                 project = 0; // its tab
    std::string         printer_preset;
    std::string         parts;
    std::string         settings;
    std::vector<double> places; // where the parts are and how big, compared with a little room for rounding
};

// `instances` are the (object, instance) pairs that get printed, `origin` is the corner of the plate.
PlateFingerprint take_fingerprint(const Model& model, const std::vector<std::pair<int, int>>& instances, const Vec3d& origin,
                                  const DynamicPrintConfig& presets, const DynamicPrintConfig& plate);

// Also true for plates of two projects, there is nothing to compare then. With another printer picked in Prepare only
// the parts count: its presets differ anyway, and its bed puts them elsewhere.
bool is_same_plate(const PlateFingerprint& sliced, const PlateFingerprint& now);

}} // namespace Slic3r::GUI

#endif // slic3r_PlateFingerprint_hpp_
