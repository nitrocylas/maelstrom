// Whether a plate changed after Fleet sliced it. Missing a change prints the old version, seeing one that isn't there
// teaches him to click the question away.
#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "slic3r/GUI/PlateFingerprint.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

struct TestPlate
{
    Model              model;
    DynamicPrintConfig presets = DynamicPrintConfig::full_print_config();
    DynamicPrintConfig plate;
    Vec3d              origin = Vec3d::Zero();
    int                project = 1;
    std::string        printer = "K2";

    TestPlate()
    {
        for (const char* name : {"cover", "stand"}) {
            ModelObject* object = model.add_object();
            object->name        = name;
            object->add_volume(make_cube(20., 10., 5.));
            object->add_instance()->set_offset(Vec3d(50., 60., 0.));
        }
    }
    // Only the first object is on the plate.
    PlateFingerprint look() const
    {
        PlateFingerprint print = take_fingerprint(model, {{0, 0}}, origin, presets, plate);
        print.project          = project;
        print.printer_preset   = printer;
        return print;
    }
};

} // namespace

TEST_CASE("A change on the plate after slicing is seen", "[Fleet][PlateFingerprint]")
{
    TestPlate              plate;
    const PlateFingerprint sliced = plate.look();
    ModelObject&           cover  = *plate.model.objects[0];
    ModelVolume&           volume = *cover.volumes[0];

    SECTION("moved") { cover.instances[0]->set_offset(Vec3d(51., 60., 0.)); }
    SECTION("turned") { cover.instances[0]->set_rotation(Vec3d(0., 0., 0.1)); }
    SECTION("wall count") { plate.presets.set_key_value("wall_loops", new ConfigOptionInt(7)); }
    SECTION("a setting of the object") { cover.config.set_key_value("wall_loops", new ConfigOptionInt(7)); }
    SECTION("a setting of the plate") { plate.plate.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(PrintSequence::ByObject)); }
    SECTION("filament of a part") { volume.config.set_key_value("extruder", new ConfigOptionInt(2)); }
    SECTION("a part more") { cover.add_volume(make_cube(1., 1., 1.)); }
    SECTION("another mesh of the same kind") { volume.set_mesh(make_cube(20., 10., 6.)); }
    SECTION("painted")
    {
        TriangleSelector::TriangleSplittingData data;
        data.triangles_to_split.emplace_back(0, 0);
        data.bitstream = {true, false, false, false};
        volume.mmu_segmentation_facets.set_data(std::move(data));
    }
    CHECK_FALSE(is_same_plate(sliced, plate.look()));
}

TEST_CASE("What doesn't change the plate raises no alarm", "[Fleet][PlateFingerprint]")
{
    TestPlate              plate;
    const PlateFingerprint sliced = plate.look();
    ModelObject&           cover  = *plate.model.objects[0];

    SECTION("nothing at all") {}
    SECTION("another plate") { plate.model.objects[1]->instances[0]->set_offset(Vec3d(1., 1., 0.)); }
    SECTION("rounding in a project file") { cover.instances[0]->set_offset(Vec3d(50.00001, 60., 0.)); }
    SECTION("the plate has another place among the others")
    {
        plate.origin = Vec3d(400., 0., 0.);
        cover.instances[0]->set_offset(Vec3d(450., 60., 0.));
    }
    SECTION("the first filament written down") { cover.volumes[0]->config.set_key_value("extruder", new ConfigOptionInt(1)); }
    SECTION("only the name of the profile") { plate.presets.set_key_value("print_settings_id", new ConfigOptionString("mine")); }
    SECTION("another project is open")
    {
        plate.project = 2;
        cover.instances[0]->set_offset(Vec3d(1., 1., 0.));
    }
    SECTION("another printer is picked for the next slice")
    {
        plate.printer = "H2C";
        plate.presets.set_key_value("wall_loops", new ConfigOptionInt(7));
        cover.instances[0]->set_offset(Vec3d(80., 60., 0.));
    }
    CHECK(is_same_plate(sliced, plate.look()));
}
