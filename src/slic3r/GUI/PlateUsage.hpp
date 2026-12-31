#ifndef slic3r_GUI_PlateUsage_hpp_
#define slic3r_GUI_PlateUsage_hpp_

#include <map>

namespace Slic3r {
struct GCodeProcessorResult;
namespace GUI {

struct FilamentUse
{
    double grams = 0;
    double cost  = 0; // in whatever money he typed the price per kilo in
};

// What a sliced plate takes, purged filament and prime tower included. By filament, counted from 0.
std::map<int, FilamentUse> plate_usage(const GCodeProcessorResult& result);

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_PlateUsage_hpp_
