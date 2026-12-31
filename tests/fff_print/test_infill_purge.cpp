// Maelstrom: with no prime tower a changed nozzle primes in infill deep inside the part, in a purge zone, or in support
// (InfillPurge.cpp).
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/GCode/ToolOrdering.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/InfillPurge.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"

#include "test_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <string>

using namespace Slic3r;
using namespace Slic3r::Test;

static ExPolygon square_mm(double from, double to)
{
    Polygon square({ { scaled(from), scaled(from) }, { scaled(to), scaled(from) }, { scaled(to), scaled(to) }, { scaled(from), scaled(to) } });
    return ExPolygon(square);
}

static double area_mm2(const ExPolygons &polygons)
{
    double total = 0.;
    for (const ExPolygon &polygon : polygons)
        total += polygon.area();
    return total * SCALING_FACTOR * SCALING_FACTOR;
}

// A 20 mm cube in 0.2 mm layers.
static std::vector<PurgeLayer> cube_layers()
{
    std::vector<PurgeLayer> layers;
    for (int i = 0; i < 100; ++i)
        layers.push_back({ i * 0.2, (i + 1) * 0.2, { square_mm(0., 20.) } });
    return layers;
}

TEST_CASE("Purging stays the depth away from the sides, the top and the bottom", "[InfillPurge]")
{
    const std::vector<ExPolygons> areas = purge_areas(cube_layers(), 3.);
    REQUIRE(areas.size() == 100);
    const BoundingBox middle = get_extents(areas[50]);
    CHECK_THAT(unscale<double>(middle.min.x()), Catch::Matchers::WithinAbs(3., 0.01));
    CHECK_THAT(unscale<double>(middle.max.y()), Catch::Matchers::WithinAbs(17., 0.01));
    CHECK(areas[14].empty());  // starts at 2.8 mm
    CHECK(!areas[15].empty()); // starts at 3 mm
    CHECK(!areas[84].empty()); // ends at 17 mm
    CHECK(areas[85].empty());  // ends at 17.2 mm
}

TEST_CASE("A ledge within the depth above keeps the purge out from under it", "[InfillPurge]")
{
    std::vector<PurgeLayer> layers = cube_layers();
    for (int i = 60; i < 100; ++i)
        layers[i].slices = { square_mm(0., 10.) }; // the top half is a quarter of the cube
    const std::vector<ExPolygons> areas = purge_areas(layers, 3.);
    CHECK(get_extents(areas[40]).max.x() > scaled(16.));   // 8 mm below the ledge
    CHECK(get_extents(areas[50]).max.x() <= scaled(7.01)); // 2 mm below it
}

TEST_CASE("A part thinner than twice the depth has nowhere to purge", "[InfillPurge]")
{
    std::vector<PurgeLayer> layers = cube_layers();
    for (PurgeLayer &layer : layers)
        layer.slices = { square_mm(0., 5.) };
    for (const ExPolygons &area : purge_areas(layers, 3.))
        CHECK(area.empty());
}

TEST_CASE("Infill is cut where it enters the purge area, keeping its flow", "[InfillPurge]")
{
    ExtrusionEntityCollection fills;
    auto *island = new ExtrusionEntityCollection();
    ExtrusionPath line(erInternalInfill, 0.05, 0.45f, 0.2f);
    line.polyline = Polyline3(Polyline({ { scaled(0.), scaled(10.) }, { scaled(20.), scaled(10.) } }));
    island->entities.push_back(new ExtrusionPath(line));
    fills.entities.push_back(island);

    CHECK(split_infill_at(fills, { square_mm(5., 15.) }) == 1);
    REQUIRE(fills.entities.size() == 2);
    const auto &inside  = *static_cast<const ExtrusionEntityCollection *>(fills.entities[0]);
    const auto &outside = *static_cast<const ExtrusionEntityCollection *>(fills.entities[1]);
    const auto length = [](const ExtrusionEntityCollection &fills) {
        double total = 0.;
        for (const Polyline &line : fills.as_polylines())
            total += unscale<double>(line.length());
        return total;
    };
    CHECK_THAT(length(inside), Catch::Matchers::WithinAbs(10., 0.01));
    CHECK_THAT(length(outside), Catch::Matchers::WithinAbs(10., 0.01));
    CHECK(static_cast<const ExtrusionPath *>(inside.entities.front())->mm3_per_mm == 0.05);
    CHECK(inside.role() == erInternalInfill);

    // Cut again it stays as it is.
    CHECK(split_infill_at(fills, { square_mm(5., 15.) }) == 0);
    CHECK(fills.entities.size() == 2);
}

TEST_CASE("Deep infill is shared out one purge at a time", "[InfillPurge]")
{
    // A purge block's island: ten 10 mm lines, all inside the area, half a cubic millimetre each.
    ExtrusionEntityCollection fills;
    auto *island = new ExtrusionEntityCollection();
    for (int i = 0; i < 10; ++i) {
        auto *line = new ExtrusionPath(erInternalInfill, 0.05, 0.45f, 0.2f);
        line->polyline = Polyline3(Polyline({ { scaled(5.), scaled(5. + i) }, { scaled(15.), scaled(5. + i) } }));
        island->entities.push_back(line);
    }
    fills.entities.push_back(island);

    CHECK(split_infill_at(fills, { square_mm(0., 20.) }, 0.9) == 1);
    REQUIRE(fills.entities.size() == 5);
    for (const ExtrusionEntity *chunk : fills.entities)
        CHECK_THAT(chunk->total_volume(), Catch::Matchers::WithinAbs(1., 0.001));

    // Sliced again with the chunks in place nothing moves.
    CHECK(split_infill_at(fills, { square_mm(0., 20.) }, 0.9) == 0);
    CHECK(fills.entities.size() == 5);
}

TEST_CASE("A long line is cut into lengths that add up to it", "[InfillPurge]")
{
    // An L: 10 mm along, 5 mm up.
    const Polyline line({ { 0, 0 }, { scaled(10.), 0 }, { scaled(10.), scaled(5.) } });
    const Polylines pieces = cut_into_lengths(line, 4.);
    REQUIRE(pieces.size() == 4);
    double total = 0.;
    for (const Polyline &piece : pieces) {
        CHECK(unscale<double>(piece.length()) <= 4. + 0.001);
        total += unscale<double>(piece.length());
    }
    CHECK_THAT(total, Catch::Matchers::WithinAbs(15., 0.001));
    CHECK(pieces.front().first_point() == line.first_point());
    CHECK(pieces.back().last_point() == line.last_point());
    for (size_t i = 1; i < pieces.size(); ++i)
        CHECK(pieces[i].first_point() == pieces[i - 1].last_point());
    CHECK(cut_into_lengths(line, 0.).size() == 1);
    CHECK(cut_into_lengths(line, 20.).size() == 1);
}

TEST_CASE("One zig-zag across a purge block still feeds several swaps", "[InfillPurge]")
{
    // Rectilinear infill joined into a single path: ten 10 mm runs, 5 mm3 in all.
    Polyline zigzag;
    for (int i = 0; i < 10; ++i) {
        const coord_t y = scaled(5. + i);
        zigzag.points.emplace_back(scaled(i % 2 ? 15. : 5.), y);
        zigzag.points.emplace_back(scaled(i % 2 ? 5. : 15.), y);
    }
    ExtrusionEntityCollection fills;
    auto *island = new ExtrusionEntityCollection();
    auto *path = new ExtrusionPath(erInternalInfill, 0.05, 0.45f, 0.2f);
    path->polyline = Polyline3(zigzag);
    island->entities.push_back(path);
    fills.entities.push_back(island);

    const double volume = island->total_volume();
    CHECK(split_infill_at(fills, { square_mm(0., 20.) }, 0.9) == 1);
    CHECK(fills.entities.size() >= 4);
    double total = 0.;
    for (const ExtrusionEntity *chunk : fills.entities) {
        CHECK(chunk->total_volume() >= 0.9 - 0.001);
        CHECK(chunk->total_volume() < 1.8);
        total += chunk->total_volume();
    }
    CHECK_THAT(total, Catch::Matchers::WithinAbs(volume, 0.001));
}

TEST_CASE("A short tail joins the last purge-sized chunk", "[InfillPurge]")
{
    ExtrusionEntityCollection fills;
    auto *island = new ExtrusionEntityCollection();
    for (int i = 0; i < 5; ++i) {
        auto *line = new ExtrusionPath(erInternalInfill, 0.05, 0.45f, 0.2f);
        line->polyline = Polyline3(Polyline({ { scaled(5.), scaled(5. + i) }, { scaled(15.), scaled(5. + i) } }));
        island->entities.push_back(line);
    }
    fills.entities.push_back(island);
    // 2.5 mm3 in 0.9 mm3 chunks: two, the second taking the leftover half.
    CHECK(split_infill_at(fills, { square_mm(0., 20.) }, 0.9) == 1);
    REQUIRE(fills.entities.size() == 2);
    CHECK_THAT(fills.entities[0]->total_volume(), Catch::Matchers::WithinAbs(1., 0.001));
    CHECK_THAT(fills.entities[1]->total_volume(), Catch::Matchers::WithinAbs(1.5, 0.001));
}

TEST_CASE("A purge zone adds to the deep area and alone takes solid infill", "[InfillPurge]")
{
    const ExPolygons deep{ square_mm(5., 15.) };

    SECTION("no zone leaves the deep area as it was")
    {
        const LayerPurgeArea area = layer_purge_area(deep, {}, 0.25);
        CHECK(area.solid.empty());
        REQUIRE(area.sparse.size() == 1);
        CHECK(area.sparse.front() == deep.front());
    }
    SECTION("a zone off to the side is added, pulled in by the inset")
    {
        // Two touching zone pieces make one 4 x 20 strip along the left face.
        const ExPolygons zones{ square_mm(0., 4.), ExPolygon(Polygon({ { 0, scaled(4.) }, { scaled(4.), scaled(4.) }, { scaled(4.), scaled(20.) }, { 0, scaled(20.) } })) };
        const LayerPurgeArea area = layer_purge_area(deep, zones, 0.25);
        REQUIRE(area.solid.size() == 1);
        const BoundingBox solid = get_extents(area.solid);
        CHECK_THAT(unscale<double>(solid.min.x()), Catch::Matchers::WithinAbs(0.25, 0.01));
        CHECK_THAT(unscale<double>(solid.max.x()), Catch::Matchers::WithinAbs(3.75, 0.01));
        CHECK_THAT(unscale<double>(solid.max.y()), Catch::Matchers::WithinAbs(19.75, 0.01));
        // The sparse area is both, the deep square untouched.
        CHECK(area.sparse.size() == 2);
        CHECK_THAT(area_mm2(area.sparse), Catch::Matchers::WithinAbs(100. + 3.5 * 19.5, 0.1));
    }
}

TEST_CASE("Solid infill is cut only when asked for by role", "[InfillPurge]")
{
    ExtrusionEntityCollection fills;
    auto *island = new ExtrusionEntityCollection();
    ExtrusionPath line(erSolidInfill, 0.05, 0.45f, 0.2f);
    line.polyline = Polyline3(Polyline({ { scaled(0.), scaled(10.) }, { scaled(20.), scaled(10.) } }));
    island->entities.push_back(new ExtrusionPath(line));
    fills.entities.push_back(island);

    // Without a zone the plan cuts only sparse infill, and that leaves solid infill whole.
    CHECK(split_infill_at(fills, { square_mm(5., 15.) }) == 0);
    REQUIRE(fills.entities.size() == 1);
    CHECK(split_infill_at(fills, { square_mm(5., 15.) }, 0., erSolidInfill) == 1);
    REQUIRE(fills.entities.size() == 2);
    CHECK(fills.entities[0]->role() == erSolidInfill);
}

TEST_CASE("Walls are never cut for a purge", "[InfillPurge]")
{
    ExtrusionEntityCollection fills;
    auto *island = new ExtrusionEntityCollection();
    ExtrusionPath wall(erPerimeter, 0.05, 0.45f, 0.2f);
    wall.polyline = Polyline3(Polyline({ { scaled(0.), scaled(10.) }, { scaled(20.), scaled(10.) } }));
    island->entities.push_back(new ExtrusionPath(wall));
    fills.entities.push_back(island);
    CHECK(split_infill_at(fills, { square_mm(5., 15.) }) == 0);
}

// Infill and walls of an exported print, as far as the purge checks need them.
struct ExtrusionSegment
{
    Vec2d from, to;
    double z;
    int tool;
};
struct ScannedPrint
{
    std::vector<ExtrusionSegment> outer_walls;
    std::vector<ExtrusionSegment> sparse_infill;
    std::vector<ExtrusionSegment> solid_infill;
    size_t                        swaps = 0;
};

static ScannedPrint scan_gcode(const std::string &gcode)
{
    ScannedPrint scanned;
    std::string  type;
    int          tool = 0;
    GCodeReader  parser;
    parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string raw(line.raw());
        if (raw.rfind(";TYPE:", 0) == 0)
            type = raw.substr(6);
        else if (raw.size() == 2 && raw[0] == 'T' && std::isdigit(raw[1])) {
            scanned.swaps += tool != raw[1] - '0';
            tool = raw[1] - '0';
        } else if (line.extruding(self) && line.dist_XY(self) > 0) {
            const ExtrusionSegment segment{ { self.x(), self.y() }, { line.new_X(self), line.new_Y(self) }, self.z(), tool };
            if (type == "Outer wall")
                scanned.outer_walls.push_back(segment);
            else if (type == "Sparse infill")
                scanned.sparse_infill.push_back(segment);
            else if (type == "Internal solid infill")
                scanned.solid_infill.push_back(segment);
        }
    });
    return scanned;
}

static double distance_to_segment(const Vec2d &point, const ExtrusionSegment &segment)
{
    const Vec2d  along  = segment.to - segment.from;
    const double length = along.squaredNorm();
    const double t      = length > 0. ? std::clamp((point - segment.from).dot(along) / length, 0., 1.) : 0.;
    return (point - (segment.from + t * along)).norm();
}

// The walls' lines sit half a width in from the faces; allow for that and a little more.
static constexpr double WALL_SLACK = 0.3;

// Walls in filament 2, infill in 1, so every layer changes the nozzle.
static DynamicPrintConfig walls_and_infill_apart_config()
{
    return multifilament_config(2, {
        { "sparse_infill_filament_id",  1 },
        { "internal_solid_filament_id", 1 },
        { "top_surface_filament_id",    1 },
        { "bottom_surface_filament_id", 1 },
        { "outer_wall_filament_id",     2 },
        { "inner_wall_filament_id",     2 },
        { "single_extruder_multi_material", false },
        { "enable_prime_tower",         false },
        { "flush_into_infill",          true },
        { "flush_into_infill_depth",    3 },
        { "prime_volume",               10 },
        { "sparse_infill_density",      "20%" },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
    });
}

TEST_CASE("With no prime tower a changed nozzle primes only in infill deep inside the part", "[InfillPurge]")
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    Print print;
    Model model;
    init_print({ make_cube(20, 20, 20) }, print, model, config);
    print.apply(model, config);
    const std::string gcode = Test::gcode(print);
    CHECK_THAT(gcode, !Catch::Matchers::ContainsSubstring(";TYPE:Prime tower"));

    // Where the walls are tells where the cube is.
    const ScannedPrint scanned = scan_gcode(gcode);
    REQUIRE(!scanned.outer_walls.empty());
    double wall_min_x = 1e9, wall_max_x = -1e9, wall_min_y = 1e9, wall_max_y = -1e9;
    for (const ExtrusionSegment &wall : scanned.outer_walls)
        for (const Vec2d &point : { wall.from, wall.to }) {
            wall_min_x = std::min(wall_min_x, point.x());
            wall_max_x = std::max(wall_max_x, point.x());
            wall_min_y = std::min(wall_min_y, point.y());
            wall_max_y = std::max(wall_max_y, point.y());
        }
    size_t purges = 0;
    CAPTURE(scanned.swaps);
    REQUIRE(scanned.swaps > 10);
    for (const ExtrusionSegment &infill : scanned.sparse_infill) {
        if (infill.tool != 1)
            continue; // the infill's own nozzle
        ++purges;
        for (const Vec2d &point : { infill.from, infill.to }) {
            CAPTURE(point.x(), point.y(), infill.z);
            CHECK(point.x() >= wall_min_x + 3. - WALL_SLACK);
            CHECK(point.x() <= wall_max_x - 3. + WALL_SLACK);
            CHECK(point.y() >= wall_min_y + 3. - WALL_SLACK);
            CHECK(point.y() <= wall_max_y - 3. + WALL_SLACK);
        }
        // A layer purged in starts at least 3 mm up, and ends at least 3 mm under the 20 mm top.
        CHECK(infill.z - 0.2 >= 3. - 0.01);
        CHECK(infill.z <= 17. + 0.01);
    }
    CHECK(purges > 0);
}

TEST_CASE("Two parts in their own filaments prime only deep inside the object", "[InfillPurge]")
{
    // Side by side and touching, so the object is a 40 x 20 x 20 box; each part prints in its own nozzle, so each
    // layer swaps between them.
    DynamicPrintConfig config = multifilament_config(2, {
        { "single_extruder_multi_material", false },
        { "enable_prime_tower",         false },
        { "flush_into_infill",          true },
        { "flush_into_infill_depth",    3 },
        { "prime_volume",               10 },
        { "sparse_infill_density",      "20%" },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "skirt_loops",                0 },
        { "brim_type",                  "no_brim" },
    });
    TriangleMesh left  = make_cube(20, 20, 20);
    TriangleMesh right = make_cube(20, 20, 20);
    right.translate(20, 0, 0);
    Print print;
    Model model;
    init_print({ left }, print, model, config, nullptr, false);
    ModelObject &object = *model.objects.front();
    object.add_volume(std::move(right), ModelVolumeType::MODEL_PART, false);
    object.volumes[0]->config.set("extruder", 1);
    object.volumes[1]->config.set("extruder", 2);
    print.apply(model, config);
    REQUIRE(print.has_infill_purge());
    const ScannedPrint scanned = scan_gcode(Test::gcode(print));

    REQUIRE(!scanned.outer_walls.empty());
    double min_x = 1e9, max_x = -1e9, min_y = 1e9, max_y = -1e9;
    for (const ExtrusionSegment &wall : scanned.outer_walls)
        for (const Vec2d &point : { wall.from, wall.to }) {
            min_x = std::min(min_x, point.x());
            max_x = std::max(max_x, point.x());
            min_y = std::min(min_y, point.y());
            max_y = std::max(max_y, point.y());
        }
    const double middle = (min_x + max_x) / 2.;
    CAPTURE(scanned.swaps, min_x, max_x, min_y, max_y);
    REQUIRE(scanned.swaps > 10);

    // Infill in the other part's nozzle is a purge; the left part is T0, the right T1.
    size_t purges = 0;
    for (const ExtrusionSegment &infill : scanned.sparse_infill) {
        const bool in_left = (infill.from.x() + infill.to.x()) / 2. < middle;
        if (infill.tool == (in_left ? 0 : 1))
            continue;
        ++purges;
        for (const Vec2d &point : { infill.from, infill.to }) {
            CAPTURE(point.x(), point.y(), infill.z, infill.tool);
            CHECK(point.x() >= min_x + 3. - WALL_SLACK);
            CHECK(point.x() <= max_x - 3. + WALL_SLACK);
            CHECK(point.y() >= min_y + 3. - WALL_SLACK);
            CHECK(point.y() <= max_y - 3. + WALL_SLACK);
        }
        CAPTURE(infill.z);
        CHECK(infill.z - 0.2 >= 3. - 0.01);
        CHECK(infill.z <= 17. + 0.01);
    }
    CHECK(purges > 0);
}

TEST_CASE("Every copy of an object primes deep inside itself", "[InfillPurge]")
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    Print print;
    Model model;
    init_print({ make_cube(20, 20, 20) }, print, model, config, nullptr, true, 2);
    print.apply(model, config);
    REQUIRE(print.objects().front()->instances().size() == 2);
    const ScannedPrint scanned = scan_gcode(Test::gcode(print));
    REQUIRE(scanned.swaps > 10);

    // Measured to the nearest outer wall of the same layer, whichever copy it belongs to.
    size_t purges = 0;
    for (const ExtrusionSegment &infill : scanned.sparse_infill) {
        if (infill.tool != 1)
            continue;
        ++purges;
        for (const Vec2d &point : { infill.from, infill.to }) {
            double nearest = 1e9;
            for (const ExtrusionSegment &wall : scanned.outer_walls)
                if (std::abs(wall.z - infill.z) < 0.01)
                    nearest = std::min(nearest, distance_to_segment(point, wall));
            CAPTURE(point.x(), point.y(), infill.z);
            CHECK(nearest >= 3. - WALL_SLACK);
        }
    }
    CHECK(purges > 0);
}

TEST_CASE("A line that only grazes the purge area stays whole", "[InfillPurge]")
{
    ExtrusionEntityCollection fills;
    auto *island = new ExtrusionEntityCollection();
    ExtrusionPath line(erInternalInfill, 0.05, 0.45f, 0.2f);
    // Half a millimetre into the area.
    line.polyline = Polyline3(Polyline({ { scaled(0.), scaled(10.) }, { scaled(5.5), scaled(10.) } }));
    island->entities.push_back(new ExtrusionPath(line));
    fills.entities.push_back(island);
    CHECK(split_infill_at(fills, { square_mm(5., 15.) }) == 0);
    REQUIRE(fills.entities.size() == 1);
    CHECK(fills.entities.front() == island);

    // Next to a line that does cross it, the short dip goes with the outside.
    auto *crossing = new ExtrusionPath(line);
    crossing->polyline = Polyline3(Polyline({ { scaled(0.), scaled(12.) }, { scaled(20.), scaled(12.) } }));
    island->entities.push_back(crossing);
    CHECK(split_infill_at(fills, { square_mm(5., 15.) }) == 1);
    REQUIRE(fills.entities.size() == 2);
    const auto length = [](const ExtrusionEntity *fills) {
        double total = 0.;
        for (const Polyline &line : static_cast<const ExtrusionEntityCollection *>(fills)->as_polylines())
            total += unscale<double>(line.length());
        return total;
    };
    CHECK_THAT(length(fills.entities[0]), Catch::Matchers::WithinAbs(10., 0.01));
    CHECK_THAT(length(fills.entities[1]), Catch::Matchers::WithinAbs(10. + 5.5, 0.01));
}

// The number of infill collections on the middle layer of the cube, which grows when infill is cut.
static size_t middle_layer_fills(const Print &print)
{
    const Layer *layer = print.objects().front()->layers()[50];
    size_t       fills = 0;
    for (const LayerRegion *region : layer->regions())
        fills += region->fills.entities.size();
    return fills;
}

TEST_CASE("Infill cut for a purge is made again whole when the purge changes", "[InfillPurge]")
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    Print print;
    Model model;
    init_print({ make_cube(20, 20, 20) }, print, model, config);
    print.apply(model, config);
    print.process();
    REQUIRE(print.infill_cut_for_purge());
    const size_t cut_at_3mm = middle_layer_fills(print);

    // Uncut, for comparison.
    DynamicPrintConfig uncut_config = config;
    uncut_config.set("flush_into_infill", false);
    Print uncut;
    Model uncut_model;
    init_print({ make_cube(20, 20, 20) }, uncut, uncut_model, uncut_config);
    uncut.apply(uncut_model, uncut_config);
    uncut.process();
    CHECK(!uncut.infill_cut_for_purge());
    CHECK(cut_at_3mm > middle_layer_fills(uncut));

    SECTION("a new depth cuts the infill as made, not the pieces of the old cut")
    {
        config.set("flush_into_infill_depth", 5.);
        print.apply(model, config);
        CHECK(!print.objects().front()->is_step_done(posInfill));
        print.process();

        DynamicPrintConfig fresh_config = config;
        Print fresh;
        Model fresh_model;
        init_print({ make_cube(20, 20, 20) }, fresh, fresh_model, fresh_config);
        fresh.apply(fresh_model, fresh_config);
        fresh.process();
        CHECK(middle_layer_fills(print) == middle_layer_fills(fresh));
    }
    SECTION("turning the prime tower on brings back the whole infill")
    {
        config.set("enable_prime_tower", true);
        print.apply(model, config);
        CHECK(!print.objects().front()->is_step_done(posInfill));
        CHECK(!print.infill_cut_for_purge());
    }
}

// Slices `part` with walls and infill in different nozzles; a `zone` box, when there is one, goes on it as a
// modifier with purge_zone on.
static ScannedPrint slice_with_zone(const TriangleMesh &part, const TriangleMesh *zone, DynamicPrintConfig config)
{
    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{ part }, print, model, config, nullptr, false);
    if (zone != nullptr) {
        ModelVolume *modifier = model.objects.front()->add_volume(TriangleMesh(*zone), ModelVolumeType::PARAMETER_MODIFIER, false);
        modifier->config.set("purge_zone", true);
    }
    print.apply(model, config);
    return scan_gcode(Test::gcode(print));
}

static double min_wall_y(const ScannedPrint &scanned)
{
    double lowest = 1e9;
    for (const ExtrusionSegment &wall : scanned.outer_walls)
        lowest = std::min({ lowest, wall.from.y(), wall.to.y() });
    return lowest;
}

TEST_CASE("A purge zone on a thin part takes the purges on its side only", "[InfillPurge]")
{
    // 5 mm thick: nothing in it is 3 mm from both faces. The zone is the back half, y 2.5 to 5.
    const TriangleMesh slab = make_cube(20, 5, 20);
    TriangleMesh       back_half = make_cube(20, 2.5, 20);
    back_half.translate(0, 2.5, 0);
    const DynamicPrintConfig config = walls_and_infill_apart_config();

    const auto purges_in = [](const std::vector<ExtrusionSegment> &infill) {
        return std::count_if(infill.begin(), infill.end(), [](const ExtrusionSegment &segment) { return segment.tool == 1; });
    };

    const ScannedPrint without = slice_with_zone(slab, nullptr, config);
    REQUIRE(without.swaps > 10);
    CHECK(purges_in(without.sparse_infill) == 0);
    CHECK(purges_in(without.solid_infill) == 0);

    const ScannedPrint with = slice_with_zone(slab, &back_half, config);
    REQUIRE(with.swaps > 10);
    CHECK(purges_in(with.sparse_infill) + purges_in(with.solid_infill) > 0);
    const double front = min_wall_y(with);
    for (const auto *infill : { &with.sparse_infill, &with.solid_infill })
        for (const ExtrusionSegment &segment : *infill) {
            if (segment.tool != 1)
                continue;
            for (const Vec2d &point : { segment.from, segment.to }) {
                CAPTURE(point.x(), point.y(), segment.z, front);
                CHECK(point.y() >= front + 2.5 - WALL_SLACK);
            }
        }
}

TEST_CASE("Solid infill takes a purge only inside a purge zone", "[InfillPurge]")
{
    // At full density the inside of the cube is all solid infill, deep enough or not.
    DynamicPrintConfig config = walls_and_infill_apart_config();
    config.set_deserialize_strict({ { "sparse_infill_density", "100%" } });
    const TriangleMesh cube = make_cube(20, 20, 20);

    const ScannedPrint without = slice_with_zone(cube, nullptr, config);
    REQUIRE(!without.solid_infill.empty());
    CHECK(std::none_of(without.solid_infill.begin(), without.solid_infill.end(),
                       [](const ExtrusionSegment &segment) { return segment.tool == 1; }));

    TriangleMesh back_half = make_cube(20, 10, 20);
    back_half.translate(0, 10, 0);
    const ScannedPrint with  = slice_with_zone(cube, &back_half, config);
    const double       front = min_wall_y(with);
    size_t             purges = 0;
    for (const ExtrusionSegment &segment : with.solid_infill) {
        if (segment.tool != 1)
            continue;
        ++purges;
        for (const Vec2d &point : { segment.from, segment.to }) {
            CAPTURE(point.x(), point.y(), segment.z, front);
            CHECK(point.y() >= front + 10. - WALL_SLACK);
        }
    }
    CHECK(purges > 0);
}

// Layers of `print` whose support body, and whose support interface, a purge took over.
static std::pair<size_t, size_t> support_purge_layers(const Print &print)
{
    const PrintObject *object = print.objects().front();
    size_t             body = 0, interface = 0;
    for (const LayerTools &layer_tools : print.tool_ordering()) {
        auto &wiping = const_cast<LayerTools &>(layer_tools).wiping_extrusions();
        body += wiping.is_support_overridden(object);
        interface += wiping.is_support_interface_overridden(object);
    }
    return { body, interface };
}

TEST_CASE("With no tower a purge may take the support body but never its interface", "[InfillPurge]")
{
    // A 3 mm slab on a 6 mm pillar: nothing in it is 3 mm deep, and the slab's overhang needs support.
    TriangleMesh pillar = make_cube(6, 6, 10);
    pillar.translate(7, 7, 0);
    TriangleMesh slab = make_cube(20, 20, 3);
    slab.translate(0, 0, 10);
    DynamicPrintConfig config = walls_and_infill_apart_config();
    config.set_deserialize_strict({ { "enable_support", true }, { "support_type", "normal(auto)" },
                                    { "support_filament", 0 }, { "support_interface_filament", 0 },
                                    { "support_interface_top_layers", 2 } });

    const auto process = [&](bool into_support) {
        config.set("flush_into_support", into_support);
        auto  print = std::make_unique<Print>();
        Model model;
        init_print(std::vector<TriangleMesh>{ pillar }, *print, model, config, nullptr, false);
        model.objects.front()->add_volume(TriangleMesh(slab), ModelVolumeType::MODEL_PART, false);
        print->apply(model, config);
        print->process();
        REQUIRE(print->has_infill_purge());
        REQUIRE(!print->objects().front()->support_layers().empty());
        return support_purge_layers(*print);
    };

    const auto [body, interface] = process(true);
    CHECK(body > 0);
    CHECK(interface == 0);

    const auto [body_off, interface_off] = process(false);
    CHECK(body_off == 0);
    CHECK(interface_off == 0);
}

// A slab on a pillar: the slab's overhang needs support, and nothing is thick enough to prime in.
static void add_table(Model &model, double x)
{
    ModelObject *object = model.add_object();
    TriangleMesh pillar = make_cube(6, 6, 20);
    pillar.translate(17, 17, 0);
    TriangleMesh slab = make_cube(40, 40, 3);
    slab.translate(0, 0, 20);
    object->add_volume(std::move(pillar), ModelVolumeType::MODEL_PART, false);
    object->add_volume(std::move(slab), ModelVolumeType::MODEL_PART, false);
    object->add_instance()->set_offset(Vec3d(x, 80, 0));
}

struct SupportTurns { size_t possible{0}; size_t taken{0}; };

// Layers with a swap on them and a post of `object` that is thick enough to prime in, and how many of those the swap primed in.
static SupportTurns support_turns(const Print &print, const PrintObject *object)
{
    SupportTurns turns;
    for (const LayerTools &layer_tools : print.tool_ordering()) {
        const SupportLayer *support = object->get_support_layer_at_printz(layer_tools.print_z, EPSILON);
        if (layer_tools.extruders.size() < 2 || support == nullptr)
            continue;
        const std::vector<SupportPost> posts = support_posts(*object, *support);
        if (std::none_of(posts.begin(), posts.end(), [](const SupportPost &post) {
                double volume = 0.;
                for (const ExtrusionEntity *line : post)
                    volume += line->total_volume();
                return volume >= 15.;
            }))
            continue;
        ++turns.possible;
        turns.taken += const_cast<LayerTools &>(layer_tools).wiping_extrusions().is_support_overridden(object);
    }
    return turns;
}

static DynamicPrintConfig support_purge_only_config()
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    config.set_deserialize_strict({ { "flush_into_infill", false }, { "flush_into_support", true }, { "enable_support", true },
                                    { "support_filament", 0 }, { "support_interface_filament", 0 },
                                    // Thick lines and branches, or these small supports have no post a prime fits in.
                                    { "nozzle_diameter", "1" }, { "layer_height", 0.5 }, { "initial_layer_print_height", 0.5 },
                                    { "tree_support_branch_diameter", 14 }, { "tree_support_branch_diameter_organic", 14 },
                                    { "tree_support_wall_count", 1 }, { "prime_volume", 15 },
                                    { "printable_area", "0x0,250x0,250x250,0x250" },
                                    // Has to be turned off for this by itself, or few support layers meet a swap.
                                    { "independent_support_layer_height", true } });
    return config;
}

TEST_CASE("Every kind of support takes the purge with only its own setting on", "[InfillPurge]")
{
    struct Kind { const char *type, *style, *pattern; };
    const Kind kind = GENERATE(Kind{ "normal(auto)", "grid", "rectilinear" }, Kind{ "normal(auto)", "snug", "honeycomb" },
                               Kind{ "normal(auto)", "grid", "honeycomb-walls" }, Kind{ "tree(auto)", "default", "default" },
                               Kind{ "tree(auto)", "default", "hollow" }, Kind{ "tree(auto)", "organic", "default" },
                               Kind{ "tree(auto)", "tree_slim", "hollow" }, Kind{ "tree(auto)", "tree_strong", "hollow" },
                               Kind{ "tree(auto)", "tree_hybrid", "rectilinear" });
    CAPTURE(kind.type, kind.style, kind.pattern);
    DynamicPrintConfig config = support_purge_only_config();
    config.set_deserialize_strict({ { "support_type", kind.type }, { "support_style", kind.style }, { "support_base_pattern", kind.pattern } });
    Print print;
    Model model;
    add_table(model, 60);
    print.apply(model, config);
    print.process();
    const SupportTurns turns = support_turns(print, print.objects().front());
    CHECK(turns.possible > 20);
    CHECK(turns.taken == turns.possible);
}

TEST_CASE("Each model decides by itself whether its support takes purges", "[InfillPurge]")
{
    const bool by_default = GENERATE(true, false);
    const int  chosen     = GENERATE(0, 1, 2);
    CAPTURE(by_default, chosen);
    DynamicPrintConfig config = support_purge_only_config();
    config.set_deserialize_strict({ { "support_type", "tree(auto)" }, { "flush_into_support", by_default } });
    Print print;
    Model model;
    for (int number = 0; number < 3; ++number) {
        add_table(model, 10. + 75. * number);
        // One model on, set on the model itself; the others off, set on the model or left at the plate's setting.
        if (number == chosen || by_default)
            model.objects.back()->config.set("flush_into_support", number == chosen);
    }
    print.apply(model, config);
    print.process();
    REQUIRE(print.objects().size() == 3);
    for (const PrintObject *object : print.objects()) {
        const bool         is_chosen = object->model_object() == print.model().objects[chosen];
        const SupportTurns turns     = support_turns(print, object);
        CAPTURE(is_chosen);
        CHECK(turns.possible > 20);
        CHECK(turns.taken == (is_chosen ? turns.possible : 0));
    }
}

TEST_CASE("A model's own setting primes as often as the plate's", "[InfillPurge]")
{
    struct Kind { const char *type, *style; };
    const Kind kind = GENERATE(Kind{ "normal(auto)", "grid" }, Kind{ "tree(auto)", "tree_slim" }, Kind{ "tree(auto)", "organic" });
    CAPTURE(kind.type, kind.style);
    const auto turns = [&kind](bool on_the_model) {
        DynamicPrintConfig config = support_purge_only_config();
        config.set_deserialize_strict({ { "support_type", kind.type }, { "support_style", kind.style }, { "flush_into_support", !on_the_model } });
        Print print;
        Model model;
        add_table(model, 60.);
        if (on_the_model)
            model.objects.back()->config.set("flush_into_support", true);
        print.apply(model, config);
        print.process();
        return support_turns(print, print.objects().front());
    };
    const SupportTurns plate = turns(false), own = turns(true);
    CHECK(plate.taken > 20);
    CHECK(own.possible == plate.possible);
    CHECK(own.taken == plate.taken);
}

TEST_CASE("Organic trees get Honeycomb instead of walls", "[HoneycombWalls]")
{
    const auto support_volume = [](const char *pattern) {
        DynamicPrintConfig config = support_purge_only_config();
        config.set_deserialize_strict({ { "support_type", "tree(auto)" }, { "support_style", "organic" }, { "support_base_pattern", pattern } });
        Print print;
        Model model;
        add_table(model, 60.);
        print.apply(model, config);
        print.process();
        double volume = 0.;
        for (const SupportLayer *layer : print.objects().front()->support_layers())
            volume += layer->support_fills.total_volume();
        return volume;
    };
    const double honeycomb = support_volume("honeycomb");
    CHECK(honeycomb > 0.);
    CHECK(support_volume("honeycomb-walls") == honeycomb);
}

TEST_CASE("A model without support primes in the support of another one", "[InfillPurge]")
{
    DynamicPrintConfig config = support_purge_only_config();
    config.set_deserialize_strict({ { "support_type", "tree(auto)" } });
    const auto short_swaps = [&config](bool with_table) {
        Print print;
        Model model;
        ModelObject *cube = model.add_object();
        cube->add_volume(make_cube(10, 10, 10), ModelVolumeType::MODEL_PART, false);
        cube->add_instance()->set_offset(Vec3d(40, 80, 0));
        if (with_table)
            add_table(model, 90);
        print.apply(model, config);
        print.process();
        return print.purge_block_plan().short_swaps;
    };
    const size_t alone = short_swaps(false);
    REQUIRE(alone > 10);
    CHECK(short_swaps(true) < alone);
}

TEST_CASE("A swap primes in a thick post and leaves the thin ones alone", "[InfillPurge]")
{
    // 4 trunks of 10 mm3 in two collections, and an interface that is nobody's to take.
    const auto line = [](double length, ExtrusionRole role = erSupportMaterial) {
        ExtrusionPath path(role, 0.1, 0.42f, 0.2f);
        path.polyline = Polyline3(Polyline({ { 0, 0 }, { scaled(length), 0 } }));
        return path;
    };
    ExtrusionEntityCollection support;
    for (int trunk = 0; trunk < 2; ++trunk) {
        ExtrusionEntityCollection walls;
        walls.append(line(100.));
        walls.append(line(100.));
        support.append(walls);
    }
    support.append(line(500., erSupportMaterialInterface));

    const auto lines = support_body_lines(support, 0);
    REQUIRE(lines.size() == 4);
    CHECK(support_body_lines(support, 1).front() == lines[2]);

    // A post of 10 mm3, one of 30. The thin one is never taken, however little is wanted beyond it.
    const std::vector<SupportPost> posts{ { lines[0] }, { lines[1], lines[2], lines[3] } };
    CHECK(take_support_share(posts, 15.) == std::vector<const ExtrusionEntity *>{ lines[1], lines[2] });
    CHECK(take_support_share(posts, 100.) == std::vector<const ExtrusionEntity *>{ lines[1], lines[2], lines[3] });
    CHECK(take_support_share({ { lines[0] } }, 15.).empty());
    // Also when less is wanted: what is left of a purge says nothing about how much a post has to hold.
    CHECK(take_support_share(posts, 8.) == std::vector<const ExtrusionEntity *>{ lines[1] });
    CHECK(take_support_share({}, 15.).empty());
}

TEST_CASE("A long line of support is cut into pieces a prime fits in", "[InfillPurge]")
{
    // 95 mm3 in one zig-zag, the way normal supports draw a layer, and an outline that is short enough already.
    Polyline zigzag;
    for (int run = 0; run < 19; ++run) {
        zigzag.points.emplace_back(scaled(run % 2 ? 50. : 0.), scaled(2.5 * run));
        zigzag.points.emplace_back(scaled(run % 2 ? 0. : 50.), scaled(2.5 * run));
    }
    ExtrusionPath body(erSupportMaterial, 0.1, 0.42f, 0.2f), outline = body, interface(erSupportMaterialInterface, 0.1, 0.42f, 0.2f);
    body.polyline      = Polyline3(zigzag);
    interface.polyline = body.polyline;
    outline.polyline   = Polyline3(Polyline({ { 0, 0 }, { scaled(200.), 0 } }));
    ExtrusionEntityCollection support, island;
    island.no_sort = true;
    island.append(outline);
    island.append(body);
    support.append(island);
    support.append(interface);
    const double volume = support.total_volume();

    CHECK(split_support_lines(support, 15.));
    REQUIRE(support.entities.size() == 2);
    const auto &cut = *static_cast<const ExtrusionEntityCollection *>(support.entities.front());
    CHECK(cut.no_sort);
    CHECK_THAT(support.total_volume(), Catch::Matchers::WithinRel(volume, 1e-4));
    REQUIRE(cut.entities.size() > 5);
    CHECK_THAT(cut.entities.front()->total_volume(), Catch::Matchers::WithinRel(outline.total_volume(), 1e-4));
    for (size_t piece = 1; piece < cut.entities.size(); ++piece) {
        CHECK(cut.entities[piece]->total_volume() >= 15.);
        CHECK(cut.entities[piece]->total_volume() < 30.);
        if (piece > 1)
            CHECK(cut.entities[piece]->first_point() == cut.entities[piece - 1]->last_point());
    }
    // Neither the interface nor what has been cut already.
    CHECK(support.entities.back()->total_volume() == interface.total_volume());
    CHECK_FALSE(split_support_lines(support, 15.));
}

TEST_CASE("Support lines that stand together make one post", "[InfillPurge]")
{
    const auto line = [](double x, double y) {
        ExtrusionPath path(erSupportMaterial, 0.1, 0.42f, 0.2f);
        path.polyline = Polyline3(Polyline({ { scaled(x), scaled(y) }, { scaled(x + 5.), scaled(y) } }));
        return path;
    };
    const ExtrusionPath first = line(0, 0), beside = line(0, 2.5), far = line(20, 0);
    const std::vector<const ExtrusionEntity *> lines{ &first, &beside, &far };
    const auto sizes = [&lines](double gap) {
        std::multiset<size_t> counts;
        for (const SupportPost &post : support_posts(lines, gap))
            counts.insert(post.size());
        return counts;
    };
    CHECK(sizes(1.) == std::multiset<size_t>{ 1, 1, 1 });
    CHECK(sizes(3.5) == std::multiset<size_t>{ 1, 2 });
    CHECK(support_posts({}, 1.).empty());
}

TEST_CASE("Every swap on a layer primes in the support, which still gets printed whole", "[InfillPurge]")
{
    // Three 5 mm posts in their own filaments carry a slab with a wide overhang. Nothing is thick enough to prime in.
    DynamicPrintConfig config = multifilament_config(3, {
        { "single_extruder_multi_material", false }, { "enable_prime_tower", false }, { "flush_into_infill", true },
        { "flush_into_infill_depth", 3 }, { "prime_volume", 5 }, { "enable_support", true }, { "support_type", "tree(auto)" }, { "support_style", "tree_slim" },
        { "support_filament", 0 }, { "support_interface_filament", 0 }, { "skirt_loops", 0 }, { "brim_type", "no_brim" } });
    struct Sliced { std::map<int, double> support_by_tool; double support{0.}; size_t short_swaps{0}; };
    const auto slice = [&config](bool into_support, bool into_infill = true) {
        config.set("flush_into_support", into_support);
        config.set("flush_into_infill", into_infill);
        // Asked for only where it gets turned off again: support that takes a purge has to share the part's layers.
        config.set("independent_support_layer_height", into_support);
        Print print;
        Model model;
        const auto post = [](int number) {
            TriangleMesh mesh = make_cube(5, 5, 10);
            mesh.translate(4.f + 14.f * number, 17.f, 0.f);
            return mesh;
        };
        // The first mesh is what gets set down on the bed, so that has to be a post.
        init_print(std::vector<TriangleMesh>{ post(0) }, print, model, config, nullptr, false);
        ModelObject *object = model.objects.front();
        object->volumes.front()->config.set("extruder", 1);
        for (int number = 1; number < 3; ++number)
            object->add_volume(post(number), ModelVolumeType::MODEL_PART, false)->config.set("extruder", number + 1);
        TriangleMesh slab = make_cube(40, 40, 2);
        slab.translate(0, 0, 10);
        object->add_volume(std::move(slab), ModelVolumeType::MODEL_PART, false);
        print.apply(model, config);
        Sliced      sliced;
        std::string type;
        int         tool = 0;
        GCodeReader parser;
        const std::string gcode = Test::gcode(print);
        sliced.short_swaps = print.purge_block_plan().short_swaps;
        parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
            const std::string raw(line.raw());
            if (raw.rfind(";TYPE:", 0) == 0)
                type = raw.substr(6);
            else if (raw.size() == 2 && raw[0] == 'T' && std::isdigit(raw[1]))
                tool = raw[1] - '0';
            else if (type == "Support" && line.extruding(self) && line.dist_XY(self) > 0) {
                sliced.support += line.dist_XY(self);
                sliced.support_by_tool[tool] += line.dist_XY(self);
            }
        });
        return sliced;
    };

    const Sliced apart = slice(false), shared = slice(true);
    REQUIRE(apart.support > 0.);
    CAPTURE(apart.support, shared.support, apart.short_swaps, shared.short_swaps);
    // Nothing left out, nothing printed twice. The starts that move around a trunk change it a little.
    CHECK_THAT(shared.support, Catch::Matchers::WithinRel(apart.support, 0.02));
    CHECK(shared.support_by_tool.size() == 3);
    CHECK(shared.short_swaps < apart.short_swaps / 4);

    // The support setting has to do the same with the infill one off; it used to do nothing then.
    const Sliced support_only = slice(true, false);
    CHECK(support_only.support_by_tool.size() == 3);
    CHECK(support_only.short_swaps == shared.short_swaps);
    CHECK_THAT(support_only.support, Catch::Matchers::WithinRel(shared.support, 0.02));

    // With both off every change is reported.
    CHECK(slice(false, false).short_swaps >= apart.short_swaps);
}

TEST_CASE("With no tower an object set to be flushed into takes the purges", "[InfillPurge]")
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    config.set("flush_into_infill", false);
    const auto short_swaps = [&config](bool into_second) {
        Print print;
        Model model;
        init_print({ make_cube(20, 20, 10), make_cube(20, 20, 10) }, print, model, config);
        model.objects.back()->config.set("flush_into_objects", into_second);
        print.apply(model, config);
        print.process();
        return print.purge_block_plan().short_swaps;
    };
    const size_t nowhere = short_swaps(false);
    REQUIRE(nowhere > 10);
    CHECK(short_swaps(true) < nowhere / 4);
}

TEST_CASE("A swap with nowhere to prime is reported for a nozzle per filament only", "[InfillPurge]")
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    config.set("flush_into_infill", false);
    const auto warned = [&config](bool one_nozzle) {
        config.set("single_extruder_multi_material", one_nozzle);
        Print print;
        Model model;
        init_print({ make_cube(20, 20, 10) }, print, model, config);
        print.apply(model, config);
        print.process();
        const auto warnings = print.step_state_with_warnings(psWipeTower).warnings;
        return std::any_of(warnings.begin(), warnings.end(), [](const PrintStateBase::Warning &warning) {
            return warning.current && warning.message_id == PrintStateBase::SlicingPurgeHasNoRoom; });
    };
    CHECK(warned(false));
    // One nozzle purges into the chute, and no flush setting asks for anything here.
    CHECK_FALSE(warned(true));
}

TEST_CASE("With no tower the first purge after a swap runs at the tower's purge speed", "[InfillPurge]")
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    config.set("wipe_tower_max_purge_speed", 20.);
    config.set_deserialize_strict({ { "sparse_infill_speed", "200" } });
    Print print;
    Model model;
    init_print({ make_cube(20, 20, 20) }, print, model, config);
    print.apply(model, config);
    const std::string gcode = Test::gcode(print);

    // The first infill move each nozzle makes after a swap, sparse or solid, is the start of its purge.
    std::string  type;
    bool         swapped = false;
    size_t       checked = 0;
    double       fastest_after = 0.;
    GCodeReader  parser;
    parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string raw(line.raw());
        if (raw.rfind(";TYPE:", 0) == 0)
            type = raw.substr(6);
        else if (raw.size() == 2 && raw[0] == 'T' && std::isdigit(raw[1]))
            swapped = true;
        else if (swapped && (type == "Sparse infill" || type == "Internal solid infill") && line.extruding(self) && line.dist_XY(self) > 0) {
            ++checked;
            CAPTURE(self.z(), raw, checked);
            CHECK(line.new_F(self) <= 20. * 60. + 1.);
            swapped = false;
        } else if (!swapped && type == "Sparse infill" && line.extruding(self) && line.dist_XY(self) > 0)
            fastest_after = std::max(fastest_after, double(line.new_F(self)));
    });
    CHECK(checked > 5);
    // Once the purge is done the infill gets its own speed back.
    CHECK(fastest_after > 20. * 60. + 1.);
}

// Filament each nozzle still owes when it starts to print again after a swap, in mm, for every swap.
static std::vector<double> owed_after_swaps(const DynamicPrintConfig &config)
{
    Print print;
    Model model;
    init_print({ make_cube(20, 20, 20) }, print, model, config);
    print.apply(model, config);
    std::map<int, double> owed;
    int                   tool = 0;
    bool                  swapped = false;
    std::vector<double>   found;
    GCodeReader parser;
    parser.parse_buffer(Test::gcode(print), [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string raw(line.raw());
        if (raw.size() == 2 && raw[0] == 'T' && std::isdigit(raw[1])) {
            swapped = tool != raw[1] - '0';
            tool    = raw[1] - '0';
        } else if (line.has_e() && line.dist_XY(self) == 0)
            owed[tool] -= line.dist_E(self);
        else if (line.extruding(self)) {
            if (swapped && owed.count(tool))
                found.push_back(owed[tool]);
            swapped    = false;
            owed[tool] = 0.; // the next swap only answers for its own retraction
        } else if (line.has_e())
            owed[tool] -= line.dist_E(self); // wiping back over the line
    });
    return found;
}

static double most_owed_after_a_swap(const DynamicPrintConfig &config, size_t &returns)
{
    const std::vector<double> owed = owed_after_swaps(config);
    returns = owed.size();
    return owed.empty() ? 0. : *std::max_element(owed.begin(), owed.end());
}

TEST_CASE("A swapped-in nozzle comes back full when there is no tower to fill it", "[InfillPurge]")
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    // The Creator 5 Pro's own numbers.
    config.set_deserialize_strict({ { "retract_length_toolchange", "3,3" }, { "retract_restart_extra_toolchange", "-0.8,-0.8" },
                                    { "retraction_length", "0.8,0.8" }, { "use_relative_e_distances", "1" } });
    size_t returns = 0;
    CHECK_THAT(most_owed_after_a_swap(config, returns), Catch::Matchers::WithinAbs(0., 0.01));
    CHECK(returns > 20);

    // One nozzle for all filaments: the printer's change macro fills it, the profile's number stands.
    config.set("single_extruder_multi_material", true);
    CHECK_THAT(most_owed_after_a_swap(config, returns), Catch::Matchers::WithinAbs(0.8, 0.01));

    // So it does with a tower.
    config.set("single_extruder_multi_material", false);
    config.set("enable_prime_tower", true);
    config.set_deserialize_strict({ { "wipe_tower_x", "20" }, { "wipe_tower_y", "20" } }); // on the test plate
    CHECK_THAT(most_owed_after_a_swap(config, returns), Catch::Matchers::WithinAbs(0.8, 0.01));
}

TEST_CASE("A purge block holds every swap of its busiest layer and stands wide enough for its height", "[InfillPurge]")
{
    const double prime = 15., layer = 0.2;
    for (const size_t swaps : { 1u, 3u, 6u }) {
        const double side = purge_block_side(swaps, prime, layer, 10.);
        CAPTURE(swaps, side);
        // The infill inside the walls, at the density the block is given, holds all of that layer's primes.
        CHECK((side - 2.) * (side - 2.) * layer * PURGE_BLOCK_INFILL_DENSITY >= swaps * prime);
        CHECK(side >= 15.);
    }
    CHECK(purge_block_side(6, prime, layer, 10.) > purge_block_side(1, prime, layer, 10.));
    // A tall one gets a wider foot, but the bed limits it.
    CHECK(purge_block_side(1, prime, layer, 120.) >= 30.);
    CHECK(purge_block_side(1, prime, layer, 1000.) <= 60.);
}

TEST_CASE("A purge block goes beside the parts, clear of them and of kept-clear areas", "[InfillPurge]")
{
    const BoundingBoxf plate(Vec2d(0, 0), Vec2d(256, 256));
    const auto clear_of = [](const Vec2d &centre, double side, const BoundingBoxf &other, double gap) {
        return centre.x() + side / 2. + gap <= other.min.x() + EPSILON || centre.x() - side / 2. - gap >= other.max.x() - EPSILON ||
               centre.y() + side / 2. + gap <= other.min.y() + EPSILON || centre.y() - side / 2. - gap >= other.max.y() - EPSILON;
    };

    SECTION("a part in the middle gets it on its right")
    {
        const BoundingBoxf part(Vec2d(100, 100), Vec2d(140, 140));
        const auto spot = purge_block_spot(plate, part, { part }, 20., 5.);
        REQUIRE(spot);
        CHECK(spot->x() == Catch::Approx(155.));
        CHECK(spot->y() == Catch::Approx(120.));
    }
    SECTION("a part against the right edge gets it on its left")
    {
        const BoundingBoxf part(Vec2d(220, 100), Vec2d(256, 140));
        const auto spot = purge_block_spot(plate, part, { part }, 20., 5.);
        REQUIRE(spot);
        CHECK(spot->x() < 220.);
        CHECK(clear_of(*spot, 20., part, 5.));
    }
    SECTION("a kept-clear corner and a second part are stepped around")
    {
        const BoundingBoxf part(Vec2d(100, 100), Vec2d(140, 140));
        const BoundingBoxf other(Vec2d(146, 90), Vec2d(180, 150));
        const BoundingBoxf corner(Vec2d(220, 0), Vec2d(256, 12));
        const auto spot = purge_block_spot(plate, part, { part, other, corner }, 20., 5.);
        REQUIRE(spot);
        for (const BoundingBoxf &taken : { part, other, corner })
            CHECK(clear_of(*spot, 20., taken, 5.));
        CHECK(spot->x() - 10. >= 0.);
        CHECK(spot->x() + 10. <= 256.);
    }
    SECTION("a full plate has no spot")
    {
        const BoundingBoxf part(Vec2d(0, 0), Vec2d(256, 256));
        CHECK(!purge_block_spot(plate, part, { part }, 20., 5.));
    }
}

TEST_CASE("Swaps near a cube's bottom and top call for a purge block, and the block takes them", "[InfillPurge]")
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    config.set_deserialize_strict({ { "skirt_loops", 0 }, { "brim_type", "no_brim" } });
    TriangleMesh cube = make_cube(20, 20, 20);

    // Without a block the bottom and top 3 mm have no deep infill to prime in.
    Print bare;
    Model bare_model;
    init_print(std::vector<TriangleMesh>{ cube }, bare, bare_model, config, nullptr, false);
    bare.apply(bare_model, config);
    bare.process();
    const PurgeBlockPlan plan = bare.purge_block_plan();
    CHECK(plan.short_swaps > 0);
    CHECK(plan.height > 17.);
    CHECK(plan.height <= 20.4 + EPSILON);
    CHECK(plan.most_swaps_on_a_layer >= 1);
    CHECK((plan.busiest_extruder == 0 || plan.busiest_extruder == 1));

    // A block beside it the way Plater::add_purge_block() makes one.
    const double side = purge_block_side(plan.most_swaps_on_a_layer, 10., 0.2, plan.height);
    TriangleMesh block = make_cube(side, side, plan.height);
    block.translate(30, 0, 0);
    std::vector<std::vector<ConfigBase::SetDeserializeItem>> block_settings(2);
    DynamicPrintConfig settings = purge_block_settings(plan.busiest_extruder);
    for (const std::string &key : settings.keys())
        block_settings[1].emplace_back(key, settings.opt_serialize(key));
    Print with_block;
    Model model;
    init_print(std::vector<TriangleMesh>{ cube, block }, with_block, model, config, &block_settings, false);
    REQUIRE(model.objects.size() == 2);
    // Dense only near the bottom and the top.
    REQUIRE(plan.short_heights.size() == 2);
    model.objects.back()->layer_config_ranges = purge_block_ranges(plan.short_heights, 0.2);
    with_block.apply(model, config);
    with_block.process();
    CAPTURE(with_block.purge_block_plan().height);
    CHECK(with_block.purge_block_plan().short_swaps == 0);

    const auto infill_at = [&with_block](double z) {
        double volume = 0.;
        for (const LayerRegion *region : with_block.objects().back()->get_layer_at_printz(z, 0.11)->regions())
            for (const ExtrusionEntity *fill : region->fills.entities)
                volume += fill->total_volume();
        return volume;
    };
    CHECK(infill_at(10.) > 0.);
    CHECK(infill_at(10.) < infill_at(1.) / 2.);
}

TEST_CASE("A purge block is dense only around the layers that need it", "[InfillPurge]")
{
    CHECK(purge_block_heights({}, 0.2).empty());

    const auto heights = purge_block_heights({ 0.2, 0.4, 3., 17.2, 17.4, 20. }, 0.2);
    REQUIRE(heights.size() == 2);
    CHECK(heights[0].first == 0.);
    CHECK_THAT(heights[0].second, Catch::Matchers::WithinAbs(3.2, 1e-9));
    // A millimetre of dense infill under the first purge up there.
    CHECK_THAT(heights[1].first, Catch::Matchers::WithinAbs(16., 1e-9));
    CHECK_THAT(heights[1].second, Catch::Matchers::WithinAbs(20.2, 1e-9));

    for (const auto &[height, settings] : purge_block_ranges(heights, 0.2)) {
        CHECK(settings.opt_float("layer_height") == 0.2);
        CHECK_THAT(settings.option("sparse_infill_density")->getFloat(),
                   Catch::Matchers::WithinAbs(PURGE_BLOCK_INFILL_DENSITY * 100., 1e-9));
    }
}

// A round trunk of support, one loop of 0.1 mm2 line.
static ExtrusionLoop trunk(double length, ExtrusionRole role = erSupportMaterial)
{
    ExtrusionPath path(role, 0.1, 0.42f, 0.2f);
    const double  side = length / 4.;
    path.polyline = Polyline3(Polyline({ { 0, 0 }, { scaled(side), 0 }, { scaled(side), scaled(side) }, { 0, scaled(side) }, { 0, 0 } }));
    return ExtrusionLoop(path);
}

TEST_CASE("After a swap the support starts on a big piece, and not always the same one", "[InfillPurge]")
{
    // 2, 15, 3 and 20 mm3, and an interface bigger than all of them.
    const ExtrusionLoop thin = trunk(20.), wide = trunk(150.), thin_too = trunk(30.), widest = trunk(200.);
    const ExtrusionLoop interface = trunk(900., erSupportMaterialInterface);
    const std::vector<const ExtrusionEntity *> pieces{ &interface, &thin, &wide, &thin_too, &widest };
    for (size_t turn = 0; turn < 6; ++turn) {
        const auto start = support_purge_start(pieces, turn);
        CAPTURE(turn);
        REQUIRE(start);
        CHECK(start->piece == (turn % 2 == 0 ? 2 : 4));
        // Each of them counts its own visits, so it never gets the same spot twice running.
        CHECK(start->visit == turn / 2);
    }

    // Nothing big: still not the thinnest.
    const ExtrusionLoop thinnest = trunk(5.);
    const std::vector<const ExtrusionEntity *> small{ &thinnest, &thin, &thin_too };
    for (size_t turn = 0; turn < 4; ++turn)
        CHECK(support_purge_start(small, turn)->piece != 0);

    CHECK(!support_purge_start({ &interface }, 0));
    CHECK(!support_purge_start({}, 0));
}

TEST_CASE("A purge that starts on a tree trunk sets off somewhere else each layer", "[InfillPurge]")
{
    // A 10 mm square with its anchor inside, the way tree supports draw a trunk.
    const auto     mm = [](double x, double y) { return Point(scaled(x), scaled(y)); };
    const Polyline line({ mm(2., .4), mm(.4, .4), mm(0., 0.), mm(0., 10.), mm(10., 10.), mm(10., 0.), mm(.06, 0.) });
    Points         starts;
    for (size_t turn = 0; turn < 5; ++turn) {
        const Polyline moved = trunk_purge_start(line, 0.42, turn);
        CAPTURE(turn);
        // Once around, without the anchor.
        CHECK_THAT(unscaled<double>(moved.length()), Catch::Matchers::WithinAbs(40., 0.1));
        CHECK(moved.first_point() == moved.last_point());
        for (const Point &corner : { mm(0., 0.), mm(0., 10.), mm(10., 10.), mm(10., 0.) })
            CHECK(std::count(moved.points.begin(), moved.points.end(), corner) >= 1);
        for (const Point &before : starts)
            CHECK(moved.first_point().distance_to(before) > scaled<double>(1.5));
        starts.push_back(moved.first_point());
    }

    // Not a way around: an open line, and one too short to be worth it.
    const Polyline open({ mm(0., 0.), mm(10., 0.), mm(10., 10.), mm(20., 10.) });
    CHECK(trunk_purge_start(open, 0.42, 3).points == open.points);
    const Polyline tiny({ mm(0., 0.), mm(1., 0.), mm(1., 1.), mm(0., .1) });
    CHECK(trunk_purge_start(tiny, 0.42, 3).points == tiny.points);
}

TEST_CASE("A purge that starts on a loop sets off somewhere else each layer", "[InfillPurge]")
{
    const ExtrusionLoop loop = trunk(40.);
    std::vector<Point>  starts;
    for (size_t turn = 0; turn < 5; ++turn) {
        const Point start = loop_purge_start(loop, turn);
        CHECK(start.distance_to(start.projection_onto(loop.as_polyline())) < scaled<double>(0.01));
        for (const Point &before : starts)
            CHECK((start - before).cast<double>().norm() > scaled<double>(1.5));
        starts.push_back(start);
    }
}

TEST_CASE("A prime tower needs no purge block", "[InfillPurge]")
{
    DynamicPrintConfig config = walls_and_infill_apart_config();
    config.set_deserialize_strict({ { "enable_prime_tower", 1 }, { "prime_tower_width", 35 }, { "wipe_tower_x", "120" },
                                    { "wipe_tower_y", "120" }, { "printable_area", "0x0,200x0,200x200,0x200" } });
    Print print;
    Model model;
    init_print({ make_cube(20, 20, 20) }, print, model, config);
    print.apply(model, config);
    print.process();
    CHECK(print.purge_block_plan().short_swaps == 0);
}

// A box on the plate in its own filament.
struct ColouredBox
{
    Vec3d at, size;
    int   filament;
};

static ModelObject *add_boxes(Model &model, const std::vector<ColouredBox> &boxes, const std::vector<Vec2d> &places)
{
    ModelObject *object = model.add_object();
    for (const ColouredBox &box : boxes) {
        TriangleMesh mesh = make_cube(box.size.x(), box.size.y(), box.size.z());
        mesh.translate(box.at.cast<float>());
        object->add_volume(std::move(mesh), ModelVolumeType::MODEL_PART, false)->config.set("extruder", box.filament);
    }
    for (const Vec2d &place : places)
        object->add_instance()->set_offset(Vec3d(place.x(), place.y(), 0.));
    return object;
}

// Four pillars in the filaments given carry a slab, `width` mm wide.
static std::vector<ColouredBox> coloured_table(double width, double height, const std::vector<int> &filaments = { 1, 2, 3, 4 })
{
    const double far = width - 5.;
    const Vec3d  pillar(5., 5., height);
    return { { { 0., 0., 0. }, pillar, filaments[0] }, { { far, 0., 0. }, pillar, filaments[1] },
             { { 0., far, 0. }, pillar, filaments[2] }, { { far, far, 0. }, pillar, filaments[3] },
             { { 0., 0., height }, { width, width, 1. }, filaments[0] } };
}

// A small cap on a thin post. Its supports are too thin to prime in.
static std::vector<ColouredBox> small_mushroom(double x, double y, double height)
{
    return { { { x + 5.5, y + 5.5, 0. }, { 3., 3., height }, 1 }, { { x, y, height }, { 14., 14., 1. }, 1 } };
}

static void append_boxes(std::vector<ColouredBox> &to, const std::vector<ColouredBox> &boxes) { to.insert(to.end(), boxes.begin(), boxes.end()); }

// Four nozzles with a filament each, no tower, and only the supports to prime in.
static DynamicPrintConfig four_nozzles_config()
{
    return multifilament_config(4, {
        { "single_extruder_multi_material", false }, { "enable_prime_tower", false }, { "flush_into_infill", false },
        { "flush_into_support", true }, { "prime_volume", 15 }, { "enable_support", true }, { "support_type", "normal(auto)" },
        { "support_base_pattern", "rectilinear" }, { "support_filament", 0 }, { "support_interface_filament", 0 },
        { "independent_support_layer_height", false }, { "layer_height", 0.2 }, { "initial_layer_print_height", 0.2 },
        { "skirt_loops", 0 }, { "brim_type", "no_brim" }, { "printable_area", "0x0,250x0,250x250,0x250" } });
}

struct SlicedPurges
{
    size_t swaps{ 0 };
    size_t short_swaps{ 0 };
    double block_height{ 0. };
    // For every fresh nozzle that started on support: how much stands together there, in mm3, and the nozzle before it.
    std::vector<double> support_starts;
    std::vector<int>    support_starts_after;
    // Millimetres of support by the 80 mm wide strip of the plate they are in.
    std::map<int, double> support_by_strip;

    size_t thin_starts() const { return std::count_if(support_starts.begin(), support_starts.end(), [](double volume) { return volume < 14.5; }); }
};

static SlicedPurges slice_purges(Model &model, const DynamicPrintConfig &config)
{
    Print print;
    print.apply(model, config);
    const std::string gcode = Test::gcode(print);
    SlicedPurges      sliced;
    sliced.swaps        = print.purge_block_plan().swaps;
    sliced.short_swaps  = print.purge_block_plan().short_swaps;
    sliced.block_height = print.purge_block_plan().height;

    // The support lines of one layer, and where fresh nozzles set down on them.
    Polylines           lines;
    std::vector<double> volumes;
    Points              starts;
    const double        gap = config.opt_float("support_base_pattern_spacing") + 1.;
    const auto          end_layer = [&]() {
        const ExPolygons posts = starts.empty() ? ExPolygons() : union_ex(offset(lines, scaled<float>(gap / 2.)));
        for (const Point &start : starts) {
            // A tiny line can end up just outside.
            const auto post = std::min_element(posts.begin(), posts.end(), [&start](const ExPolygon &a, const ExPolygon &b) {
                const auto away = [&start](const ExPolygon &post) { return post.contour.contains(start) ? 0. : start.distance_to(post.point_projection(start)); };
                return away(a) < away(b);
            });
            double volume = 0.;
            for (size_t idx = 0; idx < lines.size(); ++idx)
                if (post->contour.contains(lines[idx].first_point()))
                    volume += volumes[idx];
            sliced.support_starts.push_back(volume);
        }
        lines.clear();
        volumes.clear();
        starts.clear();
    };

    std::string type;
    int         tool = -1, before = -1;
    bool        fresh = false;
    double      height = 0.;
    GCodeReader parser;
    parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string raw(line.raw());
        if (raw.rfind(";TYPE:", 0) == 0)
            type = raw.substr(6);
        else if (raw.size() == 2 && raw[0] == 'T' && std::isdigit(raw[1])) {
            fresh  = tool >= 0 && tool != raw[1] - '0';
            before = tool;
            tool   = raw[1] - '0';
        } else if (line.extruding(self) && line.dist_XY(self) > 0) {
            if (self.z() > height + EPSILON) {
                end_layer();
                height = self.z();
            }
            if (type == "Support") {
                const Vec2d from(self.x(), self.y()), to(line.new_X(self), line.new_Y(self));
                sliced.support_by_strip[int(from.x() / 80.)] += (to - from).norm();
                lines.push_back(Polyline({ Point::new_scale(from.x(), from.y()), Point::new_scale(to.x(), to.y()) }));
                volumes.push_back(line.dist_E(self) * PI * 1.75 * 1.75 / 4.);
                if (fresh) {
                    starts.push_back(lines.back().first_point());
                    sliced.support_starts_after.push_back(before);
                }
            }
            fresh = false;
        }
    });
    end_layer();
    return sliced;
}

TEST_CASE("Normal supports feed every swap of a layer", "[InfillPurge]")
{
    struct Kind { const char *style, *pattern; };
    const Kind kind = GENERATE(Kind{ "grid", "rectilinear" }, Kind{ "grid", "rectilinear-grid" }, Kind{ "grid", "honeycomb" }, Kind{ "snug", "rectilinear" });
    CAPTURE(kind.style, kind.pattern);
    DynamicPrintConfig config = four_nozzles_config();
    config.set_deserialize_strict({ { "support_style", kind.style }, { "support_base_pattern", kind.pattern } });
    Model model;
    add_boxes(model, coloured_table(60., 10.), { { 40., 40. } });
    const SlicedPurges sliced = slice_purges(model, config);
    CAPTURE(sliced.swaps, sliced.short_swaps, sliced.support_starts.size());
    REQUIRE(sliced.swaps > 100);
    CHECK(sliced.short_swaps * 10 < sliced.swaps);
    CHECK(sliced.thin_starts() == 0);
}

TEST_CASE("A fresh nozzle starts on its own thick piece of support, never on what others left", "[InfillPurge]")
{
    // One object has nothing but room, the other one small supports as well. Which comes first must not matter.
    const bool room_first = GENERATE(true, false);
    CAPTURE(room_first);
    std::vector<ColouredBox> crowded = coloured_table(28., 8.);
    append_boxes(crowded, small_mushroom(40., 0., 8.));
    append_boxes(crowded, small_mushroom(40., 30., 8.));
    append_boxes(crowded, small_mushroom(0., 60., 8.));
    Model model;
    if (room_first)
        add_boxes(model, coloured_table(40., 8.), { { 20., 30. } });
    add_boxes(model, crowded, { { 100., 30. } });
    if (!room_first)
        add_boxes(model, coloured_table(40., 8.), { { 20., 30. } });
    const SlicedPurges sliced = slice_purges(model, four_nozzles_config());
    CAPTURE(sliced.swaps, sliced.short_swaps, sliced.support_starts.size(), sliced.thin_starts());
    REQUIRE(sliced.support_starts.size() > 50);
    CHECK(sliced.thin_starts() == 0);
}

TEST_CASE("The nozzle of the layer before can be missing from a layer", "[InfillPurge]")
{
    // Filaments 1 and 2 on one millimetre, 3 and 4 on the next. Then none of a layer's nozzles comes in warm.
    std::vector<ColouredBox> stripes;
    for (int step = 0; step < 8; ++step) {
        const int first = step % 2 == 0 ? 1 : 3;
        for (const ColouredBox &pillar : coloured_table(40., 1., { first, first + 1, first, first + 1 }))
            if (pillar.size.x() < 10.)
                stripes.push_back({ pillar.at + Vec3d(0., 0., step), pillar.size, pillar.filament });
    }
    stripes.push_back({ { 0., 0., 8. }, { 40., 40., 1. }, 1 });
    append_boxes(stripes, small_mushroom(50., 0., 8.));
    append_boxes(stripes, small_mushroom(50., 30., 8.));
    Model model;
    add_boxes(model, stripes, { { 40., 40. } });
    const SlicedPurges sliced = slice_purges(model, four_nozzles_config());
    CAPTURE(sliced.swaps, sliced.short_swaps, sliced.support_starts.size(), sliced.thin_starts());
    REQUIRE(sliced.support_starts.size() > 20);
    CHECK(sliced.thin_starts() == 0);
}

TEST_CASE("Copies share their supports out like separate parts do", "[InfillPurge]")
{
    // One layer of support of a copy holds two primes, and a layer needs three.
    const std::vector<Vec2d> places{ { 10., 40. }, { 90., 40. }, { 170., 40. } };
    const auto slice = [&places](bool copies, bool into_support) {
        DynamicPrintConfig config = four_nozzles_config();
        config.set("flush_into_support", into_support);
        Model model;
        if (copies)
            add_boxes(model, coloured_table(28., 8.), places);
        else
            for (const Vec2d &place : places)
                add_boxes(model, coloured_table(28., 8.), { place });
        return slice_purges(model, config);
    };
    const SlicedPurges copies = slice(true, true), parts = slice(false, true), whole = slice(true, false);
    CAPTURE(copies.swaps, copies.short_swaps, parts.short_swaps, whole.short_swaps);
    REQUIRE(whole.short_swaps > 50);
    CHECK(copies.short_swaps == parts.short_swaps);
    CHECK(copies.short_swaps * 4 < whole.short_swaps);
    CHECK(copies.thin_starts() == 0);
    // Every copy gets all of its support, once.
    REQUIRE(whole.support_by_strip.size() == 3);
    for (const auto &[strip, length] : whole.support_by_strip) {
        CAPTURE(strip);
        CHECK_THAT(copies.support_by_strip.at(strip), Catch::Matchers::WithinRel(length, 0.02));
    }
}

TEST_CASE("Infill that takes part of a purge does not send the nozzle to a thin support", "[InfillPurge]")
{
    std::vector<ColouredBox> boxes{ { { 0., 0., 0. }, { 18., 18., 12. }, 1 }, { { 18., 0., 0. }, { 4., 4., 12. }, 2 }, { { 18., 4., 0. }, { 4., 4., 12. }, 3 } };
    append_boxes(boxes, small_mushroom(40., 0., 12.));
    append_boxes(boxes, small_mushroom(40., 30., 12.));
    append_boxes(boxes, small_mushroom(0., 60., 12.));
    DynamicPrintConfig config = four_nozzles_config();
    config.set_deserialize_strict({ { "flush_into_infill", true }, { "flush_into_infill_depth", 3 }, { "sparse_infill_density", "40%" } });
    Model model;
    add_boxes(model, boxes, { { 60., 60. } });
    const SlicedPurges sliced = slice_purges(model, config);
    CAPTURE(sliced.swaps, sliced.short_swaps, sliced.support_starts.size(), sliced.thin_starts());
    REQUIRE(sliced.swaps > 50);
    CHECK(sliced.thin_starts() == 0);
}

// The texts of the warnings about swaps with too little room.
static std::vector<std::string> unprimed_warnings(const Print &print)
{
    std::vector<std::string> texts;
    for (const PrintStep step : { psWipeTower, psSkirtBrim })
        for (const PrintStateBase::Warning &warning : print.step_state_with_warnings(step).warnings)
            if (warning.current && warning.message.find("too little room to prime") != std::string::npos)
                texts.push_back(warning.message);
    return texts;
}

TEST_CASE("Parts printed one after the other are told that nothing primes", "[InfillPurge]")
{
    DynamicPrintConfig config = four_nozzles_config();
    config.set_deserialize_strict({ { "print_sequence", "by object" }, { "enable_support", false } });
    const auto slice = [&config](int second_filament) {
        auto  print = std::make_unique<Print>();
        Model model;
        const std::vector<ColouredBox> two_colours{ { { 0., 0., 0. }, { 10., 10., 4. }, 1 }, { { 10., 0., 0. }, { 10., 10., 4. }, second_filament } };
        add_boxes(model, two_colours, { { 30., 30. } });
        add_boxes(model, two_colours, { { 180., 180. } });
        print->apply(model, config);
        print->process();
        return print;
    };
    const auto print = slice(2);
    CHECK_FALSE(print->has_infill_purge());
    CHECK(print->purge_block_plan().short_swaps >= 20);
    // A block next to them could not be reached from the second part's turn, so none is offered.
    CHECK(print->purge_block_plan().height == 0.);
    const std::vector<std::string> warnings = unprimed_warnings(*print);
    REQUIRE(warnings.size() == 1);
    CHECK_THAT(warnings.front(), Catch::Matchers::ContainsSubstring("Print by layer"));

    CHECK(unprimed_warnings(*slice(1)).empty());

    // One nozzle for all filaments is flushed by the change itself.
    config.set("single_extruder_multi_material", true);
    CHECK(unprimed_warnings(*slice(2)).empty());
}

TEST_CASE("Supports that are too thin to prime in are named as the reason", "[InfillPurge]")
{
    std::vector<ColouredBox> boxes{ { { 0., 0., 0. }, { 10., 10., 6. }, 1 }, { { 10., 0., 0. }, { 10., 10., 6. }, 2 } };
    append_boxes(boxes, small_mushroom(40., 0., 6.));
    DynamicPrintConfig config = four_nozzles_config();
    const auto text = [&config, &boxes]() {
        Print print;
        Model model;
        add_boxes(model, boxes, { { 60., 60. } });
        print.apply(model, config);
        print.process();
        const std::vector<std::string> warnings = unprimed_warnings(print);
        return warnings.size() == 1 ? warnings.front() : std::string();
    };
    CHECK_THAT(text(), Catch::Matchers::ContainsSubstring("supports are too thin") && Catch::Matchers::ContainsSubstring("Honeycomb walls"));
    // Nobody needs to hear about what the plate already has.
    config.set_deserialize_strict("support_base_pattern", "honeycomb-walls");
    CHECK_THAT(text(), Catch::Matchers::ContainsSubstring("supports are too thin") && !Catch::Matchers::ContainsSubstring("Honeycomb walls"));
    config.set("flush_into_support", false);
    const std::string without = text();
    CHECK_FALSE(without.empty());
    CHECK_THAT(without, !Catch::Matchers::ContainsSubstring("supports are too thin"));
}

TEST_CASE("The interface filament ruins a prime only in the nozzle it was in", "[InfillPurge]")
{
    // Steps get their interface at many heights, beside a table with room for every prime.
    std::vector<ColouredBox> boxes = coloured_table(60., 12.);
    boxes.push_back({ { 0., 64., 0. }, { 84., 6., 12. }, 1 });
    for (int step = 0; step < 8; ++step)
        boxes.push_back({ { step * 8., 69.5, 3. + step }, { 8., 25., 1. }, 1 });
    const auto slice = [&boxes](int interface_filament) {
        DynamicPrintConfig config = four_nozzles_config();
        config.set_deserialize_strict({ { "support_interface_filament", interface_filament }, { "support_interface_top_layers", 2 },
                                        { "support_threshold_angle", 40 } });
        Model model;
        add_boxes(model, boxes, { { 40., 40. } });
        return slice_purges(model, config);
    };
    const SlicedPurges plain = slice(0), with_interface = slice(2);
    CAPTURE(plain.swaps, plain.short_swaps, with_interface.swaps, with_interface.short_swaps);
    REQUIRE(with_interface.swaps > 100);
    // Only the swaps to the interface filament itself have no support to prime in.
    size_t after_interface = std::count(with_interface.support_starts_after.begin(), with_interface.support_starts_after.end(), 1);
    CHECK(after_interface > 40);
}

TEST_CASE("Changing the head with nothing to prime in is reported on a printer that flushes in the chute", "[InfillPurge]")
{
    // Two nozzles that both change filaments, one filament loaded in each.
    const auto short_swaps = [](const char *filament_map, bool tower = false) {
        DynamicPrintConfig config = walls_and_infill_apart_config();
        config.set_deserialize_strict({ { "nozzle_diameter", "0.4,0.4" }, { "single_extruder_multi_material", true }, { "flush_into_infill", false },
                                        { "printer_extruder_id", "1,2" }, { "printer_extruder_variant", "Direct Drive Standard;Direct Drive Standard" },
                                        { "extruder_printable_height", "0,0" },
                                        { "flush_into_support", false }, { "filament_map_mode", "Manual" }, { "filament_map", filament_map },
                                        { "enable_prime_tower", tower } });
        size_flush_to_nozzles(config);
        Print print;
        Model model;
        init_print({ make_cube(20, 20, 6) }, print, model, config);
        print.apply(model, config);
        print.process();
        CHECK(unprimed_warnings(print).size() == (print.purge_block_plan().short_swaps > 0 ? 1 : 0));
        return print.purge_block_plan().short_swaps;
    };
    CHECK(short_swaps("1,2") > 20);
    // Both filaments in one head: its change flushes in the chute.
    CHECK(short_swaps("1,1") == 0);
}

TEST_CASE("A nozzle that starts on its own support primes there", "[InfillPurge]")
{
    const auto slice = [](int support_filament) {
        DynamicPrintConfig config = four_nozzles_config();
        config.set("support_filament", support_filament);
        Model model;
        add_boxes(model, coloured_table(60., 8., { 1, 2, 1, 2 }), { { 40., 40. } });
        return slice_purges(model, config);
    };
    const SlicedPurges own = slice(2);
    CAPTURE(own.swaps, own.short_swaps);
    REQUIRE(own.swaps >= 40);
    // Half of the swaps are to the filament the support is printed in.
    CHECK(own.short_swaps * 10 < own.swaps * 7);
    CHECK(own.short_swaps * 10 > own.swaps * 3);
}

TEST_CASE("Support cut for a purge is made again whole when the purge changes", "[InfillPurge]")
{
    DynamicPrintConfig config = four_nozzles_config();
    Print print;
    Model model;
    add_boxes(model, coloured_table(60., 6.), { { 40., 40. } });
    const auto lines = [&print]() {
        size_t count = 0;
        for (const SupportLayer *layer : print.objects().front()->support_layers())
            count += support_body_lines(layer->support_fills, 0).size();
        return count;
    };
    config.set("flush_into_support", false);
    print.apply(model, config);
    print.process();
    CHECK_FALSE(print.support_cut_for_purge());
    const size_t whole = lines();
    config.set("flush_into_support", true);
    print.apply(model, config);
    print.process();
    REQUIRE(print.support_cut_for_purge());
    CHECK(lines() > whole);

    const std::string changed = GENERATE("flush_into_support", "enable_prime_tower", "prime_volume");
    CAPTURE(changed);
    if (changed == "prime_volume")
        config.set("prime_volume", 40.);
    else
        config.set(changed, changed == "enable_prime_tower");
    print.apply(model, config);
    CHECK_FALSE(print.objects().front()->is_step_done(posSupportMaterial));
}

TEST_CASE("The extra after a swap does not depend on how much is retracted while wiping", "[InfillPurge]")
{
    const std::string before_wipe = GENERATE("0%", "70%", "100%");
    const bool        wipe        = GENERATE(true, false);
    const double      extra       = GENERATE(-0.8, 0.4);
    CAPTURE(before_wipe, wipe, extra);
    DynamicPrintConfig config = walls_and_infill_apart_config();
    const auto both = [](const std::string &value) { return value + "," + value; };
    config.set_deserialize_strict({ { "retract_length_toolchange", "3,3" }, { "retract_restart_extra_toolchange", both(std::to_string(extra)) },
                                    { "retraction_length", "0.8,0.8" }, { "use_relative_e_distances", "1" }, { "wipe", wipe ? "1,1" : "0,0" },
                                    { "retract_before_wipe", both(before_wipe) } });
    const auto check = [&config](double wanted) {
        std::vector<double> owed = owed_after_swaps(config);
        REQUIRE(owed.size() > 8);
        // The first time each nozzle comes in it was never put away before.
        owed.erase(owed.begin(), owed.begin() + 2);
        CAPTURE(wanted, owed);
        CHECK(std::all_of(owed.begin(), owed.end(), [wanted](double mm) { return std::abs(mm - wanted) < 0.01; }));
    };
    // A negative extra is dropped where nothing fills the nozzle, a positive one stands.
    check(std::min(0., -extra));

    config.set("enable_prime_tower", true);
    config.set_deserialize_strict({ { "wipe_tower_x", "20" }, { "wipe_tower_y", "20" } });
    check(-extra);
}
