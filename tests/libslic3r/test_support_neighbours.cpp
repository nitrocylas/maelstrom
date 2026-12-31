#include <catch2/catch_all.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Support/SupportNeighbours.hpp"

using namespace Slic3r;

namespace {

constexpr double GAP = 0.3; // mm

Polygon box_mm(double x0, double y0, double x1, double y1)
{
    return Polygon{ Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1), Point::new_scale(x0, y1) };
}

bool meet(const Polygon &a, const Polygon &b) { return ! intersection(Polygons{ a }, Polygons{ b }).empty(); }

auto split(const Polygon &a, const Polygon &b) { return split_between(a, b, scaled<coord_t>(GAP)); }

} // namespace

TEST_CASE("The line between two parts runs halfway, with a gap to both sides", "[SupportNeighbours]")
{
    const auto sides = split(box_mm(0, 0, 10, 40), box_mm(16, 10, 30, 20));
    REQUIRE(sides);
    // The gap between the parts goes from 10 to 16.
    CHECK(unscaled(get_extents(sides->first).min.x()) == Catch::Approx(13. - GAP));
    CHECK(unscaled(get_extents(sides->second).max.x()) == Catch::Approx(13. + GAP));
    // Far enough around the part that no branch gets past the end of it.
    CHECK(unscaled(get_extents(sides->first).min.y()) < -300.);
    CHECK(unscaled(get_extents(sides->first).max.x()) > 300.);
}

TEST_CASE("The line between turned parts touches neither of them", "[SupportNeighbours]")
{
    const double angle = GENERATE(0., 10., 45., 90., 200.);
    const double apart = GENERATE(0.1, 1., 25.);
    CAPTURE(angle, apart);
    Polygon a = box_mm(-10, -10, 10, 10), b = box_mm(-5, -30, 5, 30);
    b.rotate(Geometry::deg2rad(30.));
    // Pushed away until it is `apart` from the corner of the other one.
    b.translate(Point::new_scale(10. + apart, 10. + apart) - Point(get_extents(b).min.x(), 0));
    for (Polygon *part : { &a, &b })
        part->rotate(Geometry::deg2rad(angle));
    REQUIRE_FALSE(meet(a, b));

    const auto sides = split(a, b);
    REQUIRE(sides);
    CHECK_FALSE(meet(a, sides->first));
    CHECK_FALSE(meet(b, sides->second));
    // Each has to stay out of the whole other part, and the two sides together leave nothing but the gap.
    CHECK(diff(Polygons{ b }, Polygons{ sides->first }).empty());
    CHECK(diff(Polygons{ a }, Polygons{ sides->second }).empty());
    CHECK(meet(sides->first, sides->second));
}

TEST_CASE("No line fits between parts that overlap, touch or surround each other", "[SupportNeighbours]")
{
    const Polygon part = box_mm(0, 0, 20, 20);
    CHECK_FALSE(split(part, box_mm(10, 10, 30, 30)));
    CHECK_FALSE(split(part, box_mm(20, 0, 30, 20)));
    CHECK_FALSE(split(part, box_mm(5, 5, 10, 10)));
    CHECK_FALSE(split(part, Polygon()));
}

TEST_CASE("The bed ends at the line", "[SupportNeighbours]")
{
    const Polygon bed = box_mm(0, 0, 100, 100);
    CHECK(own_side_of_bed(bed, { box_mm(60, -500, 500, 500) }).area() == Catch::Approx(box_mm(0, 0, 60, 100).area()));
    // Cut in two, the larger piece stays.
    CHECK(own_side_of_bed(bed, { box_mm(60, -10, 70, 110) }).area() == Catch::Approx(box_mm(0, 0, 60, 100).area()));
    CHECK(own_side_of_bed(bed, { box_mm(-10, -10, 110, 110) }).empty());
}
