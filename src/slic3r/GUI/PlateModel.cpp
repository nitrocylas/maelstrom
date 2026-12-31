#include "PlateModel.hpp"

#include "libslic3r/QuadricEdgeCollapse.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <boost/beast/core/detail/base64.hpp>
#include <boost/filesystem/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r { namespace GUI {

namespace {

// Simplifying this many takes a few seconds in the background. With more the plate only gets its pictures.
constexpr size_t MAX_SOURCE_FACES = 1'500'000;
constexpr size_t MIN_PART_FACES   = 200; // so a small logo next to a big part keeps its shape
constexpr float  STEPS            = 65535.f;

struct Cancelled {};

void add_bytes(std::string& to, const void* from, size_t size) { to.append(static_cast<const char*>(from), size); }

std::string hex(std::uint32_t color)
{
    std::array<char, 8> text{};
    std::snprintf(text.data(), text.size(), "#%06X", unsigned(color & 0xFFFFFF));
    return text.data();
}

} // namespace

bool write_plate_model(const boost::filesystem::path& file, const PlateScene& scene, const std::atomic<bool>& cancelled, size_t max_faces)
{
    size_t all = 0;
    for (const PlatePart& part : scene.parts)
        all += part.shape.indices.size();
    if (all == 0 || all > MAX_SOURCE_FACES)
        return false;

    const float    unit  = std::max({scene.bed.x(), scene.bed.y(), scene.height()}) / STEPS; // in mm, far finer than a layer
    nlohmann::json parts = nlohmann::json::array();
    std::string    bytes;
    for (const PlatePart& part : scene.parts) {
        indexed_triangle_set shape = part.shape;
        if (all > max_faces) {
            const size_t share = std::max(MIN_PART_FACES, size_t(double(shape.indices.size()) * max_faces / all));
            if (share < shape.indices.size())
                try {
                    its_quadric_edge_collapse(shape, std::uint32_t(share), nullptr, [&cancelled] {
                        if (cancelled.load())
                            throw Cancelled();
                    });
                } catch (const Cancelled&) {
                    return false;
                }
        }
        if (cancelled.load())
            return false;
        for (const Vec3f& vertex : shape.vertices)
            for (int axis = 0; axis < 3; ++axis) {
                const auto step = std::uint16_t(std::clamp(vertex[axis] / unit + 0.5f, 0.f, STEPS));
                add_bytes(bytes, &step, sizeof(step));
            }
        bytes.resize((bytes.size() + 3) / 4 * 4); // the page reads the faces as 32 bit numbers, which have to start at a multiple of 4
        for (const stl_triangle_vertex_indices& face : shape.indices)
            for (int corner = 0; corner < 3; ++corner) {
                const auto index = std::uint32_t(face[corner]);
                add_bytes(bytes, &index, sizeof(index));
            }
        parts.push_back({{"color", hex(part.color)}, {"points", shape.vertices.size()}, {"faces", shape.indices.size()}});
    }

    namespace base64 = boost::beast::detail::base64;
    std::string text(base64::encoded_size(bytes.size()), '\0');
    text.resize(base64::encode(text.data(), bytes.data(), bytes.size()));

    const nlohmann::json about{{"bed", {scene.bed.x(), scene.bed.y()}}, {"height", scene.height()}, {"unit", unit}, {"parts", std::move(parts)}};
    boost::filesystem::ofstream out(file, std::ios::binary);
    out << "Home.shapeArrived(" << about.dump() << ",\"" << text << "\");\n";
    out.close();
    return out.good();
}

}} // namespace Slic3r::GUI
