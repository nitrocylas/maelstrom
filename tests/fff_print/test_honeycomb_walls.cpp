#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Support/HoneycombWalls.hpp"

#include <cmath>

using namespace Slic3r;

namespace {

ExPolygon box_mm(double x0, double y0, double x1, double y1)
{
    Polygon p;
    p.points = {Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1), Point::new_scale(x0, y1)};
    return ExPolygon(p);
}

double length_mm(const Polylines& lines)
{
    double total = 0;
    for (const Polyline& line : lines)
        total += unscaled(line.length());
    return total;
}

constexpr double CELL_MM = 8.;

} // namespace

TEST_CASE("Honeycomb walls fill a wide area at the honeycomb's density", "[HoneycombWalls]")
{
    const ExPolygons area{box_mm(0, 0, 80, 80)};
    const Polylines  walls = honeycomb_wall_lines(area, scaled<coord_t>(CELL_MM));

    // A honeycomb of cells w wide has 2/w mm of wall per mm2.
    const double expected = 80. * 80. * 2. / CELL_MM;
    CHECK(length_mm(walls) == Catch::Approx(expected).epsilon(0.08));
}

TEST_CASE("Honeycomb walls stay inside the support area", "[HoneycombWalls]")
{
    const ExPolygons area{box_mm(3, 7, 61, 45)};
    const Polylines  walls = honeycomb_wall_lines(area, scaled<coord_t>(CELL_MM));
    REQUIRE_FALSE(walls.empty());
    const Polylines outside = diff_pl(walls, offset_ex(area, scaled<float>(0.01)));
    CHECK(length_mm(outside) < 0.01);
}

TEST_CASE("Honeycomb walls line up from layer to layer", "[HoneycombWalls]")
{
    // Two layers of one support, the upper one a bit smaller: where both have support, the walls are the same.
    const ExPolygons lower{box_mm(0, 0, 60, 60)};
    const ExPolygons upper{box_mm(10, 5, 50, 52)};
    const coord_t    cell = scaled<coord_t>(CELL_MM);

    const Polylines below = intersection_pl(honeycomb_wall_lines(lower, cell), upper);
    const Polylines above = honeycomb_wall_lines(upper, cell);
    CHECK(length_mm(above) == Catch::Approx(length_mm(below)).epsilon(0.01));
    // And every wall above sits on one below.
    const Polylines unsupported = diff_pl(above, offset(below, scaled<float>(0.05)));
    CHECK(length_mm(unsupported) < 0.5);
}

TEST_CASE("A thin strip of support gets one wall down its middle", "[HoneycombWalls]")
{
    const ExPolygons strip{box_mm(0, 0, 50, 1.5)};
    const Polylines  walls = honeycomb_wall_lines(strip, scaled<coord_t>(CELL_MM));
    REQUIRE_FALSE(walls.empty());
    CHECK(length_mm(walls) == Catch::Approx(50.).margin(3.));
    for (const Polyline& wall : walls)
        for (const Point& p : wall.points)
            CHECK(std::abs(unscaled(p.y()) - 0.75) < 0.2);
}

TEST_CASE("Honeycomb walls use far less plastic than the area", "[HoneycombWalls]")
{
    // The point of them: at an 8 mm cell a 0.45 mm line fills about a ninth of the support.
    const ExPolygons area{box_mm(0, 0, 100, 40)};
    const double     covered = length_mm(honeycomb_wall_lines(area, scaled<coord_t>(CELL_MM))) * 0.45;
    CHECK(covered / (100. * 40.) < 0.13);
}

TEST_CASE("A support smaller than a cell is walled around", "[HoneycombWalls]")
{
    const coord_t cell = scaled<coord_t>(CELL_MM);
    // Round, 5 mm across, in the middle of a cell and shifted all over it.
    for (double x = 0.; x < CELL_MM; x += 0.5) {
        Polygon circle = make_circle(scaled(2.5), scaled(0.01));
        circle.translate(scaled(x), 0);
        const Polylines walls = honeycomb_wall_lines({ExPolygon(circle)}, cell);
        CAPTURE(x);
        CHECK(length_mm(walls) > 4.);
        CHECK(length_mm(diff_pl(walls, offset(circle, scaled<float>(0.01)))) < 0.01);
    }
    for (const double size : {0.6, 1., 3.}) {
        CAPTURE(size);
        CHECK(length_mm(honeycomb_wall_lines({box_mm(0, 0, size, size)}, cell)) >= size);
    }
}

TEST_CASE("No support area gives no walls", "[HoneycombWalls]")
{
    CHECK(honeycomb_wall_lines({}, scaled<coord_t>(CELL_MM)).empty());
    CHECK(honeycomb_wall_lines({box_mm(0, 0, 10, 10)}, 0).empty());
}

TEST_CASE("Strips with hairs and near misses in them still get a wall", "[HoneycombWalls]")
{
    const auto mm = [](double x, double y) { return Point(scaled(x), scaled(y)); };
    // A 30 mm strip with a hair sticking out, its two sides 2 nm apart, and corners that almost repeat.
    ExPolygon strip(Points{ mm(0, 0), mm(15, 0), mm(15, -3), Point(scaled(15.) + 2, scaled(-3.)), Point(scaled(15.) + 2, coord_t(0)),
                            mm(30, 0), Point(scaled(30.) + 1, coord_t(1)), mm(30, 1.5), mm(0, 1.5) });
    double length = 0.;
    for (const Polyline &wall : honeycomb_wall_lines({ strip }, scaled<coord_t>(8.)))
        length += unscaled(wall.length());
    CHECK(length > 25.);

    // Nothing to print in a hair alone, and no reason to stop either.
    CHECK(honeycomb_wall_lines({ ExPolygon(Points{ mm(0, 0), mm(10, 0), Point(scaled(10.), coord_t(3)) }) }, scaled<coord_t>(8.)).empty());
}
