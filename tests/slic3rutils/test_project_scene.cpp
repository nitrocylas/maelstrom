// Home draws recent projects from their files, see PlateSceneReader.hpp. These write small ones and read them back.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>

#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "slic3r/GUI/PlatePictureStore.hpp"
#include "slic3r/GUI/PlateSceneReader.hpp"
#include "test_utils.hpp"

namespace fs = boost::filesystem;
using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

constexpr std::uint32_t TEAL = 0x00A6A6;
constexpr std::uint32_t PINK = 0xFF2E88;

struct Cube
{
    double x, y;
    int    filament;
    int    lid_filament = 0; // of a second part in the same object, 0 for none
};

// On a 200 mm bed, so the second plate of two starts at 240.
std::string write_project(const fs::path& folder, const std::vector<Cube>& cubes, int plate_count)
{
    Model model;
    model.set_backup_path((folder / "backup").string());
    for (const Cube& cube : cubes) {
        ModelObject* object = model.add_object();
        object->config.set("extruder", cube.filament); // where the app keeps it for an object of one part
        object->add_volume(make_cube(10., 10., 10.));
        if (cube.lid_filament > 0)
            object->add_volume(make_cube(10., 10., 2.))->config.set("extruder", cube.lid_filament);
        object->add_instance()->set_offset(Vec3d(cube.x, cube.y, 0.));
    }
    DynamicPrintConfig config;
    config.set_deserialize_strict("printable_area", "0x0,200x0,200x200,0x200");
    config.set_key_value("filament_colour", new ConfigOptionStrings{"#00A6A6", "#FF2E88"});

    const std::string                       file = (folder / "cover.3mf").string();
    std::vector<std::unique_ptr<PlateData>> plates;
    StoreParams                             params;
    params.path   = file.c_str();
    params.model  = &model;
    params.config = &config;
    for (int i = 0; i < plate_count; ++i) {
        plates.push_back(std::make_unique<PlateData>());
        plates.back()->plate_index = i;
        params.plate_data_list.push_back(plates.back().get());
    }
    params.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence;
    REQUIRE(store_bbs_3mf(params));
    return file;
}

} // namespace

TEST_CASE("A project file gives its plate in filament colours, without what is parked beside it", "[PlateSceneReader]")
{
    ScopedSlic3rTemporaryDir dir("project_scene");
    const auto project = read_project_scene(write_project(dir.path(), {{50., 50., 1}, {100., 50., 2}, {-60., 50., 2}}, 1));
    REQUIRE(project);
    CHECK(project->plates == 1);
    CHECK(project->scene.bed == Vec2f(200.f, 200.f));
    REQUIRE(project->scene.parts.size() == 2);
    CHECK(project->scene.parts[0].color == TEAL);
    CHECK(project->scene.parts[1].color == PINK);
    CHECK(project->scene.height() == Catch::Approx(10.f));
}

TEST_CASE("Parts of one object keep their own colours", "[PlateSceneReader]")
{
    ScopedSlic3rTemporaryDir dir("project_scene");
    const auto project = read_project_scene(write_project(dir.path(), {{50., 50., 1, 2}}, 1));
    REQUIRE(project);
    REQUIRE(project->scene.parts.size() == 2);
    CHECK(project->scene.color_count() == 2);
}

TEST_CASE("Of several plates in a file the most colourful is drawn, where it lies on its own bed", "[PlateSceneReader]")
{
    ScopedSlic3rTemporaryDir dir("project_scene");
    const auto project = read_project_scene(write_project(dir.path(), {{50., 50., 1}, {260., 50., 1}, {300., 50., 2}}, 2));
    REQUIRE(project);
    CHECK(project->plates == 2);
    REQUIRE(project->scene.parts.size() == 2);
    for (const PlatePart& part : project->scene.parts)
        for (const Vec3f& vertex : part.shape.vertices) {
            CHECK(vertex.x() >= 0.f);
            CHECK(vertex.x() < 80.f);
        }
}

TEST_CASE("Drawing a project file leaves a set that belongs to it", "[PlateSceneReader]")
{
    ScopedSlic3rTemporaryDir dir("project_scene");
    const std::string file   = write_project(dir.path(), {{50., 50., 1}}, 1);
    const fs::path    folder = dir.path() / "pictures" / "cover";
    REQUIRE(draw_project_file(file, folder.string()));
    const auto set = read_plate_set(folder);
    REQUIRE(set);
    CHECK(set->source == file_stamp(file));
    CHECK(set->plates == 1);
}

TEST_CASE("A project with an empty plate has no picture, and one that isn't there is an error", "[PlateSceneReader]")
{
    ScopedSlic3rTemporaryDir dir("project_scene");
    CHECK_FALSE(read_project_scene(write_project(dir.path(), {{-60., 50., 1}}, 1)));
    CHECK_THROWS(read_project_scene((dir.path() / "gone.3mf").string()));
}
