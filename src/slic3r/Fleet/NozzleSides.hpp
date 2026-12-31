#pragma once

// The H2C has two heads, and every AMS is plugged into one of them: a spool on the left AMS can't print through the
// right nozzles. The slicer doesn't know what is loaded where, so left alone it splits the colours over the heads any
// way it likes. This looks at the spools first and tells it.

#include "FleetTypes.hpp"

#include "FilamentMatcher.hpp"

#include "libslic3r/BoundingBox.hpp"

#include <nlohmann/json_fwd.hpp>

#include <string>
#include <vector>

namespace Slic3r::Fleet {

// How the printer numbers its heads. Every other printer's slots and filaments have ANY_HEAD.
constexpr int ANY_HEAD = -1, RIGHT_HEAD = 0, LEFT_HEAD = 1;

// The slicer counts from the left and from 1.
int  head_from_slicer(int extruder);
int  head_to_slicer(int head);

// "left" or "right", empty for ANY_HEAD.
std::string head_name(int head);

// False when the spool sits on the other head than the one the filament was sliced for.
bool can_feed(const FilamentSlot& slot, const ProjectFilament& filament);

// Which head prints each of the project's filaments, in the slicer's numbers and for all `filament_count` of them.
// Empty for a printer with one head. `filaments` are those the plate uses. One that no spool comes near goes to the
// right, that head has more nozzles.
std::vector<int> pick_heads(const std::vector<ProjectFilament>& filaments, const std::vector<FilamentSlot>& slots, int filament_count,
                            const ColorMemory& agreed = {});

// He gave a colour a spool on the other head than it was sliced for. The next slice of that project goes by it.
struct HeadWish
{
    int         project = 0; // its tab
    int         filament = 0;
    std::string color; // of the filament. With another one the spool he picked may be wrong
    int         unit = 0;
    int         index = 0;
};
// Changes what pick_heads() said, as far as those spools are still loaded.
void follow_wishes(std::vector<int>& heads, const std::vector<HeadWish>& wishes, int project, const std::vector<ProjectFilament>& filaments,
                   const std::vector<FilamentSlot>& slots);

// Neither head gets to the whole bed: the right one stops short of the left edge and the left one of the right edge.
// Says which way to move a part that is outside of what its head can reach. Empty when the head gets everywhere on it.
std::string out_of_reach(const std::string& part, const BoundingBoxf3& box, const BoundingBoxf3& reach, int head);

// The profile assumes a full rack. With fewer hotends in it the slicer has to share them between colours, or the
// printer turns the job down. Changes nothing when the printer didn't say what it has.
void fit_to_hotends(nlohmann::json& machine_preset, const std::vector<Hotend>& hotends);

} // namespace Slic3r::Fleet
