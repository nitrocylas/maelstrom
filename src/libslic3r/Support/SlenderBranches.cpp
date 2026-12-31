#include "SlenderBranches.hpp"

#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../Layer.hpp"
#include "../Print.hpp"

#include <tbb/parallel_for.h>

#include <algorithm>

namespace Slic3r {

namespace {

// Height over width. Branches of 5 mm that widen by 5 degrees stay below 6 however tall they are, and a straight post
// of 8 mm gets there at 160 mm.
constexpr double MAX_SLENDERNESS = 20.;
// A branch this close to the part, in mm, can only sway into it.
constexpr double LEANS_ON_PART   = 1.;
// Tips have layers of their own, which the other branches are not on. In mm.
constexpr double LONGEST_BREAK   = 1.;
// Islands narrower than this, in mm, are crumbs that get no line.
constexpr double NARROWEST       = 0.2;
// Only sections clearly thinner than the ones below are kept, a tapered branch would have one for every layer.
constexpr double THINNER         = 0.95;

struct Section
{
    double z;
    double width;
};

// What grew up from one foot, or from the last place where something held it.
struct Column
{
    ExPolygon            top;
    BoundingBox          box;
    double               top_z;
    // Every one is thinner than those below it.
    std::vector<Section> sections;
};

// The diameter of a round island, and the thickness of a long one.
double width_of(const ExPolygon &island)
{
    return unscaled(4. * island.contour.area() / island.contour.length());
}

} // namespace

std::optional<SlenderBranch> find_slender_branch(const std::vector<SupportSlice> &slices)
{
    std::optional<SlenderBranch> worst;
    double                       worst_slenderness = MAX_SLENDERNESS;
    std::vector<Column>          columns;
    for (const SupportSlice &slice : slices) {
        columns.erase(std::remove_if(columns.begin(), columns.end(),
            [&slice](const Column &column) { return slice.print_z - column.top_z > LONGEST_BREAK; }), columns.end());

        std::vector<Column> grown;
        std::vector<bool>   continued(columns.size(), false);
        for (size_t idx = 0; idx < slice.islands.size(); ++ idx) {
            const ExPolygon &island = slice.islands[idx];
            const double     width  = width_of(island);
            if (width < NARROWEST)
                continue;
            Column column{ island, get_extents(island), slice.print_z, {} };
            size_t num_below = 0;
            for (size_t below = 0; below < columns.size(); ++ below)
                if (columns[below].box.overlap(column.box) && ! intersection_ex(ExPolygons{ columns[below].top }, ExPolygons{ island }).empty()) {
                    continued[below] = true;
                    if (++ num_below == 1)
                        column.sections = columns[below].sections;
                }
            // Two that grew together hold each other up.
            if (num_below > 1 || slice.held[idx])
                column.sections.clear();
            if (column.sections.empty() || width < THINNER * column.sections.back().width)
                column.sections.push_back({ slice.print_z, width });
            for (const Section &section : column.sections)
                if (const double slenderness = (slice.print_z - section.z) / section.width; slenderness > worst_slenderness) {
                    worst_slenderness = slenderness;
                    worst             = SlenderBranch{ slice.print_z - section.z, section.width };
                }
            grown.push_back(std::move(column));
        }
        for (size_t idx = 0; idx < columns.size(); ++ idx)
            if (! continued[idx])
                grown.push_back(std::move(columns[idx]));
        columns = std::move(grown);
    }
    return worst;
}

std::optional<SlenderBranch> find_slender_branch(const PrintObject &object)
{
    if (! object.has_support_material() || ! is_tree(object.config().support_type.value))
        return {};
    std::vector<const SupportLayer*> layers;
    for (const SupportLayer *layer : object.support_layers())
        // Trees leave layers they have nothing on, without a height.
        if (layer->height > EPSILON)
            layers.push_back(layer);
    std::sort(layers.begin(), layers.end(), [](const SupportLayer *a, const SupportLayer *b) { return a->print_z < b->print_z; });

    std::vector<SupportSlice> slices(layers.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, layers.size()), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t idx = range.begin(); idx < range.end(); ++ idx) {
            const SupportLayer &layer = *layers[idx];
            SupportSlice       &slice = slices[idx];
            slice.print_z = layer.print_z;
            slice.islands = layer.covered_area();
            slice.held.assign(slice.islands.size(), false);
            // The layer of the part that is printed at the same height.
            const double middle = layer.print_z - 0.5 * layer.height;
            const auto   beside = std::upper_bound(object.layers().begin(), object.layers().end(), middle,
                [](double z, const Layer *other) { return z < other->print_z; });
            if (beside == object.layers().end() || (*beside)->bottom_z() > middle)
                continue;
            const ExPolygons near_part = offset_ex((*beside)->lslices, scaled<float>(LEANS_ON_PART));
            for (size_t island = 0; island < slice.islands.size(); ++ island)
                slice.held[island] = ! intersection_ex(ExPolygons{ slice.islands[island] }, near_part).empty();
        }
    });
    return find_slender_branch(slices);
}

} // namespace Slic3r
