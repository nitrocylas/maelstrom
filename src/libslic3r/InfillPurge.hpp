// Maelstrom: purging a changed nozzle into infill deep inside the objects, for prints with no prime tower.
//
// A printer with a nozzle per colour (the Flashforge Creator 5 Pro) only needs a small prime after each swap, and a
// tall thin prime tower can be knocked over hours into a print. These pieces keep that prime where no one sees it.
#pragma once

#include "ExPolygon.hpp"
#include "ExtrusionEntityCollection.hpp"

#include "BoundingBox.hpp"
#include "PrintConfig.hpp"
#include "Slicing.hpp"

#include <optional>
#include <vector>

namespace Slic3r {

class PrintObject;
class SupportLayer;

// One layer of an object as far as depth goes: where it is and what it covers.
struct PurgeLayer
{
    double     bottom_z;
    double     top_z;
    ExPolygons slices;
};

// For each layer, the part that lies at least `depth` from every outside face of the object: in from the sides,
// and with the object still there `depth` above and below. Layers near the bottom or the top get nothing.
std::vector<ExPolygons> purge_areas(const std::vector<PurgeLayer>& layers, double depth);

// One layer's purge targets once purge zones are added in.
struct LayerPurgeArea
{
    ExPolygons sparse; // sparse infill may take a purge anywhere in here
    ExPolygons solid;  // internal solid infill only in here, the purge zones alone
};

// `deep` is the layer's area from purge_areas(), `zones` the slices of its purge-zone regions. The zones are pulled
// in by `zone_inset` mm so the purge lines, width and all, stay inside them.
LayerPurgeArea layer_purge_area(const ExPolygons& deep, const ExPolygons& zones, double zone_inset);

// The line in pieces of at most `longest` mm, in order; `longest` 0 leaves it whole.
Polylines cut_into_lengths(const Polyline& line, double longest);

// Cuts the infill in `fills` (one collection per island, as LayerRegion::fills holds them) so that every piece lies
// either inside `area` or outside it, making the inside ones usable for a purge on their own. Paths that aren't flat
// stay whole, on the outside, and so do pieces inside shorter than a millimetre. Returns how many collections were cut.
// With a `chunk_volume` (mm3) the inside is further grouped into collections of about that much each, so one nozzle
// swap takes one chunk and several swaps on a layer can share an island instead of the first one using all of it.
// Only collections of `role` are cut.
size_t split_infill_at(ExtrusionEntityCollection& fills, const ExPolygons& area, double chunk_volume = 0.,
                       ExtrusionRole role = erInternalInfill);

// Round or boxy parts with no support still have nowhere to prime near their bottom and top: the deep infill stops
// `depth` short of those faces. A plain block beside them takes those swaps instead. This is what it has to hold.
struct PurgeBlockPlan
{
    size_t short_swaps{0};           // swaps that found no room in the parts; no block is needed while this is 0
    size_t swaps{0};                 // all of them, short or not
    double height{0.};               // mm, enough to reach the highest of them
    size_t most_swaps_on_a_layer{0}; // all swaps, short or not, on the busiest layer that had a short one
    int    busiest_extruder{-1};     // 0-based. Printing the block's walls with it adds no swaps of their own
    std::vector<t_layer_height_range> short_heights; // where the block has to take swaps, bottom up
};

// Joins the layers that had a short swap (their print_z, bottom up) into height ranges for the block's dense infill.
std::vector<t_layer_height_range> purge_block_heights(const std::vector<double>& short_layers, double layer_height);

// The block's sparse infill where it takes swaps. purge_block_side() counts on it, so the block has to be given this.
constexpr double PURGE_BLOCK_INFILL_DENSITY = 0.4;
// In between it only has to carry the part above.
constexpr double PURGE_BLOCK_LIGHT_DENSITY = 0.15;

// Side in mm of a square block whose infill takes `swaps_per_layer` primes of `prime_volume` mm3 on each layer of
// `layer_height`, and whose foot is wide enough for its `height` that it doesn't get knocked over.
double purge_block_side(size_t swaps_per_layer, double prime_volume, double layer_height, double height);

// The block's own settings. `extruder` (0-based) prints all of it, whatever the print profile says about walls and
// infill, so the block adds no swaps of its own. It has no solid bottom and top, which couldn't take a purge.
DynamicPrintConfig purge_block_settings(int extruder);

// The dense infill at `heights`, to go over those settings.
t_layer_config_ranges purge_block_ranges(const std::vector<t_layer_height_range>& heights, double layer_height);

// With no tower the supports take the prime, and the first piece after a swap comes out short of plastic. The piece
// nearest to the nozzle is often the same thin trunk on every layer, which then lifts. This picks one of the bigger
// pieces, another one each `turn` (the layer number). Nothing if there is no support body in `pieces`.
struct SupportPurgeStart
{
    size_t piece; // index in `pieces`
    size_t visit; // how often this piece has had its turn before, if the layers below look like this one
};
std::optional<SupportPurgeStart> support_purge_start(const std::vector<const ExtrusionEntity*>& pieces, size_t turn);

// The support body's single lines in `entities`, trunk by trunk, starting with another trunk each `turn`.
std::vector<const ExtrusionEntity*> support_body_lines(const ExtrusionEntityCollection& entities, size_t turn);

// Lines of a support body that stand together: no more than `gap` mm from one to the next.
using SupportPost = std::vector<const ExtrusionEntity*>;
std::vector<SupportPost> support_posts(const std::vector<const ExtrusionEntity*>& lines, double gap);

// The posts of an object's support body on one of its support layers.
std::vector<SupportPost> support_posts(const PrintObject& object, const SupportLayer& layer);

// Normal support is often one long zig-zag, which the first swap would take whole. Cuts the lines of the support body that
// hold several primes into even pieces of at least `piece_volume` mm3, so every swap finds one. Returns how many were cut.
size_t split_support_lines(ExtrusionEntityCollection& support, double piece_volume);

// What a swap takes of `posts` to prime `wanted` mm3 in. Only posts with enough on this layer to take a starved start;
// the others are left to the nozzle that was printing already. Empty if there is none.
std::vector<const ExtrusionEntity*> take_support_share(const std::vector<SupportPost>& posts, double wanted);

// Where a nozzle that starts on `loop` sets off, a different spot each `visit`, so the short bits don't line up.
Point loop_purge_start(const ExtrusionLoop& loop, size_t visit);

// The same for a tree trunk: one line of `width` mm that starts with a short anchor inside and then goes once around.
// The anchor is left out. A line that doesn't come back to where it started is returned as it is.
Polyline trunk_purge_start(const Polyline& line, double width, size_t visit);

// Centre of a free `side` square on `plate` beside `parts`, at least `gap` from them and from everything in `taken`
// (the parts too, and areas the printer keeps clear). Nothing if no such spot is left.
std::optional<Vec2d> purge_block_spot(const BoundingBoxf& plate, const BoundingBoxf& parts, const std::vector<BoundingBoxf>& taken,
                                      double side, double gap);

} // namespace Slic3r
