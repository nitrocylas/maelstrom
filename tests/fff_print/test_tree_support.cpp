#include <catch2/catch_all.hpp>

#include <algorithm>
#include <initializer_list>
#include <utility>
#include <vector>
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Point.hpp"
#include <cstddef>
#include "libslic3r/libslic3r.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include "libslic3r/Layer.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_helpers.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Support/SlenderBranches.hpp"

using namespace Slic3r::Test;
using namespace Slic3r;

namespace {

// The upper plate overhangs both the lower plate and open air, so branches land on the model and on
// the bed in the same slice.
TriangleMesh two_tier_mesh()
{
    TriangleMesh lower  = make_cube(30, 30, 3);
    TriangleMesh column = make_cube(8, 8, 15);
    TriangleMesh upper  = make_cube(50, 50, 3);
    // Each part overlaps the one below rather than resting on it; a coplanar join slices ambiguously.
    column.translate(11.f, 11.f, 2.f);
    upper.translate(-10.f, -10.f, 16.f);
    TriangleMesh mesh = lower;
    mesh.merge(column);
    mesh.merge(upper);
    return mesh;
}

TriangleMesh scaled(TestMesh id, float scale)
{
    TriangleMesh mesh = Slic3r::Test::mesh(id);
    mesh.scale(scale);
    return mesh;
}

// `extra` is applied last, so a caller can add or override any key.
void slice_with_tree_support(const TriangleMesh &mesh, Slic3r::Print &print, const char *style,
                             int threshold_angle = 30, int build_plate_only = 0, int raft_layers = 0,
                             std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem> extra = {})
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",              1 },
        { "support_type",                "tree(auto)" },
        { "support_style",               style },
        { "support_on_build_plate_only", build_plate_only },
        { "support_threshold_angle",     threshold_angle },
        { "raft_layers",                 raft_layers },
        { "layer_height",                0.2 },
    });
    config.set_deserialize_strict(extra);
    Slic3r::Test::init_and_process_print({ mesh }, print, config);
}

Points support_points(const Slic3r::Print &print)
{
    Points points;
    for (const SupportLayer *layer : print.objects().front()->support_layers())
        layer->support_fills.collect_points(points);
    return points;
}

size_t support_point_count(const TriangleMesh &mesh, const char *style, int threshold_angle = 30,
                           int build_plate_only = 0)
{
    Slic3r::Print print;
    slice_with_tree_support(mesh, print, style, threshold_angle, build_plate_only);
    return support_points(print).size();
}

// Index of the first differing point, or the common length when they match. An index keeps a
// failure readable; comparing the vectors themselves dumps thousands of points.
size_t first_difference(const Points &a, const Points &b)
{
    const size_t common = std::min(a.size(), b.size());
    for (size_t i = 0; i < common; ++i)
        if (a[i] != b[i])
            return i;
    return common;
}

// Slice `mesh` twice and require an identical support point sequence. Point counts and total
// length are order insensitive, so the sequence is what a reordering shows up in.
void sliced_twice_matches(const TriangleMesh &mesh, int build_plate_only, const char *style = "tree_slim",
                          std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem> extra = {})
{
    Slic3r::Print first_print, second_print;
    slice_with_tree_support(mesh, first_print, style, 30, build_plate_only, 0, extra);
    slice_with_tree_support(mesh, second_print, style, 30, build_plate_only, 0, extra);
    const Points first  = support_points(first_print);
    const Points second = support_points(second_print);
    REQUIRE(first.size() > 1000); // without support the comparison below passes vacuously
    REQUIRE(second.size() == first.size());
    REQUIRE(first_difference(first, second) == first.size());
}

} // namespace

TEST_CASE("Tree support is generated for an overhang and not for a plain cube", "[TreeSupport]")
{
    REQUIRE(support_point_count(scaled(TestMesh::overhang, 2.f), "tree_slim") > 1000);
    REQUIRE(support_point_count(Slic3r::Test::cube(20), "tree_slim") == 0);
}

TEST_CASE("Restricting tree support to the build plate changes what is generated", "[TreeSupport]")
{
    const TriangleMesh mesh = two_tier_mesh();
    const size_t anywhere    = support_point_count(mesh, "tree_slim", 30, 0);
    const size_t plate_only  = support_point_count(mesh, "tree_slim", 30, 1);
    REQUIRE(anywhere > 1000);
    REQUIRE(plate_only > 1000);
    // The upper plate overhangs the lower one, so some branches would land on the model.
    REQUIRE(plate_only != anywhere);
}

TEST_CASE("Tree support layers rise monotonically within the layer height limits", "[TreeSupport]")
{
    Slic3r::Print print;
    slice_with_tree_support(scaled(TestMesh::overhang, 2.f), print, "tree_slim");
    const double nozzle = print.config().nozzle_diameter.values.front();

    size_t checked = 0;
    double previous = 0;
    bool   previous_was_adjacent = false;
    for (const SupportLayer *layer : print.objects().front()->support_layers()) {
        if (layer->print_z <= 0 || layer->height <= 0) {
            // Layers with no nodes are left at zero. Skipping one leaves a hole, so the next pair
            // spans more than one layer and its gap says nothing about the layer height limit.
            previous_was_adjacent = false;
            continue;
        }
        if (previous > 0) {
            CAPTURE(previous, layer->print_z);
            REQUIRE(layer->print_z > previous);
            if (previous_was_adjacent)
                REQUIRE(layer->print_z - previous <= nozzle + EPSILON);
        }
        previous = layer->print_z;
        previous_was_adjacent = true;
        ++checked;
    }
    REQUIRE(checked > 10);
}

TEST_CASE("A raft is still generated under tree support", "[TreeSupport]")
{
    // The mesh supports itself, so a layer count alone passes with no raft at all.
    Slic3r::Print rafted, unrafted;
    slice_with_tree_support(scaled(TestMesh::overhang, 2.f), rafted, "tree_slim", 30, 0, 3);
    slice_with_tree_support(scaled(TestMesh::overhang, 2.f), unrafted, "tree_slim", 30, 0, 0);
    const PrintObject *rafted_object   = rafted.objects().front();
    const PrintObject *unrafted_object = unrafted.objects().front();
    REQUIRE(rafted_object->support_layers().size() > unrafted_object->support_layers().size());
    // The raft goes under the object.
    REQUIRE(rafted_object->layers().front()->print_z > unrafted_object->layers().front()->print_z);
}

// drop_nodes() decides the node merges and spawns the next layer's nodes in parallel. Every one of
// those decisions has to be applied in a fixed order, or the same model gives different branches on
// each slice.
TEST_CASE("Tree support toolpaths do not depend on thread scheduling", "[TreeSupport][Regression]")
{
    // Scaled up so that a layer holds enough nodes for the parallel range to be split. At stock
    // size it stays in one chunk and the order never varies.
    SECTION("overhang")            { sliced_twice_matches(scaled(TestMesh::overhang, 2.f), 0); }
    SECTION("bridge with hole")    { sliced_twice_matches(scaled(TestMesh::bridge_with_hole, 3.f), 0); }
    // Dropping every branch that cannot reach the bed leaves the survivors dense enough that the
    // neighbour merge fires in bulk.
    SECTION("on the build plate")  { sliced_twice_matches(scaled(TestMesh::overhang, 4.f), 1); }
    // Branches resting on the model are what put nodes in a part group other than 0, which is the
    // only way to reach the prune in the second pass. tree_hybrid additionally builds polygon
    // nodes, so it is the only style that exercises the overhang merge.
    SECTION("resting on the model") { sliced_twice_matches(two_tier_mesh(), 0); }
    SECTION("hybrid on the model")  { sliced_twice_matches(two_tier_mesh(), 0, "tree_hybrid"); }
}

// Prim breaks equal-distance ties by heap address. A 1 mm branch diameter puts neighbours close
// enough to tie, and an explicit line width pins max_move_dist, so the moved tie winner reaches
// the support toolpaths.
TEST_CASE("Tree support toolpaths do not depend on the MST tie order", "[TreeSupport][Regression]")
{
    sliced_twice_matches(two_tier_mesh(), 0, "tree_hybrid", {
        { "tree_support_branch_diameter", 1.0 },
        { "tree_support_branch_distance", 5.0 },
        { "tree_support_branch_angle",    40 },
        { "support_line_width",           0.4 },
    });
}

// Hybrid tree support grows its first layer by raft_first_layer_expansion after the support was clipped to
// the bed, so the grown footprint must be clipped again.
TEST_CASE("Hybrid tree support first layer expansion stays on the bed", "[TreeSupport][Regression]")
{
    const double bed_max_x = 56.;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "printable_area",             "0x0,56x0,56x100,0x100" },
        { "enable_support",             1 },
        { "support_type",               "tree(auto)" },
        { "support_style",              "tree_hybrid" },
        { "raft_layers",                0 },
        { "raft_first_layer_expansion", 5 },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
    });
    // A block with a ledge that overhangs to 2 mm from the bed's right edge, closer than the expansion.
    TriangleMesh block = make_cube(20, 40, 8);
    TriangleMesh ledge = make_cube(9.1, 40, 1.9);
    block.translate(25.f, 30.f, 0.f);
    // The ledge overlaps the block rather than touching it; a coplanar join slices ambiguously.
    ledge.translate(44.9f, 30.f, 6.f);
    block.merge(ledge);

    Slic3r::Print print;
    Slic3r::Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ std::move(block) }, print, model, config, nullptr, false);
    print.process();

    const PrintObject *object = print.objects().front();
    REQUIRE(!object->support_layers().empty());
    Points first_layer;
    object->support_layers().front()->support_fills.collect_points(first_layer);
    REQUIRE(!first_layer.empty());
    const Point shift = object->instances().front().shift;
    double max_x = 0.;
    for (const Point &pt : first_layer)
        max_x = std::max(max_x, unscale<double>(pt.x() + shift.x()));
    // Without the expansion the support stops near the ledge's edge at 54 mm, so this shows the expansion ran.
    REQUIRE(max_x > 55.);
    CHECK(max_x <= bed_max_x);
}

namespace {

constexpr double TREE_BED = 120.; // mm, square

// A cap on a post. The cap is 40 mm wide, so a part standing at 21 ends 1 mm from the edge of the bed.
TriangleMesh mushroom()
{
    TriangleMesh post = make_cube(10, 10, 12);
    TriangleMesh cap  = make_cube(40, 40, 2);
    post.translate(-5.f, -5.f, 0.f);
    cap.translate(-20.f, -20.f, 11.f);
    post.merge(cap);
    return post;
}

// The feet of the trees grow by 5 mm, which takes them over the edge when nothing trims them.
DynamicPrintConfig mushroom_config(const char *style)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "printable_area",             "0x0,120x0,120x120,0x120" },
        { "enable_support",             1 },
        { "support_type",               "tree(auto)" },
        { "support_style",              style },
        { "raft_layers",                0 },
        { "raft_first_layer_expansion", 5 },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "skirt_loops",                0 },
        { "brim_type",                  "no_brim" },
    });
    return config;
}

void stand_at(ModelInstance *instance, double x, double y) { instance->set_offset(Vec3d(x, y, instance->get_offset().z())); }

// A copy gets a filament set, and objects only share their layers when their settings match.
ModelObject *add_alike(Model &model)
{
    ModelObject *first = model.objects.front();
    first->config.set_key_value("extruder", new ConfigOptionInt(1));
    return model.add_object(*first);
}

Points tree_points(const PrintObject &object)
{
    Points points;
    for (const SupportLayer *layer : object.support_layers())
        layer->support_fills.collect_points(points);
    return points;
}

// How far the trees of any copy of `object` reach past the bed, in mm.
double off_the_bed(const PrintObject &object)
{
    double most = 0.;
    for (const PrintInstance &instance : object.instances())
        for (const Point &point : tree_points(object)) {
            const Vec2d at = unscale(Point(point + instance.shift));
            most = std::max({ most, -at.x(), -at.y(), at.x() - TREE_BED, at.y() - TREE_BED });
        }
    return most;
}

} // namespace

TEST_CASE("Trees are made again for the place a part was moved to", "[TreeSupport][MovedPart]")
{
    const char *style = GENERATE("organic", "tree_hybrid", "tree_slim");
    const bool  to_the_edge = GENERATE(true, false);
    CAPTURE(style, to_the_edge);
    const DynamicPrintConfig config = mushroom_config(style);
    const double from = to_the_edge ? 60. : 21., to = to_the_edge ? 21. : 60.;

    Slic3r::Print moved, fresh;
    Slic3r::Model moved_model, fresh_model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ mushroom() }, moved, moved_model, config, nullptr, false);
    stand_at(moved_model.objects.front()->instances.front(), from, 60.);
    moved.apply(moved_model, config);
    moved.process();
    const Points before = tree_points(*moved.objects().front());
    stand_at(moved_model.objects.front()->instances.front(), to, 60.);
    moved.apply(moved_model, config);
    moved.process();

    Slic3r::Test::init_print(std::vector<TriangleMesh>{ mushroom() }, fresh, fresh_model, config, nullptr, false);
    stand_at(fresh_model.objects.front()->instances.front(), to, 60.);
    fresh.apply(fresh_model, config);
    fresh.process();

    const Points after = tree_points(*moved.objects().front()), wanted = tree_points(*fresh.objects().front());
    REQUIRE(wanted.size() > 100);
    REQUIRE(before != wanted); // or the two places would need the same trees and this test shows nothing
    CHECK(off_the_bed(*moved.objects().front()) == 0.);
    CHECK(after.size() == wanted.size());
    CHECK(first_difference(after, wanted) == wanted.size());
}

TEST_CASE("Copies of a part keep their trees on the bed", "[TreeSupport][MovedPart]")
{
    const char *style = GENERATE("organic", "tree_hybrid", "tree_slim");
    const bool  instances = GENERATE(true, false); // copies of one object, or objects that are alike
    CAPTURE(style, instances);
    const DynamicPrintConfig config = mushroom_config(style);

    Slic3r::Print print;
    Slic3r::Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ mushroom() }, print, model, config, nullptr, false);
    ModelObject *first = model.objects.front();
    stand_at(first->instances.front(), 75., 60.);
    stand_at(instances ? first->add_instance(*first->instances.front()) : add_alike(model)->instances.front(), 21., 60.);
    print.apply(model, config);
    print.process();

    REQUIRE(print.objects().size() == (instances ? 1 : 2));
    for (const PrintObject *object : print.objects()) {
        REQUIRE(tree_points(*object).size() > 100);
        CHECK(off_the_bed(*object) == 0.);
    }
}

TEST_CASE("Copies far from the edge still share one set of trees", "[TreeSupport][MovedPart]")
{
    DynamicPrintConfig config = mushroom_config("organic");
    config.set_deserialize_strict({ { "printable_area", "0x0,300x0,300x300,0x300" } });
    Slic3r::Print print;
    Slic3r::Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ mushroom() }, print, model, config, nullptr, false);
    stand_at(model.objects.front()->instances.front(), 120., 150.);
    stand_at(add_alike(model)->instances.front(), 180., 150.);
    print.apply(model, config);
    print.process();

    REQUIRE(print.objects().size() == 2);
    CHECK((print.objects()[0]->get_shared_object() != nullptr) != (print.objects()[1]->get_shared_object() != nullptr));
}

namespace {

// Square millimetres of support on the emptiest layer between two heights. Slivers that hold nothing up do not count.
double thinnest_section(const PrintObject &object, double from_z, double to_z)
{
    double thinnest = std::numeric_limits<double>::max();
    for (const SupportLayer *layer : object.support_layers())
        if (layer->print_z > from_z && layer->print_z < to_z)
            thinnest = std::min(thinnest, area(opening_ex(layer->covered_area(), Slic3r::scaled<float>(0.6))) * SCALING_FACTOR * SCALING_FACTOR);
    return thinnest;
}

// A cap high over a long ledge, so branches that want to reach the bed go around the outside of the ledge.
TriangleMesh cap_over_a_ledge()
{
    TriangleMesh block = make_cube(30, 30, 60), ledge = make_cube(10.1, 70, 20), cap = make_cube(9.6, 30, 3);
    ledge.translate(29.9f, -20.f, 8.f);
    cap.translate(29.9f, 0.f, 55.f);
    block.merge(ledge);
    block.merge(cap);
    return block;
}

} // namespace

TEST_CASE("Branches go around the edge of the bed instead of being cut off by it", "[TreeSupport][BedEdge]")
{
    const char *style  = GENERATE("tree_slim", "tree_strong", "tree_hybrid");
    const bool  corner = GENERATE(false, true); // the edge of the bed, or a strip the printer needs free
    CAPTURE(style, corner);
    DynamicPrintConfig config = mushroom_config(style);
    config.set_deserialize_strict({ { "raft_first_layer_expansion", 2 },
                                    { "tree_support_branch_angle", 45 },
                                    { "line_width", 0.42 },
                                    { "support_line_width", 0.42 },
                                    { "tree_support_branch_distance", 5 },
                                    { "support_interface_top_layers", 2 },
                                    { "support_interface_bottom_layers", 0 },
                                    { "independent_support_layer_height", 1 },
                                    { "support_object_xy_distance", 0.8 } });
    // The ledge ends 0.1 mm from where the bed does.
    const double free_width = corner ? 100. : TREE_BED;
    if (corner)
        config.set_deserialize_strict({ { "bed_exclude_area", "100x0,120x0,120x120,100x120" } });
    Slic3r::Print print;
    Slic3r::Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ cap_over_a_ledge() }, print, model, config, nullptr, false);
    ModelInstance *instance = model.objects.front()->instances.front();
    const BoundingBoxf3 box = model.objects.front()->instance_bounding_box(0);
    instance->set_offset(instance->get_offset() + Vec3d(free_width - 40.1 - box.min.x(), 25. - box.min.y(), 0.));
    print.apply(model, config);
    print.process();
    const PrintObject &object = *print.objects().front();
    REQUIRE(tree_points(object).size() > 100);
    CHECK(unscaled(BoundingBox(tree_points(object)).max.x() + object.instances().front().shift.x()) <= free_width);
    // All the way from the ledge to the cap.
    CHECK(thinnest_section(object, 29., 52.) > 30.);
}

TEST_CASE("The raft of a tree gets its margin once and ends at the edge of the bed", "[TreeSupport][BedEdge]")
{
    const char *style = GENERATE("tree_slim", "tree_strong", "tree_hybrid");
    CAPTURE(style);
    DynamicPrintConfig config = mushroom_config(style);
    config.set_deserialize_strict({ { "raft_layers", 2 }, { "raft_first_layer_expansion", 2 } });
    const auto slice = [&config](Slic3r::Print &print, double x) {
        Slic3r::Model model;
        Slic3r::Test::init_print(std::vector<TriangleMesh>{ mushroom() }, print, model, config, nullptr, false);
        stand_at(model.objects.front()->instances.front(), x, 60.);
        print.apply(model, config);
        print.process();
    };
    const auto first_layer = [](const Slic3r::Print &print) {
        Points points;
        print.objects().front()->support_layers().front()->support_fills.collect_points(points);
        return BoundingBox(points);
    };

    Slic3r::Print middle;
    slice(middle, 60.);
    const PrintObject &object = *middle.objects().front();
    ExPolygons         stands_on_raft = object.layers().front()->lslices;
    append(stands_on_raft, object.support_layers()[object.slicing_parameters().raft_layers()]->covered_area());
    const BoundingBox wanted = get_extents(stands_on_raft), raft = first_layer(middle);
    // Measured from the lines, which end half a line inside what the raft is made around.
    CHECK_THAT(unscaled(wanted.min.x() - raft.min.x()), Catch::Matchers::WithinAbs(2., 0.6));
    CHECK_THAT(unscaled(raft.max.x() - wanted.max.x()), Catch::Matchers::WithinAbs(2., 0.6));

    Slic3r::Print edge;
    slice(edge, 20.5);
    CHECK(off_the_bed(*edge.objects().front()) == 0.);
    CHECK(first_layer(edge).size().x() > raft.size().x() / 2);
}

TEST_CASE("Parts sliced side by side keep their own branch diameter angles", "[TreeSupport]")
{
    DynamicPrintConfig config = mushroom_config("tree_slim");
    config.set_deserialize_strict({ { "printable_area", "0x0,300x0,300x300,0x300" }, { "raft_first_layer_expansion", 0 } });
    // The trees of the parts with the angles given, in that order.
    const auto trees = [&config](const std::vector<double> &angles) {
        Slic3r::Print print;
        Slic3r::Model model;
        Slic3r::Test::init_print(std::vector<TriangleMesh>(angles.size(), mushroom()), print, model, config, nullptr, false);
        for (size_t idx = 0; idx < angles.size(); ++idx) {
            model.objects[idx]->config.set_key_value("tree_support_branch_diameter_angle", new ConfigOptionFloat(angles[idx]));
            stand_at(model.objects[idx]->instances.front(), 60. + 60. * (idx % 4), 80. + 70. * (idx / 4));
        }
        print.apply(model, config);
        print.process();
        std::vector<Points> found;
        for (const PrintObject *object : print.objects())
            found.push_back(tree_points(*object));
        return found;
    };
    const Points straight = trees({ 0. }).front(), tapered = trees({ 10. }).front();
    REQUIRE(straight != tapered);
    // They only got in each other's way when their branches were made at the same moment.
    for (int round = 0; round < 5; ++round) {
        const std::vector<Points> together = trees({ 0., 10., 0., 10., 0., 10., 0., 10. });
        for (size_t idx = 0; idx < together.size(); ++idx) {
            CAPTURE(round, idx);
            CHECK(together[idx] == (idx % 2 == 0 ? straight : tapered));
        }
    }
}

TEST_CASE("A new bed size makes the supports again", "[TreeSupport][MovedPart]")
{
    DynamicPrintConfig config = mushroom_config("tree_slim");
    Slic3r::Print print;
    Slic3r::Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ mushroom() }, print, model, config, nullptr, false);
    stand_at(model.objects.front()->instances.front(), 60., 60.);
    print.apply(model, config);
    print.process();
    REQUIRE(print.objects().front()->is_step_done(posSupportMaterial));
    config.set_deserialize_strict({ { "printable_area", "0x0,82x0,82x120,0x120" } });
    print.apply(model, config);
    CHECK_FALSE(print.objects().front()->is_step_done(posSupportMaterial));
    CHECK(print.objects().front()->is_step_done(posInfill));
}

namespace {

ExPolygon round_post(double x, double y, double diameter)
{
    Polygon circle = make_circle(Slic3r::scaled(diameter / 2.), Slic3r::scaled(0.01));
    circle.translate(Slic3r::scaled(x), Slic3r::scaled(y));
    return ExPolygon(circle);
}

// Posts of 90 mm in 0.2 mm layers. `at` tells what is printed on the layer that ends at a height.
std::vector<SupportSlice> slices_of(const std::function<ExPolygons(double)> &at, double held_from = 1000.)
{
    std::vector<SupportSlice> slices;
    for (int layer = 1; layer <= 450; ++layer) {
        const double z       = 0.2 * layer;
        ExPolygons   islands = at(z);
        const size_t count   = islands.size();
        slices.push_back({ z, std::move(islands), std::vector<bool>(count, z >= held_from) });
    }
    return slices;
}

} // namespace

TEST_CASE("A branch that stands too tall and thin on its own is found", "[TreeSupport][SlenderBranches]")
{
    const auto post = [](double diameter) { return [diameter](double) { return ExPolygons{ round_post(0., 0., diameter) }; }; };

    const std::optional<SlenderBranch> thin = find_slender_branch(slices_of(post(2.)));
    REQUIRE(thin);
    CHECK_THAT(thin->width, Catch::Matchers::WithinAbs(2., 0.05));
    CHECK_THAT(thin->height, Catch::Matchers::WithinAbs(90., 0.5));

    CHECK_FALSE(find_slender_branch(slices_of(post(8.))));
    CHECK_FALSE(find_slender_branch({}));

    // It leans on the part from 30 mm up.
    CHECK_FALSE(find_slender_branch(slices_of(post(2.), 30.)));

    // The usual branch: 5 mm at its tip and 5 degrees wider to either side on the way down.
    CHECK_FALSE(find_slender_branch(slices_of([](double z) { return ExPolygons{ round_post(0., 0., 5. + 2. * (90. - z) * std::tan(PI / 36.)) }; })));

    // Three thin ones that grow together at 10 mm hold each other.
    CHECK_FALSE(find_slender_branch(slices_of([](double z) {
        ExPolygons posts;
        for (double angle : { 0., 120., 240. }) {
            const double out = z < 10. ? 6. - 0.45 * z : 1.5;
            posts.push_back(round_post(out * std::cos(angle * PI / 180.), out * std::sin(angle * PI / 180.), z < 10. ? 2. : 5.));
        }
        return union_ex(posts);
    })));

    // A twig on a trunk only counts from where it leaves it.
    CHECK_FALSE(find_slender_branch(slices_of([](double z) { return ExPolygons{ round_post(0., 0., z < 70. ? 8. : 2.) }; })));
    CHECK(find_slender_branch(slices_of([](double z) { return ExPolygons{ round_post(0., 0., z < 20. ? 8. : 2.) }; })));

    // What is too narrow for a line is not printed, and no foot for the branch above.
    std::vector<SupportSlice> crumbs = slices_of(post(8.));
    for (size_t idx = 100; idx < 103; ++idx)
        crumbs[idx].islands = { round_post(0., 0., 0.1) };
    CHECK_FALSE(find_slender_branch(crumbs));

    // Tips have layers of their own, the other branches are not on those.
    std::vector<SupportSlice> gaps = slices_of(post(2.));
    for (size_t idx = 5; idx < gaps.size(); idx += 7)
        gaps[idx].islands = { round_post(40., 0., 1.) };
    CHECK(find_slender_branch(gaps));
}

TEST_CASE("A slender support branch gets a warning and stays as it is", "[TreeSupport][SlenderBranches]")
{
    // A small cap far out on an arm, 70 mm up. One post stands under it, nowhere near the rest of the part.
    TriangleMesh part = make_cube(12, 12, 74), arm = make_cube(60, 3, 3);
    arm.translate(6.f, 4.5f, 70.f);
    part.merge(arm);
    const auto warnings = [&part](double diameter) {
        DynamicPrintConfig config = mushroom_config("organic");
        config.set_deserialize_strict({ { "tree_support_branch_diameter_organic", diameter }, { "tree_support_branch_diameter_angle", 0 } });
        Slic3r::Print print;
        Slic3r::Model model;
        Slic3r::Test::init_print(std::vector<TriangleMesh>{ part }, print, model, config, nullptr, false);
        stand_at(model.objects.front()->instances.front(), 60., 60.);
        print.apply(model, config);
        print.process();
        const PrintObject &object = *print.objects().front();
        CHECK_FALSE(object.support_layers().empty());
        size_t count = 0;
        for (const PrintStateBase::Warning &warning : object.step_state_with_warnings(posSupportMaterial).warnings)
            count += warning.current && warning.message.find("stands") != std::string::npos;
        return count;
    };
    CHECK(warnings(1.5) == 1);
    CHECK(warnings(8.) == 0);
}

TEST_CASE("Branches squeezed in by their own part still start on the bed", "[TreeSupport]")
{
    // A closed box over a field of thin pins: no branch finds a flat spot between them.
    std::vector<TriangleMesh> bits;
    const auto add_box = [&bits](Vec3f corner, Vec3d size) {
        bits.push_back(make_cube(size.x(), size.y(), size.z()));
        bits.back().translate(corner);
    };
    add_box({ 0, 0, 0 }, { 30, 3, 20 });
    add_box({ 0, 27, 0 }, { 30, 3, 20 });
    add_box({ 0, 3, 0 }, { 3, 24, 20 });
    add_box({ 27, 3, 0 }, { 3, 24, 20 });
    add_box({ 0, 0, 20 }, { 30, 30, 2 });
    for (int row = 0; row < 13; ++row)
        for (int column = 0; column < 13; ++column)
            add_box({ 4.f + 1.8f * column, 4.f + 1.8f * row, 0.f }, { 0.8, 0.8, 0.6 });

    DynamicPrintConfig config = mushroom_config("organic");
    config.set_deserialize_strict({ { "support_interface_top_layers", 2 },
                                    { "support_interface_bottom_layers", 2 },
                                    { "support_top_z_distance", 0.2 },
                                    { "support_bottom_z_distance", 0.2 },
                                    { "tree_support_branch_diameter_organic", 5 },
                                    { "raft_first_layer_expansion", 0 } });
    Slic3r::Print print;
    Slic3r::Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ bits.front() }, print, model, config, nullptr, false);
    for (size_t idx = 1; idx < bits.size(); ++idx)
        model.objects.front()->add_volume(TriangleMesh(bits[idx]), ModelVolumeType::MODEL_PART, false);
    stand_at(model.objects.front()->instances.front(), 60., 60.);
    print.apply(model, config);
    print.process();

    const PrintObject &object = *print.objects().front();
    REQUIRE(object.support_keep_out().empty());
    REQUIRE(object.support_layer_count() > 10);
    const auto support_on_layer = [&object](int idx) {
        double volume = 0.;
        for (const ExtrusionEntity *line : object.support_layers()[idx]->support_fills.entities)
            volume += line->total_volume();
        return volume;
    };
    CAPTURE(support_on_layer(0), support_on_layer(1));
    CHECK(support_on_layer(1) > 1.);
    CHECK(support_on_layer(0) > 0.5 * support_on_layer(1));
}
