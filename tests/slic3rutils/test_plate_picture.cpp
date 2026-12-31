#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <fstream>
#include <string>
#include <thread>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include <wx/image.h>
#include <wx/imagpng.h>
#include <wx/wfstream.h>

#include "libslic3r/TriangleMesh.hpp"
#include "slic3r/GUI/BedPictures.hpp"
#include "slic3r/GUI/PlateModel.hpp"
#include "slic3r/GUI/PlatePicture.hpp"
#include "slic3r/GUI/PlatePictureStore.hpp"
#include "test_utils.hpp"

namespace fs = boost::filesystem;
using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

constexpr std::uint32_t PINK = 0xFF2E88;
constexpr std::uint32_t TEAL = 0x00A6A6;

const std::atomic<bool> KEEP_GOING{false};

PlatePart box(const Vec3f& corner, double x, double y, double z, std::uint32_t color)
{
    indexed_triangle_set shape = its_make_cube(x, y, z);
    for (Vec3f& vertex : shape.vertices)
        vertex += corner;
    return {std::move(shape), color};
}

PlateScene tower() { return {Vec2f(200.f, 200.f), {box(Vec3f(80.f, 80.f, 0.f), 40., 40., 100., PINK)}}; }

struct Pixel
{
    int red, green, blue, alpha;
};

Pixel at(const PlateImage& image, const Vec3f& where)
{
    const int           x     = int(where.x() * float(image.width));
    const int           y     = int(where.y() * float(image.height));
    const std::uint8_t* color = &image.rgba[(size_t(y) * image.width + x) * 4];
    return {color[0], color[1], color[2], color[3]};
}

bool is_pink(const Pixel& pixel) { return pixel.alpha == 255 && pixel.red > 2 * pixel.green && pixel.blue > pixel.green; }

PlatePictureSet titled(const std::string& title)
{
    PlatePictureSet set;
    set.title = title;
    return set;
}

// Drawing 32 pictures of a small scene is enough to test with, there is no need for a real model.
PlateScene small_scene() { return {Vec2f(200.f, 200.f), {box(Vec3f(90.f, 90.f, 0.f), 20., 20., 10., TEAL)}}; }

} // namespace

TEST_CASE("The whole bed and the top of the print are in the picture", "[PlatePicture]")
{
    for (const Vec2f& bed : {Vec2f(260.f, 260.f), Vec2f(350.f, 350.f), Vec2f(300.f, 120.f)})
        for (const float height : {0.f, 3.f, 250.f}) {
            const PlateCamera camera(bed, height);
            for (int corner = 0; corner < 8; ++corner) {
                const Vec3f seen = camera.project(Vec3f(corner & 1 ? bed.x() : 0.f, corner & 2 ? bed.y() : 0.f, corner & 4 ? height : 0.f));
                CHECK(seen.x() > 0.f);
                CHECK(seen.x() < 1.f);
                CHECK(seen.y() > 0.f);
                CHECK(seen.y() < 1.f);
            }
        }
}

TEST_CASE("A plate is drawn in the colour of its filament", "[PlatePicture]")
{
    const PlateScene  scene = tower();
    const PlateCamera camera(scene.bed, scene.height());
    const PlateImage  image = draw_plate(scene, scene.height());

    CHECK(is_pink(at(image, camera.project(Vec3f(100.f, 100.f, 100.f)))));
    CHECK(at(image, Vec3f(0.01f, 0.01f, 0.f)).alpha == 0);
}

TEST_CASE("What isn't printed yet is missing, and the cut is closed", "[PlatePicture]")
{
    const PlateScene  scene = tower();
    const PlateCamera camera(scene.bed, scene.height());
    const PlateImage  image = draw_plate(scene, 40.f);

    CHECK(at(image, camera.project(Vec3f(100.f, 100.f, 99.f))).alpha == 0);
    // Looking down on the cut. Without it being filled the darker walls inside would show.
    const Pixel cut = at(image, camera.project(Vec3f(100.f, 100.f, 40.f)));
    CHECK(is_pink(cut));
    const Pixel wall = at(image, camera.project(Vec3f(100.f, 80.f, 20.f)));
    CHECK(cut.red > wall.red);
}

TEST_CASE("The part in front hides the one behind it, in either order", "[PlatePicture]")
{
    PlateScene  scene{Vec2f(200.f, 200.f), {box(Vec3f(80.f, 40.f, 0.f), 40., 10., 60., PINK), box(Vec3f(80.f, 60.f, 0.f), 40., 10., 20., TEAL)}};
    const Vec3f on_front = PlateCamera(scene.bed, scene.height()).project(Vec3f(100.f, 40.f, 30.f));
    CHECK(is_pink(at(draw_plate(scene, 60.f), on_front)));
    std::swap(scene.parts[0], scene.parts[1]);
    CHECK(is_pink(at(draw_plate(scene, 60.f), on_front)));
}

TEST_CASE("Colours are counted once, however many parts have them", "[PlatePicture]")
{
    CHECK(PlateScene().color_count() == 0);
    PlateScene scene = tower();
    scene.parts.push_back(box(Vec3f(0.f, 0.f, 0.f), 1., 1., 1., PINK));
    CHECK(scene.color_count() == 1);
    scene.parts.push_back(box(Vec3f(0.f, 0.f, 0.f), 1., 1., 1., TEAL));
    CHECK(scene.color_count() == 2);
}

TEST_CASE("An empty plate and one cut at the bottom have nothing on them", "[PlatePicture]")
{
    for (const PlateImage& image : {draw_plate(PlateScene(), 10.f), draw_plate(tower(), -1.f)})
        CHECK(std::all_of(image.rgba.begin(), image.rgba.end(), [](std::uint8_t value) { return value == 0; }));
}

TEST_CASE("The edge of the bed goes around it once", "[PlatePicture]")
{
    std::vector<BedLine> edge;
    for (const BedLine& line : bed_lines(Vec2f(260.f, 250.f), 0.f))
        if (line.kind == BedLine::Kind::Edge)
            edge.push_back(line);
    REQUIRE(edge.size() == 4);
    for (size_t i = 0; i < edge.size(); ++i) {
        CHECK(edge[i].ends[2] == Catch::Approx(edge[(i + 1) % 4].ends[0]));
        CHECK(edge[i].ends[3] == Catch::Approx(edge[(i + 1) % 4].ends[1]));
    }
}

TEST_CASE("Half the size keeps the colour of a see-through edge", "[PlatePicture]")
{
    // Two pink pixels, one half see-through, and two with nothing in them.
    const PlateImage image{2, 2, {255, 46, 136, 255, 255, 46, 136, 127, 0, 0, 0, 0, 0, 0, 0, 0}};
    const PlateImage half = half_size(image);
    REQUIRE(half.width == 1);
    REQUIRE(half.height == 1);
    CHECK(half.rgba == std::vector<std::uint8_t>{255, 46, 136, 95});

    const PlateImage nothing = half_size({2, 2, std::vector<std::uint8_t>(16, 0)});
    CHECK(nothing.rgba == std::vector<std::uint8_t>(4, 0));
}

TEST_CASE("The stages go from an empty bed to the whole print", "[PlatePictureStore]")
{
    CHECK(plate_stage_at(0.) == 0);
    CHECK(plate_stage_at(-1.) == 0);
    CHECK(plate_stage_at(1.) == PlatePictureSet::STAGES);
    CHECK(plate_stage_at(2.) == PlatePictureSet::STAGES);
    CHECK(plate_stage_at(0.999) == PlatePictureSet::STAGES - 1);
    for (int stage = 1; stage <= PlatePictureSet::STAGES; ++stage) {
        CHECK(plate_stage_height(stage) > plate_stage_height(stage - 1));
        CHECK(plate_stage_at(plate_stage_height(stage)) == stage);
    }
}

TEST_CASE("A job is recognised by the name its printer reports", "[PlatePictureStore]")
{
    CHECK(printer_file_title("gta6 flamingo (v2)", 1, 1) == "gta6_flamingo_v2");
    CHECK(printer_file_title("cover", 3, 4) == "cover_plate3");
    CHECK(printer_file_title("\xE6\xB5\xB7", 1, 1) == "Plate");

    CHECK(is_same_job("gta6_flamingo.gcode", "gta6_flamingo"));
    CHECK(is_same_job("/usr/data/printer_data/gcodes/gta6_flamingo.gcode", "gta6_flamingo"));
    CHECK(is_same_job("GTA6_flamingo.gcode.3mf", "gta6_flamingo"));
    CHECK(is_same_job("gta6_flamingo.3mf", "gta6_flamingo"));
    CHECK_FALSE(is_same_job("gta6_flamingo_plate2.gcode", "gta6_flamingo"));
    CHECK_FALSE(is_same_job("", ""));
}

TEST_CASE("A set is there as a whole or not at all", "[PlatePictureStore]")
{
    ScopedTemporaryDir dir;
    const fs::path     folder = dir.path() / "printers" / "k2";
    CHECK_FALSE(read_plate_set(folder));

    PlatePictureSet set = titled("cover");
    set.source          = "123-456";
    set.plates          = 3;
    REQUIRE(draw_plate_set(folder, small_scene(), set, KEEP_GOING));
    const auto saved = read_plate_set(folder);
    REQUIRE(saved);
    CHECK(saved->title == "cover");
    CHECK(saved->source == "123-456");
    CHECK(saved->plates == 3);
    CHECK(saved->has_big);
    CHECK(saved->tried_model);
    CHECK(fs::file_size(folder / PLATE_MODEL_FILE) > 0);
    CHECK(saved->bed == Vec2f(200.f, 200.f));
    CHECK(saved->height == Catch::Approx(10.f));
    for (int stage = 1; stage <= PlatePictureSet::STAGES; ++stage)
        for (const PictureSize size : {PictureSize::Small, PictureSize::Big})
            CHECK(fs::file_size(folder / plate_stage_file(stage, size)) > 0);

    // Closing the app half way through keeps what was there.
    const std::atomic<bool> cancelled{true};
    CHECK_FALSE(draw_plate_set(folder, small_scene(), titled("next"), cancelled));
    CHECK(read_plate_set(folder)->title == "cover");
    CHECK(std::distance(fs::directory_iterator(folder.parent_path()), fs::directory_iterator()) == 1);
}

TEST_CASE("A project is drawn again when it was saved or comes from an older version", "[PlatePictureStore]")
{
    CHECK_FALSE(is_up_to_date(std::nullopt, "123-456"));
    PlatePictureSet set;
    set.source  = "123-456";
    set.has_big = true;
    set.tried_model = true;
    CHECK(is_up_to_date(set, "123-456"));
    CHECK_FALSE(is_up_to_date(set, "789-456"));
    set.has_big = false;
    CHECK_FALSE(is_up_to_date(set, "123-456"));
    set.has_big     = true;
    set.tried_model = false;
    CHECK_FALSE(is_up_to_date(set, "123-456"));
}

TEST_CASE("A printer is as far as its layers, or its percentage without them", "[BedPictures]")
{
    Fleet::PrinterStatus status;
    status.state    = Fleet::PrinterState::Printing;
    status.progress = 0.6;
    CHECK(printed_part(status) == Catch::Approx(0.6));
    status.layer        = 25;
    status.total_layers = 100;
    CHECK(printed_part(status) == Catch::Approx(0.25));
    status.state = Fleet::PrinterState::Finished;
    CHECK(printed_part(status) == Catch::Approx(1.));
}

TEST_CASE("Pictures keep their colours and what is see-through", "[PlatePictureStore]")
{
    ScopedTemporaryDir dir;
    const PlateScene   scene = small_scene();
    REQUIRE(draw_plate_set(dir.path() / "set", scene, titled("cover"), KEEP_GOING));

    wxImage           image;
    wxPNGHandler      png;
    wxFileInputStream stream(wxString::FromUTF8((dir.path() / "set" / plate_stage_file(PlatePictureSet::STAGES)).string()));
    REQUIRE(png.LoadFile(&image, stream, false));
    REQUIRE(image.HasAlpha());
    CHECK(image.GetWidth() == PLATE_PICTURE_WIDTH);
    CHECK(image.GetAlpha(2, 2) == 0);
    const Vec3f top = PlateCamera(scene.bed, scene.height()).project(Vec3f(100.f, 100.f, 10.f));
    const int   x = int(top.x() * PLATE_PICTURE_WIDTH), y = int(top.y() * PLATE_PICTURE_HEIGHT);
    CHECK(image.GetAlpha(x, y) == 255);
    CHECK(image.GetRed(x, y) < 10);
    CHECK(image.GetGreen(x, y) > 120);
}

TEST_CASE("A copied set takes the place of the last one", "[PlatePictureStore]")
{
    ScopedTemporaryDir      dir;
    const PlatePictureStore store(dir.path() / "pictures");
    REQUIRE(draw_plate_set(dir.path() / "first", small_scene(), titled("first"), KEEP_GOING));
    REQUIRE(draw_plate_set(dir.path() / "second", small_scene(), titled("second"), KEEP_GOING));

    REQUIRE(copy_plate_set(dir.path() / "first", store.printer("k2")));
    REQUIRE(copy_plate_set(dir.path() / "second", store.printer("k2")));
    CHECK(read_plate_set(store.printer("k2"))->title == "second");
    CHECK(fs::exists(store.printer("k2") / plate_stage_file(1)));
    CHECK(fs::exists(store.printer("k2") / PLATE_MODEL_FILE));

    CHECK_FALSE(copy_plate_set(dir.path() / "never drawn", store.printer("k2")));
    CHECK(read_plate_set(store.printer("k2"))->title == "second");
}

TEST_CASE("Only the pictures of projects and jobs still around are kept", "[PlatePictureStore]")
{
    ScopedTemporaryDir      dir;
    const PlatePictureStore store(dir.path());
    CHECK(store.project("D:\\Prints\\Cover.3mf") == store.project("d:/prints/cover.3mf"));
    CHECK(store.project("D:\\Prints\\Cover.3mf") != store.project("D:\\Prints\\Cover2.3mf"));

    CHECK_NOTHROW(store.keep_queued({})); // there is no folder yet
    for (const fs::path& folder : {store.project("a.3mf"), store.project("b.3mf"), store.queued("1"), store.queued("2"), store.printer("k2")})
        fs::create_directories(folder);
    store.keep_projects({"b.3mf", "c.3mf"});
    store.keep_queued({"1"});
    CHECK_FALSE(fs::exists(store.project("a.3mf")));
    CHECK(fs::exists(store.project("b.3mf")));
    CHECK(fs::exists(store.queued("1")));
    CHECK_FALSE(fs::exists(store.queued("2")));
    CHECK(fs::exists(store.printer("k2")));
}

TEST_CASE("Clearing out leaves a set alone that is still being drawn", "[PlatePictureStore]")
{
    ScopedTemporaryDir       dir;
    const PlatePictureStore  store(dir.path());
    const auto               being_drawn = [&store](const char* file) { return fs::path(store.project(file).string() + ".new"); };
    fs::create_directories(being_drawn("kept.3mf"));
    fs::create_directories(being_drawn("gone.3mf"));
    store.keep_projects({"kept.3mf"});
    CHECK(fs::exists(being_drawn("kept.3mf")));
    CHECK_FALSE(fs::exists(being_drawn("gone.3mf")));
}

TEST_CASE("The stamp of a file tells when it was saved again", "[PlatePictureStore]")
{
    ScopedTemporaryDir dir;
    const fs::path     file = dir.path() / "cover.3mf";
    CHECK(file_stamp(file).empty());
    std::ofstream(file.string()) << "one";
    const std::string before = file_stamp(file);
    CHECK_FALSE(before.empty());
    std::ofstream(file.string()) << "three";
    CHECK(file_stamp(file) != before);
}

TEST_CASE("Pictures are worked on in order, and closing drops the rest", "[PlatePictureStore]")
{
    std::string       order;
    std::atomic<bool> started{false}, noticed{false};
    {
        PlatePictureWorker worker;
        worker.add([&](const std::atomic<bool>&) { order += "a"; });
        worker.add([](const std::atomic<bool>&) { throw std::runtime_error("disk full"); });
        worker.add([&](const std::atomic<bool>&) { order += "b"; });
        worker.add([&](const std::atomic<bool>& cancelled) {
            started = true;
            while (!cancelled.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            noticed = true;
        });
        worker.add([&](const std::atomic<bool>&) { order += "never"; });
        while (!started.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(noticed.load());
    CHECK(order == "ab");
}

TEST_CASE("A close-up leaves out the empty bed", "[PlatePicture]")
{
    const PlateScene close = close_up({Vec2f(200.f, 200.f), {box(Vec3f(80.f, 90.f, 0.f), 40., 10., 100., PINK), box(Vec3f(130.f, 80.f, 0.f), 10., 10., 5., TEAL)}});
    CHECK(close.bed.x() == Catch::Approx(60.f));
    CHECK(close.bed.y() == Catch::Approx(20.f));
    CHECK(close.height() == Catch::Approx(100.f));
    CHECK(close.parts[0].shape.vertices.front().x() >= 0.f);
    CHECK(close_up({Vec2f(200.f, 200.f), {}}).bed.x() == Catch::Approx(200.f));
}
