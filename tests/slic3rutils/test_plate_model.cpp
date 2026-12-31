#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include <boost/beast/core/detail/base64.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/TriangleMesh.hpp"
#include "slic3r/GUI/PlateModel.hpp"
#include "test_utils.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

const std::atomic<bool> KEEP_GOING{false};

struct SavedModel
{
    nlohmann::json about;
    std::string    bytes;

    template<class Number> Number number(size_t offset) const
    {
        Number value;
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    }
};

// Takes it apart the way the page does.
SavedModel read(const boost::filesystem::path& file)
{
    boost::filesystem::ifstream in(file, std::ios::binary);
    const std::string           script{std::istreambuf_iterator<char>(in), {}};
    const std::string           call = "Home.shapeArrived(", end = "\");\n";
    const size_t                split = script.find("},\"");
    REQUIRE(script.compare(0, call.size(), call) == 0);
    REQUIRE(split != std::string::npos);
    const std::string text = script.substr(split + 3, script.size() - end.size() - split - 3);

    SavedModel model;
    model.about = nlohmann::json::parse(script.substr(call.size(), split + 1 - call.size()));
    namespace base64 = boost::beast::detail::base64;
    model.bytes.resize(base64::decoded_size(text.size()));
    model.bytes.resize(base64::decode(model.bytes.data(), text.data(), text.size()).first);
    return model;
}

PlatePart cube(float at, std::uint32_t color)
{
    indexed_triangle_set shape = its_make_cube(20., 20., 10.);
    for (Vec3f& vertex : shape.vertices)
        vertex += Vec3f(at, at, 0.f);
    return {std::move(shape), color};
}

} // namespace

TEST_CASE("The 3D view gets every part with its colour and place", "[PlateModel]")
{
    ScopedTemporaryDir dir;
    const auto         file = dir.path() / PLATE_MODEL_FILE;
    REQUIRE(write_plate_model(file, {Vec2f(200.f, 100.f), {cube(10.f, 0xC02C2C), cube(50.f, 0x00000A)}}, KEEP_GOING));

    const SavedModel model = read(file);
    CHECK(model.about["bed"] == nlohmann::json({200.f, 100.f}));
    CHECK(model.about["height"].get<float>() == Catch::Approx(10.f));
    REQUIRE(model.about["parts"].size() == 2);
    CHECK(model.about["parts"][0]["color"] == "#C02C2C");
    CHECK(model.about["parts"][1]["color"] == "#00000A");
    CHECK(model.about["parts"][0]["points"] == 8);
    CHECK(model.about["parts"][0]["faces"] == 12);

    const size_t one = 8 * 3 * sizeof(std::uint16_t) + 12 * 3 * sizeof(std::uint32_t);
    REQUIRE(model.bytes.size() == 2 * one);
    const float unit = model.about["unit"].get<float>();
    float       low = 1000.f, high = 0.f;
    for (size_t point = 0; point < 8; ++point) {
        const float x = model.number<std::uint16_t>(one + point * 3 * sizeof(std::uint16_t)) * unit;
        low           = std::min(low, x);
        high          = std::max(high, x);
    }
    CHECK(low == Catch::Approx(50.f).margin(0.01));
    CHECK(high == Catch::Approx(70.f).margin(0.01));
    for (size_t corner = 0; corner < 36; ++corner)
        CHECK(model.number<std::uint32_t>(8 * 3 * sizeof(std::uint16_t) + corner * sizeof(std::uint32_t)) < 8);
}

TEST_CASE("A detailed part is simplified for the 3D view but keeps its size", "[PlateModel]")
{
    ScopedTemporaryDir   dir;
    const auto           file = dir.path() / PLATE_MODEL_FILE;
    indexed_triangle_set ball = its_make_sphere(30., 0.05);
    for (Vec3f& vertex : ball.vertices)
        vertex += Vec3f(100.f, 100.f, 30.f);
    const size_t before = ball.indices.size(), wanted = 1000;
    REQUIRE(before > 4 * wanted);
    REQUIRE(write_plate_model(file, {Vec2f(200.f, 200.f), {{ball, 0xFFFFFF}}}, KEEP_GOING, wanted));

    const SavedModel model = read(file);
    const size_t     faces = model.about["parts"][0]["faces"];
    CHECK(faces <= wanted);
    CHECK(faces > wanted / 2);
    CHECK(model.about["height"].get<float>() == Catch::Approx(60.f).margin(0.5));
}

TEST_CASE("No 3D view for an empty plate or when the app closes", "[PlateModel]")
{
    ScopedTemporaryDir      dir;
    const auto              file = dir.path() / PLATE_MODEL_FILE;
    const std::atomic<bool> closing{true};
    CHECK_FALSE(write_plate_model(file, {}, KEEP_GOING));
    CHECK_FALSE(write_plate_model(file, {Vec2f(200.f, 200.f), {cube(10.f, 0xFFFFFF)}}, closing));
    CHECK_FALSE(boost::filesystem::exists(file));
}
