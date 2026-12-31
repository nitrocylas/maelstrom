#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "slic3r/Fleet/PrinterLink.hpp"
#include "slic3r/Fleet/SpaghettiDetector.hpp"
#include "slic3r/Fleet/StillCamera.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>

using namespace Slic3r::Fleet;
using Catch::Approx;

namespace {

std::string file(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

Picture plain(int width, int height, uint8_t shade) { return {width, height, std::vector<uint8_t>(size_t(width) * height * 3, shade)}; }

std::string unit(char type, const std::string& body) { return std::string("\0\0\1", 3) + type + body; }

} // namespace

TEST_CASE("The whole picture is squeezed into the model's square", "[Fleet][Spaghetti]")
{
    Picture picture = plain(4, 2, 0);
    for (int y = 0; y < 2; ++y)
        for (int x = 2; x < 4; ++x)
            picture.rgb[(y * 4 + x) * 3] = 255; // the right half is red
    const std::vector<float> input = model_input(picture, 2);
    REQUIRE(input.size() == 12);
    CHECK(input[0] == Approx(0));
    CHECK(input[1] == Approx(1));
    CHECK(input[3] == Approx(1));
    CHECK(input[4] == Approx(0)); // no green
}

TEST_CASE("Boxes around the same strand count once", "[Fleet][Spaghetti]")
{
    const std::vector<Strand> kept = without_overlaps({{0, 0, 0.5, 0.5, 0.3}, {0.02, 0, 0.5, 0.5, 0.6}, {0.6, 0.6, 0.9, 0.9, 0.2}});
    REQUIRE(kept.size() == 2);
    CHECK(kept[0].confidence == Approx(0.6));
    CHECK(total_confidence(kept) == Approx(0.8));
}

TEST_CASE("The detector sees loose strands and nothing on an empty picture", "[Fleet][Spaghetti]")
{
    std::string                              error;
    const std::unique_ptr<SpaghettiDetector> detector = SpaghettiDetector::load(std::string(TEST_DATA_DIR) + "/../../resources/spaghetti", error);
    INFO(error);
    REQUIRE(detector != nullptr);

    Picture strands;
    REQUIRE(decode_jpeg(file(std::string(TEST_DATA_DIR) + "/spaghetti/strands.jpg"), strands));
    std::vector<Strand> found;
    REQUIRE(detector->find(strands, found, error));
    REQUIRE_FALSE(found.empty());
    CHECK(found[0].confidence > 0.2);
    CHECK(found[0].left > 0.3); // below the nozzle
    CHECK(found[0].right < 0.55);

    REQUIRE(detector->find(plain(1280, 720, 90), found, error));
    CHECK(found.empty());
    CHECK_FALSE(detector->find(Picture{}, found, error));
}

TEST_CASE("The bed is looked at in overlapping squares", "[Fleet][Spaghetti]")
{
    const std::vector<Window> windows = windows_of(1280, 720);
    REQUIRE(windows.size() == 4); // everything, then three squares
    CHECK(windows[0].width == 1280);
    CHECK(windows[1].x == 0);
    CHECK(windows[2].x < windows[1].x + windows[1].width);
    CHECK(windows[3].x + windows[3].width == 1280);
    for (size_t i = 1; i < windows.size(); ++i) {
        CHECK(windows[i].width == 540);
        CHECK(windows[i].y + windows[i].height == 720);
    }
    CHECK(windows_of(640, 480).size() == 4);
    CHECK(windows_of(480, 640).size() == 1); // upright
}

TEST_CASE("What is found in a square lands in the right place of the picture", "[Fleet][Spaghetti]")
{
    // Finds the one white spot.
    struct Finder : StrandFinder
    {
        bool find(const Picture& picture, std::vector<Strand>& strands, std::string&) override
        {
            strands.clear();
            for (int y = 0; y < picture.height; ++y)
                for (int x = 0; x < picture.width; ++x)
                    if (picture.rgb[(size_t(y) * picture.width + x) * 3] == 255)
                        strands.push_back({double(x) / picture.width, double(y) / picture.height, double(x + 1) / picture.width,
                                           double(y + 1) / picture.height, 0.5});
            return true;
        }
    } finder;
    Picture picture = plain(1280, 720, 0);
    picture.rgb[(size_t(700) * 1280 + 1200) * 3] = 255;
    std::vector<Strand> strands;
    std::string         error;
    REQUIRE(find_closely(finder, picture, strands, error));
    REQUIRE(strands.size() == 1); // seen twice, told once
    CHECK(strands[0].left == Approx(1200. / 1280));
    CHECK(strands[0].top == Approx(700. / 720));
    CHECK_FALSE(find_closely(finder, Picture{}, strands, error));
}

TEST_CASE("A missing detector says so", "[Fleet][Spaghetti]")
{
    std::string error;
    CHECK(SpaghettiDetector::load(std::string(TEST_DATA_DIR) + "/nothing_here", error) == nullptr);
    CHECK_FALSE(error.empty());
}

TEST_CASE("One JPEG is cut out of a camera's stream", "[Fleet][StillCamera]")
{
    const std::string jpeg = "\xff\xd8\xff\xe0picture\xff\xd9";
    CHECK(first_jpeg("--frame\r\n\r\n" + jpeg + "\r\n--frame\r\n\xff\xd8\xff") == jpeg);
    CHECK(first_jpeg("--frame\r\n\r\n" + jpeg.substr(0, 9)).empty());
    CHECK(first_jpeg("").empty());
}

TEST_CASE("A keyframe is put together with settings sent earlier", "[Fleet][StillCamera]")
{
    const std::string sps = unit(0x67, "s"), pps = unit(0x68, "p"), key = unit(0x65, "k"), between = unit(0x41, "b");
    KeyframeCollector collector;
    std::string       keyframe;
    CHECK_FALSE(collector.add(key, keyframe)); // nothing to decode it with yet
    CHECK_FALSE(collector.add(sps + pps, keyframe));
    CHECK_FALSE(collector.add(between, keyframe));
    CHECK(keyframe.empty());
    CHECK(collector.add(key + key, keyframe)); // in two slices
    CHECK(keyframe == sps + pps + key + key);
    const std::string newer = unit(0x67, "n");
    CHECK(collector.add(newer + pps + key, keyframe));
    CHECK(keyframe == newer + pps + key);
}

TEST_CASE("Broken pictures are refused", "[Fleet][StillCamera]")
{
    Picture picture;
    CHECK_FALSE(decode_jpeg("", picture));
    CHECK_FALSE(decode_jpeg("not a picture", picture));
    CHECK_FALSE(decode_h264("not a video", picture));

    // One picture of a camera, whole and with a piece lost on the way.
    const std::string whole = file(std::string(TEST_DATA_DIR) + "/spaghetti/strands.h264");
    REQUIRE(decode_h264(whole, picture));
    CHECK(picture.width == 640);
    CHECK_FALSE(decode_h264(whole.substr(0, whole.size() / 2), picture));
    std::string torn = whole;
    torn.erase(torn.size() / 2, 400);
    CHECK_FALSE(decode_h264(torn, picture));
}

namespace {

// A P1S that only has its camera.
class CameraOnlyLink : public PrinterLink
{
public:
    explicit CameraOnlyLink(std::string jpeg) : m_jpeg(std::move(jpeg)) {}
    PrinterStatus poll() override { return {}; }
    bool          wants_3mf() const override { return true; }
    Result        control(JobAction) override { return Result::failure("no"); }
    Result        send(const SendRequest&, const Progress&, const std::atomic<bool>&) override { return Result::failure("no"); }
    CameraInfo    camera() const override
    {
        CameraInfo info;
        info.kind = CameraKind::Frames;
        return info;
    }
    std::string single_frame(const std::atomic<bool>&) override { return m_jpeg; }

private:
    std::string m_jpeg;
};

} // namespace

TEST_CASE("The pictures of a P1S are watched too", "[Fleet][Spaghetti]")
{
    const std::atomic<bool> never{false};
    const std::string       jpeg = file(std::string(TEST_DATA_DIR) + "/spaghetti/strands.jpg");
    Picture                 picture;
    std::string             error;
    const auto              take = [&](const std::string& sent) {
        const std::unique_ptr<StillCamera> camera = make_still_camera(std::make_shared<CameraOnlyLink>(sent));
        REQUIRE(camera != nullptr);
        return camera->take(picture, error, never);
    };
    CHECK(take(jpeg));
    CHECK(picture.width > 0);
    CHECK_FALSE(take(""));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(take("not a picture"));
}

// Looks through the camera of a real printer, and only looks. Set FLEET_LIVE_K2 to its address and ask for [live].
TEST_CASE("A real K2 sends pictures", "[.][live]")
{
    const char* host = std::getenv("FLEET_LIVE_K2");
    if (host == nullptr)
        SKIP("FLEET_LIVE_K2 isn't set");
    PrinterRecord record;
    record.kind = LinkKind::Creality;
    record.host = host;
    std::string                              error;
    const std::unique_ptr<SpaghettiDetector> detector = SpaghettiDetector::load(std::string(TEST_DATA_DIR) + "/../../resources/spaghetti", error);
    const std::unique_ptr<StillCamera>       camera   = make_still_camera(std::shared_ptr<PrinterLink>(make_link(record)));
    REQUIRE(detector != nullptr);
    REQUIRE(camera != nullptr);
    const std::atomic<bool> never{false};
    for (int i = 0; i < 4; ++i) {
        const auto began = std::chrono::steady_clock::now();
        Picture    picture;
        const bool ok = camera->take(picture, error, never);
        INFO(error);
        REQUIRE(ok);
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - began;
        std::vector<Strand>                 found;
        REQUIRE(detector->find(picture, found, error));
        std::cout << picture.width << "x" << picture.height << " after " << took.count() << " s, strands " << total_confidence(found) << std::endl;
        if (const char* save = std::getenv("FLEET_LIVE_SAVE")) {
            std::ofstream out(std::string(save) + std::to_string(i) + ".ppm", std::ios::binary);
            out << "P6\n" << picture.width << " " << picture.height << "\n255\n";
            out.write(reinterpret_cast<const char*>(picture.rgb.data()), std::streamsize(picture.rgb.size()));
        }
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
}
