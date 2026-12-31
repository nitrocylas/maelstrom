#include <catch2/catch_test_macros.hpp>

#include "slic3r/Fleet/RtspCamera.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>

using namespace Slic3r::Fleet;
using namespace std::chrono_literals;

TEST_CASE("A camera that isn't there gives a reason and no picture", "[Fleet][H2C]")
{
    RtspSource source;
    source.host     = "127.0.0.1";
    source.port     = 1; // nothing listens there
    source.path     = "/streaming/live/1";
    source.user     = "bblp";
    source.password = "secret-code";
    int                     pictures = 0;
    const std::atomic<bool> stop{false};
    const std::string       problem = watch_rtsp(source, 1280, 200ms, stop, [&](const Picture&) { ++pictures; return true; });
    CHECK_FALSE(problem.empty());
    CHECK(problem.find("secret-code") == std::string::npos);
    CHECK(pictures == 0);
}

// Needs tools/fake_h2_camera.py running, so it only runs when asked for by its tag. With H2_CAMERA_HOST and
// H2_CAMERA_CODE set it watches a real printer instead.
TEST_CASE("Pictures come out of an encrypted camera stream", "[.H2Camera]")
{
    const char* printer = std::getenv("H2_CAMERA_HOST");
    const char* code    = std::getenv("H2_CAMERA_CODE");
    const char* port    = printer != nullptr ? "322" : std::getenv("FAKE_CAMERA_PORT");
    REQUIRE(port != nullptr);
    REQUIRE((printer == nullptr || code != nullptr));
    RtspSource source;
    source.host     = printer != nullptr ? printer : "127.0.0.1";
    source.port     = static_cast<unsigned short>(std::atoi(port));
    source.path     = "/streaming/live/1";
    source.user     = "bblp";
    source.password = printer != nullptr ? code : "12345678";

    Picture                 last;
    int                     pictures = 0;
    const std::atomic<bool> stop{false};
    const auto              began   = std::chrono::steady_clock::now();
    const std::string       problem = watch_rtsp(source, 1280, 200ms, stop, [&](const Picture& picture) {
        last = picture;
        return ++pictures < 5;
    });
    CHECK(problem == "");
    CHECK(pictures == 5);
    CHECK(last.width == 1280);
    CHECK(last.height == (printer != nullptr ? 822 : 720)); // the H2C's picture is taller than 16:9
    CHECK(std::chrono::steady_clock::now() - began >= 800ms); // ten a second come in, five go out

    if (printer != nullptr)
        return; // no wrong passwords for the real one, it might lock us out
    source.password = "wrong";
    CHECK_FALSE(watch_rtsp(source, 1280, 200ms, stop, [](const Picture&) { return false; }).empty());
}
