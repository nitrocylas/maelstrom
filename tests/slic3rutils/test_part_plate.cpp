// PartPlate.hpp reaches wx/wxprec.h, which needs the Windows headers first.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    // Match the GUI precompiled header: wx/msw/wrapcctl.h needs HDITEM from CommCtrl.h.
    #include <CommCtrl.h>
#endif

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "slic3r/GUI/PartPlate.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {
DynamicPrintConfig nozzle_config(std::vector<double> nozzle_diameters,
                                 std::vector<int>    filament_map,
                                 std::vector<int>    physical_extruder_map)
{
    DynamicPrintConfig config;
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats(std::move(nozzle_diameters)));
    config.set_key_value("filament_map", new ConfigOptionInts(std::move(filament_map)));
    config.set_key_value("physical_extruder_map", new ConfigOptionInts(std::move(physical_extruder_map)));
    return config;
}

// Print settings for three filaments with no print-wide feature filament, brim, support or raft.
DynamicPrintConfig config_with_object_filaments_only()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("filament_colour", new ConfigOptionStrings(3, "#FFFFFF"));
    for (const char* key : {"outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id",
                            "internal_solid_filament_id", "top_surface_filament_id", "bottom_surface_filament_id"})
        config.set(key, 0);
    config.set("enable_support", false);
    config.set("raft_layers", 0);
    config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btNoBrim));
    return config;
}

struct ObjectOnPlate
{
    Model        model;
    PartPlate    plate{nullptr, Vec3d::Zero(), 200, 200, 200., nullptr, &model, true, ptFFF};
    ModelObject* object{model.add_object()};
    ModelVolume* part{object->add_volume(make_cube(10., 10., 10.), ModelVolumeType::MODEL_PART, false)};

    ObjectOnPlate()
    {
        object->config.set("extruder", 1);
        object->add_instance()->set_offset(Vec3d(95., 95., 0.));
        plate.set_shape({{0., 0.}, {200., 0.}, {200., 200.}, {0., 200.}}, {}, {}, {}, Vec2d::Zero(), 0.f, 0.f);
        plate.add_instance(0, 0, false);
    }
};
} // namespace

TEST_CASE("Objects slide together off the corner a printer needs free", "[PartPlate]")
{
    // The P1S cutter corner, on a second plate so that its origin counts too.
    const Pointfs bed{{0., 0.}, {256., 0.}, {256., 256.}, {0., 256.}}, corner{{0., 0.}, {18., 0.}, {18., 28.}, {0., 28.}};
    const double  origin = GENERATE(0., 307.2);
    Model         model;
    PartPlate     plate{nullptr, Vec3d(origin, 0., 0.), 256, 256, 256., nullptr, &model, true, ptFFF};
    plate.set_shape(bed, corner, {}, {}, Vec2d(origin, 0.), 0.f, 0.f);
    const auto add = [&](double x, double y, double width, double depth) {
        ModelObject *object = model.add_object();
        object->add_volume(make_cube(width, depth, 5.), ModelVolumeType::MODEL_PART, false);
        object->add_instance()->set_offset(Vec3d(origin + x, y, 0.));
        plate.add_instance(int(model.objects.size()) - 1, 0, false);
    };
    const auto place = [&](size_t object) -> Vec2d {
        const Vec3d offset = model.objects[object]->instances.front()->get_offset();
        return {offset.x() - origin, offset.y()};
    };
    const DynamicPrintConfig config = config_with_object_filaments_only();

    SECTION("by the shortest way, keeping their places")
    {
        add(5., 5., 100., 200.);
        add(120., 10., 50., 50.);
        CHECK_FALSE(plate.contain_instance_totally(0, 0));
        CHECK(plate.leave_excluded_area(config));
        CHECK(plate.contain_instance_totally(0, 0)); // or the prime tower could be put on it
        CHECK((place(0) - Vec2d(19., 5.)).norm() < 0.01);
        CHECK((place(1) - Vec2d(134., 10.)).norm() < 0.01);
        CHECK_FALSE(plate.leave_excluded_area(config));
    }
    SECTION("upwards when they are too wide to go sideways")
    {
        add(5., 5., 245., 200.);
        CHECK(plate.leave_excluded_area(config));
        CHECK((place(0) - Vec2d(5., 29.)).norm() < 0.01);
    }
    SECTION("with room for the automatic brim, which is wider than the set one")
    {
        DynamicPrintConfig brim = config;
        brim.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btAutoBrim));
        brim.set_key_value("brim_width", new ConfigOptionFloat(5.));
        SECTION("if it fits")
        {
            add(5., 5., 100., 200.);
            CHECK(plate.leave_excluded_area(brim));
            CHECK((place(0) - Vec2d(29., 10.)).norm() < 0.01);
        }
        SECTION("but less when the prime tower needs the room")
        {
            add(5., 5., 100., 200.);
            CHECK(plate.leave_excluded_area(brim, [&] { return place(0).x() < 25.; }));
            CHECK((place(0) - Vec2d(24., 5.)).norm() < 0.01);
        }
        SECTION("and all of it when the tower fits nowhere")
        {
            add(5., 5., 100., 200.);
            CHECK(plate.leave_excluded_area(brim, [] { return false; }));
            CHECK((place(0) - Vec2d(29., 10.)).norm() < 0.01);
        }
        SECTION("or for the set one if only that fits")
        {
            add(5., 5., 245., 200.);
            CHECK(plate.leave_excluded_area(brim));
            CHECK((place(0) - Vec2d(5., 34.)).norm() < 0.01);
        }
    }
    SECTION("not at all when they don't touch it")
    {
        add(18.5, 5., 100., 200.);
        CHECK_FALSE(plate.leave_excluded_area(config));
        CHECK(place(0) == Vec2d(18.5, 5.));
    }
    SECTION("not at all when there is no room")
    {
        add(5., 5., 245., 245.);
        CHECK_FALSE(plate.leave_excluded_area(config));
        CHECK(place(0) == Vec2d(5., 5.));
    }
}

TEST_CASE("A multi-nozzle printer without its own physical extruder map puts each filament on its own nozzle", "[PartPlate]")
{
    // Four nozzles, filament n on nozzle n, and the single-entry physical_extruder_map default.
    const DynamicPrintConfig config = nozzle_config({0.4, 0.4, 0.4, 0.4}, {1, 2, 3, 4}, {0});
    const PartPlate          plate;

    const int filament_id = GENERATE(1, 2, 3, 4);
    CHECK(plate.get_physical_extruder_by_filament_id(config, filament_id) == filament_id - 1);
}

TEST_CASE("A physical extruder map the profile sets decides the physical nozzle", "[PartPlate]")
{
    // Two nozzles whose physical order is the reverse of the logical one, as on a two-nozzle Bambu printer.
    const DynamicPrintConfig config = nozzle_config({0.4, 0.4}, {1, 2}, {1, 0});
    const PartPlate          plate;

    CHECK(plate.get_physical_extruder_by_filament_id(config, 1) == 1);
    CHECK(plate.get_physical_extruder_by_filament_id(config, 2) == 0);
}

TEST_CASE("A filament with no extruder to map to has no physical nozzle", "[PartPlate]")
{
    // Filament 2 is mapped to a fifth extruder the printer does not have; filament 0 and 3 do not exist.
    const DynamicPrintConfig config = nozzle_config({0.4, 0.4, 0.4, 0.4}, {1, 5}, {0});
    const PartPlate          plate;

    CHECK(plate.get_physical_extruder_by_filament_id(config, 2) == -1);
    CHECK(plate.get_physical_extruder_by_filament_id(config, 0) == -1);
    CHECK(plate.get_physical_extruder_by_filament_id(config, 3) == -1);
}

TEST_CASE("A feature filament a part or layer range sets is a filament the plate uses", "[PartPlate]")
{
    const std::string key = GENERATE("outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id",
                                     "internal_solid_filament_id", "top_surface_filament_id", "bottom_surface_filament_id");
    const bool        in_layer_range = GENERATE(false, true);
    ObjectOnPlate      on_plate;
    if (in_layer_range)
        on_plate.object->layer_config_ranges[{2., 5.}].set(key, 2);
    else
        on_plate.part->config.set(key, 2);
    DynamicPrintConfig config = config_with_object_filaments_only();

    CHECK(on_plate.plate.get_extruders(false, config, config) == std::vector<int>{1, 2});
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == std::vector<int>{1, 2});
}

TEST_CASE("The filament a layer range prints with is a filament the plate uses", "[PartPlate]")
{
    ObjectOnPlate on_plate;
    on_plate.object->layer_config_ranges[{2., 5.}].set("extruder", 2);
    DynamicPrintConfig config = config_with_object_filaments_only();

    CHECK(on_plate.plate.get_extruders(false, config, config) == std::vector<int>{1, 2});
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == std::vector<int>{1, 2});
}

TEST_CASE("A filament an object, part or layer range sets past the last filament slot is filament 1 on the plate", "[PartPlate]")
{
    enum class Where { Object, Part, PaintedPart, LayerRange };
    const auto [where, key, expected] = GENERATE(table<Where, std::string, std::vector<int>>({
        {Where::Object, "outer_wall_filament_id", {1, 2}},
        {Where::Part, "outer_wall_filament_id", {1, 2}},
        {Where::LayerRange, "outer_wall_filament_id", {1, 2}},
        {Where::Object, "extruder", {1}},
        {Where::Part, "extruder", {1}},
        {Where::PaintedPart, "extruder", {1, 3}},
        {Where::LayerRange, "extruder", {1, 2}},
    }));
    ObjectOnPlate on_plate;
    on_plate.object->config.set("extruder", 2);
    if (where == Where::Object)
        on_plate.object->config.set(key, 4);
    else if (where == Where::LayerRange)
        on_plate.object->layer_config_ranges[{2., 5.}].set(key, 4);
    else
        on_plate.part->config.set(key, 4);
    if (where == Where::PaintedPart) {
        TriangleSelector selector(on_plate.part->mesh());
        selector.set_facet(0, EnforcerBlockerType::Extruder3);
        REQUIRE(on_plate.part->mmu_segmentation_facets.set(selector));
    }
    DynamicPrintConfig config       = config_with_object_filaments_only();
    DynamicPrintConfig print_config = config;
    print_config.erase("filament_colour");

    CHECK(on_plate.plate.get_extruders(false, print_config, config) == expected);
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == expected);
}

TEST_CASE("A print-wide filament past the last filament slot resolves as the app's preset reset or the slicer's clamp does", "[PartPlate]")
{
    const auto [key, reset_by_app, clamped_by_slicer] = GENERATE(table<std::string, std::vector<int>, std::vector<int>>({
        {"outer_wall_filament_id", {2}, {1, 2}},
        {"support_filament", {2, 3}, {1, 2}},
    }));
    ObjectOnPlate on_plate;
    on_plate.object->config.set("extruder", 2);
    DynamicPrintConfig config = config_with_object_filaments_only();
    config.set(key, 4);
    config.set("enable_support", key == "support_filament");
    DynamicPrintConfig print_config = config;
    print_config.erase("filament_colour");

    CHECK(on_plate.plate.get_extruders(false, print_config, config, true, true) == reset_by_app);
    CHECK(on_plate.plate.get_extruders(false, config, config) == clamped_by_slicer);
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == clamped_by_slicer);
}

TEST_CASE("A volume's feature filament is a filament the plate uses only when the volume makes print regions", "[PartPlate]")
{
    const auto [type, expected] = GENERATE(table<ModelVolumeType, std::vector<int>>({
        {ModelVolumeType::PARAMETER_MODIFIER, {1, 2}},
        {ModelVolumeType::NEGATIVE_VOLUME, {1}},
        {ModelVolumeType::SUPPORT_BLOCKER, {1}},
        {ModelVolumeType::SUPPORT_ENFORCER, {1}},
        {ModelVolumeType::PRECISE_SEAM_CENTER, {1}},
    }));
    ObjectOnPlate on_plate;
    on_plate.object->add_volume(make_cube(5., 5., 5.), type, false)->config.set("outer_wall_filament_id", 2);
    DynamicPrintConfig config = config_with_object_filaments_only();

    CHECK(on_plate.plate.get_extruders(false, config, config) == expected);
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == expected);
}

TEST_CASE("A mixed filament a part sets for its outer wall stands for its components on the plate", "[PartPlate]")
{
    ObjectOnPlate on_plate;
    on_plate.part->config.set("outer_wall_filament_id", 3);
    DynamicPrintConfig config = config_with_object_filaments_only();
    // Filament 3 mixes filaments 1 and 2.
    config.set_key_value("filament_is_mixed", new ConfigOptionBools({false, false, true}));
    config.set_key_value("filament_mixed_components", new ConfigOptionStrings({"", "", "1,2"}));

    CHECK(on_plate.plate.get_extruders(false, config, config) == std::vector<int>{1, 2});
    CHECK(on_plate.plate.get_extruders(false, config, config, false) == std::vector<int>{1, 3});
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == std::vector<int>{1, 2});
}

TEST_CASE("A prime tower that has to move leaves room for auto brims and supports", "[PartPlate]")
{
    Model     model;
    PartPlate plate{nullptr, Vec3d::Zero(), 250, 250, 250., nullptr, &model, true, ptFFF};
    plate.set_shape({{0., 0.}, {250., 0.}, {250., 250.}, {0., 250.}}, {}, {}, {}, Vec2d::Zero(), 0.f, 0.f);
    const auto add = [&](double x, double y, double width, double depth, bool hollow = false) {
        ModelObject *object = model.add_object();
        const double wall   = 4.;
        const auto   box    = [object](double x, double y, double width, double depth) {
            TriangleMesh mesh = make_cube(width, depth, 20.);
            mesh.translate(float(x), float(y), 0.f);
            object->add_volume(std::move(mesh), ModelVolumeType::MODEL_PART, false);
        };
        if (hollow) {
            box(0., 0., width, wall);
            box(0., depth - wall, width, wall);
            box(0., 0., wall, depth);
            box(width - wall, 0., wall, depth);
        } else
            box(0., 0., width, depth);
        object->volumes.front()->config.set("extruder", 2);
        object->add_instance()->set_offset(Vec3d(x, y, 0.));
        plate.add_instance(int(model.objects.size()) - 1, 0, false);
    };
    DynamicPrintConfig config = config_with_object_filaments_only();
    config.set("enable_prime_tower", true);
    config.set_key_value("wipe_tower_rotation_angle", new ConfigOptionFloat(0.));

    struct Placed { BoundingBoxf tower; bool moved, overlaps; };
    const auto place = [&](double x, double y) {
        config.set_key_value("wipe_tower_x", new ConfigOptionFloats({x}));
        config.set_key_value("wipe_tower_y", new ConfigOptionFloats({y}));
        WipeTowerRelocation relocation;
        relocation.leave_objects = true;
        Vec3d position, size;
        plate.estimate_wipe_tower_polygon(config, 0, position, size, 3, false, &relocation);
        REQUIRE(size.x() > 5.);
        return Placed{{Vec2d(position.x(), position.y()), Vec2d(position.x() + size.x(), position.y() + size.y())}, relocation.moved, relocation.overlaps_objects};
    };
    const auto gap = [](const BoundingBoxf &tower, const BoundingBoxf &part) {
        return std::max({part.min.x() - tower.max.x(), tower.min.x() - part.max.x(), part.min.y() - tower.max.y(), tower.min.y() - part.max.y()});
    };

    SECTION("beside one part")
    {
        add(80., 80., 90., 90.);
        const BoundingBoxf part(Vec2d(80., 80.), Vec2d(170., 170.));
        const Placed bare = place(110., 150.);
        CHECK(bare.moved);
        CHECK_FALSE(bare.overlaps);

        config.set("enable_support", true);
        const Placed supported = place(110., 150.);
        CHECK_THAT(gap(supported.tower, part) - gap(bare.tower, part), Catch::Matchers::WithinAbs(5., 0.5));

        config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btAutoBrim));
        config.set_key_value("brim_width", new ConfigOptionFloat(5.));
        const Placed brimmed = place(110., 150.);
        CHECK_THAT(gap(brimmed.tower, part) - gap(bare.tower, part), Catch::Matchers::WithinAbs(10., 0.5));

        // Where it stands clear by today's measure it is his choice, room or not.
        const Placed kept = place(170. + gap(bare.tower, part) + 5.5, 100.);
        CHECK_FALSE(kept.moved);
    }
    SECTION("inside a frame that fills the plate")
    {
        add(3., 3., 244., 244., true);
        const Placed bare = place(5., 100.);
        CHECK(bare.moved);
        CHECK_FALSE(bare.overlaps);
        config.set("enable_support", true);
        const Placed supported = place(5., 100.);
        CHECK(supported.tower.min == bare.tower.min);
        CHECK_FALSE(supported.overlaps);
    }
}
