// The preview keeps one vertex per move. These pin what makes that small without losing anything.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_test_macros.hpp>

#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libvgcode/include/GCodeInputData.hpp"
#include "libvgcode/include/Viewer.hpp"
#include "slic3r/GUI/LibVGCode/LibVGCodeWrapper.hpp"

using libvgcode::MoveSettings;
using libvgcode::MoveSettingsList;

TEST_CASE("Equal move settings share one number", "[GCodePreviewMemory]")
{
    MoveSettingsList list;
    const MoveSettings slow{ 100.f, 220.f, 0.02f, 2000.f, 9.f };
    const MoveSettings fast{ 100.f, 220.f, 0.02f, 10000.f, 9.f };
    const uint32_t a = list.add(slow);
    const uint32_t b = list.add(fast);
    CHECK(a != b);
    CHECK(list.add(slow) == a);
    CHECK(list.add(slow) == a);
    CHECK(list.add(fast) == b);
    CHECK(list.size() == 3); // with the empty set
    CHECK(list[a] == slow);
    CHECK(list[b] == fast);
}

TEST_CASE("Move settings number 0 is the empty set", "[GCodePreviewMemory]")
{
    MoveSettingsList list;
    CHECK(list.add({}) == 0);
    CHECK(list[0] == MoveSettings());
    CHECK(list[99] == MoveSettings()); // a number from another list must not read past the end
}

TEST_CASE("Every move keeps its values on the way into the preview", "[GCodePreviewMemory]")
{
    using Slic3r::GCodeProcessorResult;
    GCodeProcessorResult result;
    for (int i = 0; i < 50; ++i) {
        GCodeProcessorResult::MoveVertex move;
        move.gcode_id          = unsigned(i + 1);
        move.type              = i % 5 == 0 ? Slic3r::EMoveType::Travel : Slic3r::EMoveType::Extrude;
        move.extrusion_role    = i % 5 == 0 ? Slic3r::erNone : Slic3r::erExternalPerimeter;
        move.extruder_id       = static_cast<unsigned char>(i % 4);
        move.cp_color_id       = static_cast<unsigned char>(i % 3);
        move.position          = Slic3r::Vec3f(float(i), float(2 * i), 0.2f);
        move.height            = 0.2f;
        move.width             = 0.42f;
        move.feedrate          = 100.f + float(i);
        move.actual_feedrate   = 90.f + float(i);
        move.mm3_per_mm        = 0.08f;
        move.fan_speed         = i < 25 ? 0.f : 80.f;
        move.temperature       = 220.f;
        move.pressure_advance  = 0.03f;
        move.acceleration      = i % 2 ? 5000.f : 8000.f;
        move.jerk              = 9.f;
        move.time              = { 0.1f * float(i), 0.2f * float(i) };
        move.layer_id          = i < 25 ? 0 : 1;
        result.moves.push_back(move);
    }
    const libvgcode::Viewer         viewer;
    const libvgcode::GCodeInputData data = libvgcode::convert(result, { "#FFFFFF" }, {}, viewer);

    // The first move only says where the head starts. A phantom, which takes no time, may stand before each other one.
    size_t next = 1;
    for (const libvgcode::PathVertex &vertex : data.vertices) {
        REQUIRE(next < result.moves.size());
        const GCodeProcessorResult::MoveVertex &move = result.moves[next];
        CHECK(vertex.gcode_id == move.gcode_id);
        CHECK(vertex.extruder_id == move.extruder_id);
        CHECK(vertex.color_id == move.cp_color_id);
        CHECK(vertex.layer_id == move.layer_id);
        CHECK(vertex.feedrate == move.feedrate);
        CHECK(vertex.width == move.width);
        CHECK(vertex.is_travel() == (move.type == Slic3r::EMoveType::Travel));
        const MoveSettings &settings = data.move_settings[vertex.settings_id];
        CHECK(settings == MoveSettings{ move.fan_speed, move.temperature, move.pressure_advance, move.acceleration, move.jerk });
        if (vertex.position[0] == move.position.x()) {
            CHECK(vertex.times == move.time);
            CHECK(vertex.actual_feedrate == move.actual_feedrate);
            ++next;
        }
    }
    CHECK(next == result.moves.size());
    CHECK(data.move_settings.size() <= 5); // two accelerations with two fan speeds, and the empty one
}
