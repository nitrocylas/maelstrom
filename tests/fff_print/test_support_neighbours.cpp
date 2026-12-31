#include <catch2/catch_all.hpp>

#include <algorithm>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

#include <tbb/parallel_for.h>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_helpers.hpp"

using namespace Slic3r::Test;
using namespace Slic3r;

namespace {

constexpr double CAP        = 40.;  // mm, the width of a mushroom
constexpr double CAP_BOTTOM = 30.;
constexpr double ROW        = 150.; // y of all parts

// A cap on a post, tall enough for the trees to lean out from under it.
TriangleMesh mushroom()
{
    TriangleMesh post = make_cube(10, 10, CAP_BOTTOM + 1.);
    TriangleMesh cap  = make_cube(CAP, CAP, 2);
    post.translate(-5.f, -5.f, 0.f);
    cap.translate(float(-0.5 * CAP), float(-0.5 * CAP), float(CAP_BOTTOM));
    post.merge(cap);
    return post;
}

// Two walls at a right angle under a plate of the same shape, open towards +x +y.
TriangleMesh corner_shelf()
{
    TriangleMesh mesh = make_cube(8, 60, 31);
    TriangleMesh wall = make_cube(59, 8, 31);
    TriangleMesh top_a = make_cube(25, 60, 2), top_b = make_cube(60, 25, 2);
    wall.translate(1.f, 0.f, 0.f);
    top_a.translate(0.f, 0.f, 30.f);
    top_b.translate(0.f, 0.f, 30.f);
    mesh.merge(wall);
    mesh.merge(top_a);
    mesh.merge(top_b);
    return mesh;
}

DynamicPrintConfig neighbour_config(const std::string &style)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "printable_area",             "0x0,300x0,300x300,0x300" },
        { "enable_support",             1 },
        { "support_type",               "tree(auto)" },
        { "support_style",              style },
        { "raft_first_layer_expansion", 5 },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "skirt_loops",                0 },
        { "brim_type",                  "no_brim" },
    });
    return config;
}

// Parts in a row on the bed, sliced as often as they are moved.
struct Plate
{
    DynamicPrintConfig config;
    Slic3r::Model      model;
    Slic3r::Print      print;

    Plate(const std::string &style, std::vector<TriangleMesh> meshes, const std::vector<double> &places) : config(neighbour_config(style))
    {
        init_print(std::move(meshes), print, model, config, nullptr, false);
        for (size_t i = 0; i < places.size(); ++i)
            move(i, places[i]);
    }
    void move(size_t object, double x, double y = ROW) { place(model.objects[object]->instances.front(), x, y); }
    static void place(ModelInstance *instance, double x, double y = ROW) { instance->set_offset(Vec3d(x, y, instance->get_offset().z())); }
    void slice()
    {
        print.apply(model, config);
        print.process();
    }
    const PrintObject &object(size_t idx) const { return *print.objects()[idx]; }
    size_t supports_made(size_t idx) const { return object(idx).step_state_with_timestamp(posSupportMaterial).timestamp; }
    std::vector<std::string> warnings() const
    {
        std::vector<std::string> out;
        for (const PrintObject *object : print.objects())
            for (const auto &warning : object->step_state_with_warnings(posSupportMaterial).warnings)
                if (warning.current)
                    out.push_back(warning.message);
        return out;
    }
};

Points support_points(const PrintObject &object)
{
    Points points;
    for (const SupportLayer *layer : object.support_layers())
        layer->support_fills.collect_points(points);
    return points;
}

bool same_supports(const PrintObject &a, const PrintObject &b)
{
    const Points points = support_points(a);
    REQUIRE(points.size() > 100);
    return points == support_points(b);
}

// What the lines of every support layer cover.
std::vector<ExPolygons> plastic(const PrintObject &object)
{
    std::vector<ExPolygons> areas(object.support_layers().size());
    tbb::parallel_for(size_t(0), areas.size(), [&](size_t idx) {
        areas[idx] = union_ex(object.support_layers()[idx]->support_fills.polygons_covered_by_width());
    });
    return areas;
}

double area_mm2(const ExPolygons &area) { return Slic3r::area(area) * SCALING_FACTOR * SCALING_FACTOR; }

// How much of the supports of `a` lies in `b` or in its supports, over all layers. The layers of these tests all line up.
double in_each_other(const PrintObject &a, const Point &at_a, const PrintObject &b, const Point &at_b)
{
    const std::vector<ExPolygons> areas_a = plastic(a), areas_b = plastic(b);
    std::vector<double> shared(areas_a.size(), 0.);
    tbb::parallel_for(size_t(0), areas_a.size(), [&](size_t idx) {
        const SupportLayer *layer = a.support_layers()[idx];
        if (areas_a[idx].empty())
            return;
        const double middle = layer->print_z - 0.5 * layer->height;
        auto add = [&](const Layer *other, const ExPolygons &area) {
            if (other->bottom_z() < middle && other->print_z > middle) {
                ExPolygons there = area;
                translate(there, at_b - at_a);
                shared[idx] += area_mm2(intersection_ex(areas_a[idx], there));
            }
        };
        for (size_t other = 0; other < areas_b.size(); ++other)
            add(b.support_layers()[other], areas_b[other]);
        for (const Layer *other : b.layers())
            add(other, other->lslices);
    });
    return std::accumulate(shared.begin(), shared.end(), 0.);
}

double in_each_other(const Plate &plate, const Plate &other_plate, size_t a, size_t b)
{
    const PrintObject &object_a = plate.object(a), &object_b = other_plate.object(b);
    const Point at_a = object_a.instances().front().shift, at_b = object_b.instances().front().shift;
    return in_each_other(object_a, at_a, object_b, at_b) + in_each_other(object_b, at_b, object_a, at_a);
}

// The area held right below the cap.
double held_mm2(const PrintObject &object)
{
    ExPolygons held;
    for (const SupportLayer *layer : object.support_layers())
        if (layer->print_z > CAP_BOTTOM - 1.)
            append(held, union_ex(layer->support_fills.polygons_covered_by_width()));
    // Trees are wider than the cap, and what stands beside it holds nothing.
    return area_mm2(intersection_ex(held, object.layers().back()->lslices));
}

// Pieces of support with nothing below them, neither support nor part. Goes by the outline of the trees: single lines
// always cross gaps between the lines below. On the bed only the lines count, organic trees can lose those of a foot.
size_t starts_in_the_air(const PrintObject &object)
{
    size_t     in_the_air = 0;
    ExPolygons below;
    for (const SupportLayer *layer : object.support_layers()) {
        ExPolygons area = layer->bottom_z() > EPSILON ? layer->covered_area() : union_ex(layer->support_fills.polygons_covered_by_width());
        if (area.empty())
            continue;
        if (layer->bottom_z() > EPSILON) {
            for (const Layer *part : object.layers())
                if (part->print_z < layer->print_z && part->print_z > layer->bottom_z() - 0.5)
                    append(below, part->lslices);
            for (const ExPolygon &piece : area)
                in_the_air += intersection_ex(offset_ex(piece, scaled<float>(0.2)), below).empty();
        }
        below = std::move(area);
    }
    return in_the_air;
}

const std::vector<std::string> STYLES{ "organic", "tree_slim", "tree_hybrid" };

// Where parts stand whose trees run into each other: 0.6 mm between the caps.
constexpr double LEFT = 100., RIGHT = LEFT + CAP + 0.6, FAR_AWAY = 240.;

} // namespace

TEST_CASE("Trees of parts that stand far apart stay as they are", "[SupportNeighbours]")
{
    const std::string style = GENERATE(from_range(STYLES));
    CAPTURE(style);
    Plate both(style, { mushroom(), mushroom() }, { 60., FAR_AWAY }), alone(style, { mushroom() }, { 60. });
    both.slice();
    alone.slice();
    CHECK(both.object(0).support_keep_out().empty());
    CHECK(same_supports(both.object(0), alone.object(0)));
    CHECK(both.warnings().empty());
}

TEST_CASE("Trees whose feet only touch stay as they are", "[SupportNeighbours]")
{
    Plate alone("organic", { mushroom() }, { LEFT });
    alone.slice();
    const PrintObject &object = alone.object(0);
    const ExPolygons feet = object.support_layers().front()->covered_area();
    REQUIRE(object.support_layers().front()->bottom_z() < EPSILON);

    // Moves a second one closer until the feet share a strip this wide.
    const double lap = GENERATE(0.3, 2.);
    CAPTURE(lap);
    double spacing = unscaled(get_extents(feet).size().x());
    for (bool lapped = false; ! lapped; spacing -= 0.05) {
        REQUIRE(spacing > CAP);
        ExPolygons others = feet;
        translate(others, Point::new_scale(spacing - 0.05, 0.));
        lapped = ! offset_ex(intersection_ex(feet, others), -scaled<float>(0.5 * lap)).empty();
    }
    Plate both("organic", { mushroom(), mushroom() }, { LEFT, LEFT + spacing });
    both.model.objects.back()->config.set_key_value("wall_loops", new ConfigOptionInt(3));
    both.slice();
    CHECK(both.object(0).support_keep_out().empty() == (lap < 0.5));
    CHECK(both.warnings().empty());
    if (lap < 0.5)
        CHECK(same_supports(both.object(0), object));
}

TEST_CASE("Trees of parts that stand close together keep off each other", "[SupportNeighbours]")
{
    const std::string style = GENERATE(from_range(STYLES));
    CAPTURE(style);
    Plate left(style, { mushroom() }, { LEFT }), right(style, { mushroom() }, { RIGHT });
    left.slice();
    right.slice();
    // Or there is nothing to solve here.
    REQUIRE(in_each_other(left, right, 0, 0) > 1.);

    Plate both(style, { mushroom(), mushroom() }, { LEFT, RIGHT });
    // Sharing one set of trees is what the copies are tested for.
    both.model.objects.back()->config.set_key_value("wall_loops", new ConfigOptionInt(3));
    both.slice();
    REQUIRE(both.object(0).get_shared_object() == nullptr);
    REQUIRE(both.object(1).get_shared_object() == nullptr);
    CHECK(both.warnings().empty());
    CHECK(in_each_other(both, both, 0, 1) == 0.);
    for (size_t idx : { 0, 1 }) {
        CHECK_FALSE(both.object(idx).support_keep_out().empty());
        CHECK(held_mm2(both.object(idx)) > 0.9 * held_mm2(left.object(0)));
        CHECK(starts_in_the_air(both.object(idx)) <= starts_in_the_air(left.object(0)));
    }
}

TEST_CASE("Trees stay out of a part that has no supports", "[SupportNeighbours]")
{
    const std::string style = GENERATE(from_range(STYLES));
    CAPTURE(style);
    const double wall_at = LEFT + 0.5 * CAP + 1.;
    Plate plate(style, { mushroom(), make_cube(5, 60, 40) }, { LEFT, wall_at });
    plate.move(1, wall_at, ROW - 30.);
    plate.slice();
    CHECK_FALSE(plate.object(0).support_keep_out().empty());
    CHECK(plate.warnings().empty());
    CHECK(in_each_other(plate, plate, 0, 1) == 0.);
}

TEST_CASE("Parts that reach around each other keep their trees and get a warning", "[SupportNeighbours]")
{
    const std::string style = GENERATE(from_range(STYLES));
    CAPTURE(style);
    // The mushroom stands in the open corner of the shelf, no straight line fits between them.
    auto put = [](Plate &plate, size_t shelf, size_t cap) {
        if (shelf != size_t(-1)) plate.move(shelf, 100., 100.);
        if (cap != size_t(-1)) plate.move(cap, 100. + 26. + 0.5 * CAP, 100. + 26. + 0.5 * CAP);
    };
    const size_t none = size_t(-1);
    Plate both(style, { corner_shelf(), mushroom() }, {}), shelf(style, { corner_shelf() }, {}), cap(style, { mushroom() }, {});
    put(both, 0, 1);
    put(shelf, 0, none);
    put(cap, none, 0);
    for (Plate *plate : { &both, &shelf, &cap })
        plate->slice();
    REQUIRE(in_each_other(shelf, cap, 0, 0) > 1.);
    CHECK(both.warnings().size() == 1);
    CHECK(both.object(0).support_keep_out().empty());
    CHECK(both.object(1).support_keep_out().empty());
    CHECK(same_supports(both.object(0), shelf.object(0)));
    CHECK(same_supports(both.object(1), cap.object(0)));

    // Slicing again without a change makes nothing again, and the warning stays.
    const size_t made = both.supports_made(0);
    both.config.set_key_value("gcode_comments", new ConfigOptionBool(! both.config.opt_bool("gcode_comments")));
    both.slice();
    CHECK(both.supports_made(0) == made);
    CHECK(both.warnings().size() == 1);

    both.move(1, FAR_AWAY, 240.);
    both.slice();
    CHECK(both.warnings().empty());
}

TEST_CASE("Normal supports that run into each other only get a warning", "[SupportNeighbours]")
{
    Plate plate("default", { mushroom(), mushroom() }, { LEFT, RIGHT });
    plate.config.set_deserialize_strict({ { "support_type", "normal(auto)" }, { "support_expansion", 3 } });
    plate.model.objects.back()->config.set_key_value("wall_loops", new ConfigOptionInt(3));
    plate.slice();
    REQUIRE(in_each_other(plate, plate, 0, 1) > 1.);
    CHECK(plate.warnings().size() == 1);
    CHECK(plate.object(0).support_keep_out().empty());
}

TEST_CASE("Copies share trees that keep off each other everywhere", "[SupportNeighbours]")
{
    const std::string style = GENERATE(from_range(STYLES));
    const bool instances = GENERATE(true, false); // copies of one object, or objects that are alike
    CAPTURE(style, instances);
    Plate alone(style, { mushroom() }, { LEFT });
    alone.slice();

    Plate plate(style, { mushroom() }, { LEFT });
    ModelObject *first = plate.model.objects.front();
    // A copy gets a filament set, and objects only share their layers when their settings match.
    first->config.set_key_value("extruder", new ConfigOptionInt(1));
    ModelInstance *copy = instances ? first->add_instance(*first->instances.front()) : plate.model.add_object(*first)->instances.front();
    Plate::place(copy, RIGHT);
    plate.slice();

    const PrintObject &object = plate.object(0);
    const Point at_first = object.instances().front().shift;
    const Point at_copy  = instances ? object.instances().back().shift : plate.object(1).instances().front().shift;
    REQUIRE(at_first != at_copy);
    CHECK(plate.warnings().empty());
    CHECK(in_each_other(object, at_first, object, at_copy) + in_each_other(object, at_copy, object, at_first) == 0.);
    CHECK(held_mm2(object) > 0.9 * held_mm2(alone.object(0)));
    CHECK(starts_in_the_air(object) <= starts_in_the_air(alone.object(0)));
}

TEST_CASE("Moving parts gives the trees a fresh slicing would", "[SupportNeighbours]")
{
    const std::string style = GENERATE(from_range(STYLES));
    CAPTURE(style);
    auto parts = []() { return std::vector<TriangleMesh>{ mushroom(), mushroom(), make_cube(10, 10, 10) }; };
    auto make  = [&](double second) {
        auto plate = std::make_unique<Plate>(style, parts(), std::vector<double>{ LEFT, second, 20. });
        plate->model.objects[1]->config.set_key_value("wall_loops", new ConfigOptionInt(3));
        plate->slice();
        return plate;
    };
    const auto close = make(RIGHT), apart = make(FAR_AWAY);
    REQUIRE_FALSE(close->object(0).support_keep_out().empty());
    REQUIRE_FALSE(same_supports(close->object(0), apart->object(0)));

    const auto moved = make(RIGHT);
    const size_t made = moved->supports_made(0);
    SECTION("a part far away moves") {
        moved->move(2, 30.);
        moved->slice();
        CHECK(moved->supports_made(0) == made);
        CHECK(same_supports(moved->object(0), close->object(0)));
    }
    SECTION("the neighbour moves away and comes back") {
        moved->move(1, FAR_AWAY);
        moved->slice();
        CHECK(moved->object(0).support_keep_out().empty());
        CHECK(same_supports(moved->object(0), apart->object(0)));
        CHECK(same_supports(moved->object(1), apart->object(1)));
        moved->move(1, RIGHT);
        moved->slice();
        CHECK(same_supports(moved->object(0), close->object(0)));
        CHECK(same_supports(moved->object(1), close->object(1)));
    }
    SECTION("the neighbour is deleted") {
        moved->model.delete_object(size_t(1));
        moved->slice();
        CHECK(moved->object(0).support_keep_out().empty());
        CHECK(same_supports(moved->object(0), apart->object(0)));
    }
}

TEST_CASE("A new part next to a finished one gets both their trees apart", "[SupportNeighbours]")
{
    const std::string style = GENERATE(from_range(STYLES));
    CAPTURE(style);
    auto add_second = [](Plate &plate) {
        ModelObject *second = plate.model.add_object(*plate.model.objects.front());
        second->config.set_key_value("wall_loops", new ConfigOptionInt(3));
        Plate::place(second->instances.front(), RIGHT);
    };
    Plate grown(style, { mushroom() }, { LEFT }), fresh(style, { mushroom() }, { LEFT });
    grown.slice();
    add_second(grown);
    add_second(fresh);
    grown.slice();
    fresh.slice();
    REQUIRE(grown.print.objects().size() == 2);
    CHECK_FALSE(grown.object(0).support_keep_out().empty());
    for (size_t idx : { 0, 1 })
        CHECK(same_supports(grown.object(idx), fresh.object(idx)));
    // The supports of the first part changed after its lines were simplified for the G-code before.
    CHECK(Slic3r::Test::gcode(grown.print).size() > 0);
}
