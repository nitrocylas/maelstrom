#include "HoneycombWalls.hpp"

#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../Exception.hpp"

#include <algorithm>
#include <cmath>

#include <boost/log/trivial.hpp>

namespace Slic3r {

namespace {

Point at(double x, double y) { return Point(coord_t(std::lround(x)), coord_t(std::lround(y))); }

// Every side of every cell, once. The slanted sides between two rows of cells join into one zigzag across the whole
// box; the upright sides are short lines of their own. Upright sides stand at x = k*w/2, but on a row only where k and
// the row number add up to an even number: the cells of one row sit half a cell over from the next row's.
Polylines honeycomb_sides(const BoundingBox& box, coord_t cell)
{
    const double half_width = 0.5 * double(cell);
    const double side       = double(cell) / std::sqrt(3.);
    const double row_step   = 1.5 * side;

    // Whole rows and columns around the box, counted from the bed's origin so every layer gets the same ones.
    const long first_column = long(std::floor(double(box.min.x()) / half_width)) - 1;
    const long last_column  = long(std::ceil(double(box.max.x()) / half_width)) + 1;
    const long first_row    = long(std::floor(double(box.min.y()) / row_step)) - 1;
    const long last_row     = long(std::ceil(double(box.max.y()) / row_step)) + 1;
    const auto is_upright   = [](long column, long row) { return ((column + row) % 2 + 2) % 2 == 0; };

    Polylines sides;
    for (long row = first_row; row <= last_row; ++row) {
        const double centre = row * row_step;
        Polyline     zigzag; // between this row and the next
        for (long column = first_column; column <= last_column; ++column) {
            const double x = column * half_width;
            if (is_upright(column, row)) {
                sides.emplace_back(Polyline{at(x, centre - 0.5 * side), at(x, centre + 0.5 * side)});
                zigzag.points.push_back(at(x, centre + 0.5 * side));
            } else
                zigzag.points.push_back(at(x, centre + side));
        }
        sides.push_back(std::move(zigzag));
    }
    return sides;
}

// Necks and hairs thinner than this can't be printed and upset the medial axis.
constexpr double THINNEST_STRIP = 0.1; // mm

// Half a line in, so it doesn't come closer to the part than other support.
constexpr double WALL_INSET = 0.2; // mm

Polylines walls_around(const ExPolygon& island)
{
    Polylines  walls;
    ExPolygons inner = offset_ex(island, -scaled<float>(WALL_INSET));
    if (inner.empty())
        inner = {island};
    for (const ExPolygon& piece : inner)
        for (const Polygon& outline : to_polygons(piece))
            walls.push_back(outline.split_at_first_point());
    return walls;
}

// Nothing when the strip has no middle line.
Polylines middle_walls(const ExPolygon& strip, coord_t cell)
{
    try {
        return strip.medial_axis(0., double(cell));
    } catch (const Slic3r::Exception& error) {
        // One strip on the Call of Duty covers did this and took the whole slice with it.
        const Point corner = strip.contour.first_point();
        BOOST_LOG_TRIVIAL(warning) << "Honeycomb walls: no middle line for the strip at " << unscaled(corner.x()) << ", "
                                   << unscaled(corner.y()) << " (" << error.what() << "), walling it around";
        return {};
    }
}

// A cell can be wider than a whole island, and a dot has no middle line. What is left then is nothing or a stub, and
// the interface on top of it would be printed in the air.
bool holds(const Polylines& walls, const ExPolygon& island, coord_t cell)
{
    double length = 0.;
    for (const Polyline& wall : walls)
        length += wall.length();
    const double area = island.area();
    return length >= std::max(std::sqrt(area), area / double(cell)); // once across, or half of a honeycomb's walls
}

} // namespace

Polylines honeycomb_wall_lines(const ExPolygons& region, coord_t cell)
{
    Polylines walls;
    if (region.empty() || cell <= 0)
        return walls;

    // Narrower than half a cell the honeycomb would only cross the strip in short stubs, a cell apart. One wall along
    // the middle holds it better and with less plastic.
    ExPolygons thin, wide;
    for (const ExPolygon& island : region)
        (offset_ex(island, -float(cell) / 4.f).empty() ? thin : wide).push_back(island);

    const auto add = [&walls, cell](Polylines found, const ExPolygon& island) {
        found.erase(std::remove_if(found.begin(), found.end(), [](const Polyline& wall) { return !wall.is_valid(); }), found.end());
        append(walls, holds(found, island, cell) ? std::move(found) : walls_around(island));
    };
    for (const ExPolygon& island : wide)
        add(intersection_pl(honeycomb_sides(get_extents(island), cell), ExPolygons{island}), island);
    for (const ExPolygon& island : thin)
        for (const ExPolygon& strip : opening_ex({island}, scaled<float>(THINNEST_STRIP / 2.)))
            add(middle_walls(strip, cell), strip);
    return walls;
}

} // namespace Slic3r
