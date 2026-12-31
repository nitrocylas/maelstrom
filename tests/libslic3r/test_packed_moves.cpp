#include <catch2/catch_all.hpp>

#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCode/PackedMoves.hpp"

#include <algorithm>
#include <cmath>

using namespace Slic3r;
using Move = GCodeProcessorResult::MoveVertex;

// Like a real plate: settings that hardly change next to positions that always do.
static std::vector<Move> long_print(size_t count)
{
    std::vector<Move> moves(count);
    for (size_t i = 0; i < count; ++i) {
        moves[i].gcode_id    = unsigned(i);
        moves[i].type        = i % 7 == 0 ? EMoveType::Travel : EMoveType::Extrude;
        moves[i].position    = Vec3f(std::sin(float(i)) * 100.f, std::cos(float(i)) * 100.f, 0.2f * float(i / 1000));
        moves[i].feedrate    = 120.f;
        moves[i].temperature = 220.f;
        moves[i].layer_id    = unsigned(i / 1000);
    }
    return moves;
}

static bool same(const std::vector<Move> &a, const std::vector<Move> &b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const Move &x, const Move &y) {
               return x.gcode_id == y.gcode_id && x.type == y.type && x.position == y.position && x.feedrate == y.feedrate &&
                      x.temperature == y.temperature && x.layer_id == y.layer_id && x.object_label_id == y.object_label_id;
           });
}

TEST_CASE("Packed moves come back exactly as they were", "[PackedMoves]")
{
    // One move, a block that isn't full, one that just is, and one move more.
    const size_t count = GENERATE(size_t(1), size_t(1000), size_t(32768), size_t(32769), size_t(200000));
    GCodeProcessorResult result;
    const std::vector<Move> before = long_print(count);
    result.moves = before;

    result.pack_moves();
    CHECK(result.moves.empty());
    CHECK(result.moves.capacity() == 0);
    CHECK(result.has_moves());
    CHECK(same(result.unpacked_moves(), before));
    CHECK(result.moves.empty()); // only a look, they stay packed

    result.unpack_moves();
    CHECK(same(result.moves, before));
    CHECK(result.packed_moves.empty());
}

TEST_CASE("Packing saves most of the memory", "[PackedMoves]")
{
    const std::vector<Move> moves = long_print(200000);
    PackedMoves packed;
    REQUIRE(packed.pack(moves.data(), moves.size(), sizeof(Move)));
    CHECK(packed.packed_bytes() * 3 < moves.size() * sizeof(Move));
}

TEST_CASE("A result without moves stays without them", "[PackedMoves]")
{
    GCodeProcessorResult result;
    result.pack_moves();
    result.unpack_moves();
    CHECK_FALSE(result.has_moves());
    CHECK(result.unpacked_moves().empty());
}

TEST_CASE("Packed moves follow a copy and go with a reset", "[PackedMoves]")
{
    GCodeProcessorResult result;
    result.moves = long_print(5000);
    result.pack_moves();
    GCodeProcessorResult copy;
    copy = result;
    result.reset();
    CHECK_FALSE(result.has_moves());
    CHECK(same(copy.unpacked_moves(), long_print(5000)));
}

TEST_CASE("Records blosc can't shuffle are refused", "[PackedMoves]")
{
    const std::vector<char> data(1024);
    PackedMoves packed;
    CHECK_FALSE(packed.pack(data.data(), 1, 256));
    CHECK_FALSE(packed.pack(nullptr, 4, 16));
    CHECK(packed.empty());
}
