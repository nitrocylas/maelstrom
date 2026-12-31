#include "PlatePicture.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace Slic3r { namespace GUI {

namespace {

constexpr float YAW         = 28.f * float(M_PI) / 180.f;
constexpr float PITCH       = 37.f * float(M_PI) / 180.f;
constexpr float DISTANCE    = 3.2f;  // in bed sizes. Closer bends the bed, further away looks flat
constexpr float MARGIN      = 0.03f; // free space around the bed, of the picture's width
constexpr float ASPECT      = float(PLATE_PICTURE_HEIGHT) / float(PLATE_PICTURE_WIDTH);
constexpr int   SMOOTHING   = 2;     // drawn this many times larger, then averaged down
constexpr float GRID_STEP   = 10.f;
constexpr int   STRONG_EACH = 5;

constexpr float        AMBIENT       = 0.50f;
constexpr float        KEY_LIGHT     = 0.50f;
constexpr float        RIM_LIGHT     = 0.12f;
constexpr std::uint8_t SHADOW_ALPHA  = 84;
const Vec3f            KEY_DIRECTION = Vec3f(-0.42f, -0.30f, 0.86f).normalized();
const Vec3f            RIM_DIRECTION = Vec3f(0.80f, 0.10f, 0.30f).normalized();

float brightness(const Vec3f& normal)
{
    return AMBIENT + KEY_LIGHT * std::max(0.f, normal.dot(KEY_DIRECTION)) + RIM_LIGHT * std::max(0.f, normal.dot(RIM_DIRECTION));
}

std::uint32_t shade(std::uint32_t color, float light)
{
    const auto channel = [color, light](int shift) {
        return std::uint32_t(std::clamp(float((color >> shift) & 0xFF) * light, 0.f, 255.f)) << shift;
    };
    return channel(16) | channel(8) | channel(0);
}

struct Canvas
{
    Canvas(int w, int h)
        : width(w), height(h), color(size_t(w) * h, 0), depth(size_t(w) * h, -std::numeric_limits<float>::max()), shadow(size_t(w) * h, 0)
    {}

    // Calls paint(pixel, depth) for every pixel of the triangle. Its points are in pixels.
    template<class Paint> void fill(const Vec3f& a, const Vec3f& b, const Vec3f& c, Paint paint) const
    {
        const float area = (b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x());
        if (std::abs(area) < 1e-6f)
            return;
        const int left   = std::max(0, int(std::floor(std::min({a.x(), b.x(), c.x()}))));
        const int right  = std::min(width - 1, int(std::ceil(std::max({a.x(), b.x(), c.x()}))));
        const int top    = std::max(0, int(std::floor(std::min({a.y(), b.y(), c.y()}))));
        const int bottom = std::min(height - 1, int(std::ceil(std::max({a.y(), b.y(), c.y()}))));
        for (int y = top; y <= bottom; ++y)
            for (int x = left; x <= right; ++x) {
                const float px = float(x) + 0.5f, py = float(y) + 0.5f;
                const float u = ((px - a.x()) * (c.y() - a.y()) - (py - a.y()) * (c.x() - a.x())) / area;
                const float v = ((b.x() - a.x()) * (py - a.y()) - (b.y() - a.y()) * (px - a.x())) / area;
                if (u >= 0.f && v >= 0.f && u + v <= 1.f)
                    paint(size_t(y) * width + x, a.z() + u * (b.z() - a.z()) + v * (c.z() - a.z()));
            }
    }

    int                        width, height;
    std::vector<std::uint32_t> color;
    std::vector<float>         depth;
    std::vector<std::uint8_t>  shadow;
};

// What is left of a triangle below the cut: nothing, a triangle or a quad.
int cut_triangle(const std::array<Vec3f, 3>& corners, float up_to, std::array<Vec3f, 4>& left)
{
    int count = 0;
    for (int i = 0; i < 3; ++i) {
        const Vec3f& from = corners[i];
        const Vec3f& to   = corners[(i + 1) % 3];
        if (from.z() <= up_to)
            left[count++] = from;
        if ((from.z() <= up_to) != (to.z() <= up_to))
            left[count++] = from + (to - from) * ((up_to - from.z()) / (to.z() - from.z()));
    }
    return count;
}

PlateImage average_down(const Canvas& canvas, int width, int height)
{
    PlateImage image{width, height, std::vector<std::uint8_t>(size_t(width) * height * 4, 0)};
    constexpr unsigned SAMPLES = SMOOTHING * SMOOTHING;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            unsigned red = 0, green = 0, blue = 0, solid = 0, shadow = 0;
            for (unsigned s = 0; s < SAMPLES; ++s) {
                const size_t at = size_t(y * SMOOTHING + s / SMOOTHING) * canvas.width + x * SMOOTHING + s % SMOOTHING;
                if (canvas.depth[at] > -std::numeric_limits<float>::max()) {
                    red += (canvas.color[at] >> 16) & 0xFF;
                    green += (canvas.color[at] >> 8) & 0xFF;
                    blue += canvas.color[at] & 0xFF;
                    ++solid;
                } else
                    shadow += canvas.shadow[at];
            }
            const unsigned alpha = solid * 255 + shadow; // of all samples together
            if (alpha == 0)
                continue;
            std::uint8_t* pixel = &image.rgba[(size_t(y) * width + x) * 4];
            // The shadow is black, so it darkens the edge by just not adding anything.
            pixel[0] = std::uint8_t(red * 255 / alpha);
            pixel[1] = std::uint8_t(green * 255 / alpha);
            pixel[2] = std::uint8_t(blue * 255 / alpha);
            pixel[3] = std::uint8_t(alpha / SAMPLES);
        }
    return image;
}

} // namespace

float PlateScene::height() const
{
    float top = 0.f;
    for (const PlatePart& part : parts)
        for (const Vec3f& vertex : part.shape.vertices)
            top = std::max(top, vertex.z());
    return top;
}

size_t PlateScene::color_count() const
{
    std::set<std::uint32_t> colors;
    for (const PlatePart& part : parts)
        colors.insert(part.color);
    return colors.size();
}

PlateScene close_up(PlateScene scene)
{
    Vec2f low = Vec2f::Constant(std::numeric_limits<float>::max()), high = -low;
    for (const PlatePart& part : scene.parts)
        for (const stl_vertex& point : part.shape.vertices) {
            low  = low.cwiseMin(point.head<2>());
            high = high.cwiseMax(point.head<2>());
        }
    if (low.x() > high.x())
        return scene; // nothing on it
    for (PlatePart& part : scene.parts)
        for (stl_vertex& point : part.shape.vertices)
            point.head<2>() -= low;
    scene.bed = (high - low).cwiseMax(1.f); // a bed without a width can't be looked at
    return scene;
}

PlateCamera::PlateCamera(const Vec2f& bed, float height)
{
    const Vec3f middle(bed.x() / 2.f, bed.y() / 2.f, 0.f);
    const float size = std::max({bed.x(), bed.y(), height});
    m_eye     = middle + DISTANCE * size * Vec3f(std::sin(YAW) * std::cos(PITCH), -std::cos(YAW) * std::cos(PITCH), std::sin(PITCH));
    m_forward = (middle - m_eye).normalized();
    m_right   = m_forward.cross(Vec3f::UnitZ()).normalized();
    m_up      = m_right.cross(m_forward);

    Vec2f low = Vec2f::Constant(std::numeric_limits<float>::max()), high = -low;
    for (int corner = 0; corner < 8; ++corner) {
        const Vec3f at = look(Vec3f(corner & 1 ? bed.x() : 0.f, corner & 2 ? bed.y() : 0.f, corner & 4 ? height : 0.f));
        low            = low.cwiseMin(at.head<2>());
        high           = high.cwiseMax(at.head<2>());
    }
    m_middle         = (low + high) / 2.f;
    const Vec2f span = (high - low).cwiseMax(1e-6f);
    m_scale          = std::min((1.f - 2.f * MARGIN) / span.x(), (ASPECT - 2.f * MARGIN) / span.y());
}

Vec3f PlateCamera::look(const Vec3f& point) const
{
    const Vec3f from_eye = point - m_eye;
    const float away     = from_eye.dot(m_forward);
    return {from_eye.dot(m_right) / away, from_eye.dot(m_up) / away, 1.f / away};
}

Vec3f PlateCamera::project(const Vec3f& point) const
{
    const Vec3f at = look(point);
    return {0.5f + (at.x() - m_middle.x()) * m_scale, 0.5f - (at.y() - m_middle.y()) * m_scale / ASPECT, at.z()};
}

PlateImage draw_plate(const PlateScene& scene, float up_to, int width, int height)
{
    const PlateCamera camera(scene.bed, scene.height());
    Canvas            canvas(width * SMOOTHING, height * SMOOTHING);
    const auto        to_pixels = [&](const Vec3f& point) {
        const Vec3f at = camera.project(point);
        return Vec3f(at.x() * canvas.width, at.y() * canvas.height, at.z());
    };
    const auto on_bed = [&](const Vec3f& point) { // where its shadow falls
        const Vec3f at = point - KEY_DIRECTION * (point.z() / KEY_DIRECTION.z());
        return to_pixels(Vec3f(std::clamp(at.x(), 0.f, scene.bed.x()), std::clamp(at.y(), 0.f, scene.bed.y()), 0.f));
    };
    const float top_light = brightness(Vec3f::UnitZ());

    for (const PlatePart& part : scene.parts)
        for (const stl_triangle_vertex_indices& triangle : part.shape.indices) {
            const std::array<Vec3f, 3> corners{part.shape.vertices[triangle[0]], part.shape.vertices[triangle[1]], part.shape.vertices[triangle[2]]};
            const Vec3f                cross = (corners[1] - corners[0]).cross(corners[2] - corners[0]);
            const float                length = cross.norm();
            if (length <= 0.f)
                continue;
            std::array<Vec3f, 4> left;
            const int            count = cut_triangle(corners, up_to, left);
            if (count < 3)
                continue;

            const Vec3f normal = cross / length;
            // We only see a side from behind when we look into the cut, so it gets the light of a flat top.
            const float         light = camera.sees_front(corners[0], normal) ? brightness(normal) : top_light;
            const std::uint32_t color = shade(part.color, light);
            for (int i = 2; i < count; ++i) {
                canvas.fill(to_pixels(left[0]), to_pixels(left[i - 1]), to_pixels(left[i]), [&](size_t pixel, float depth) {
                    if (depth > canvas.depth[pixel]) {
                        canvas.depth[pixel] = depth;
                        canvas.color[pixel] = color;
                    }
                });
                // Light that goes in anywhere comes out of a side that faces away from it, also when the top is cut off.
                if (normal.dot(KEY_DIRECTION) < 0.f)
                    canvas.fill(on_bed(left[0]), on_bed(left[i - 1]), on_bed(left[i]), [&](size_t pixel, float) { canvas.shadow[pixel] = SHADOW_ALPHA; });
            }
        }
    return average_down(canvas, width, height);
}

PlateImage half_size(const PlateImage& image)
{
    PlateImage half{image.width / 2, image.height / 2, {}};
    half.rgba.resize(size_t(half.width) * half.height * 4, 0);
    for (int y = 0; y < half.height; ++y)
        for (int x = 0; x < half.width; ++x) {
            unsigned color[3] = {0, 0, 0}, alpha = 0;
            for (int s = 0; s < 4; ++s) {
                const std::uint8_t* from = &image.rgba[(size_t(y * 2 + s / 2) * image.width + x * 2 + s % 2) * 4];
                // What is see-through has no say in the colour.
                for (int channel = 0; channel < 3; ++channel)
                    color[channel] += unsigned(from[channel]) * from[3];
                alpha += from[3];
            }
            if (alpha == 0)
                continue;
            std::uint8_t* pixel = &half.rgba[(size_t(y) * half.width + x) * 4];
            for (int channel = 0; channel < 3; ++channel)
                pixel[channel] = std::uint8_t(color[channel] / alpha);
            pixel[3] = std::uint8_t(alpha / 4);
        }
    return half;
}

std::vector<BedLine> bed_lines(const Vec2f& bed, float height)
{
    const PlateCamera    camera(bed, height);
    std::vector<BedLine> lines;
    const auto           add = [&](float x1, float y1, float x2, float y2, BedLine::Kind kind) {
        const Vec3f from = camera.project(Vec3f(x1, y1, 0.f)), to = camera.project(Vec3f(x2, y2, 0.f));
        lines.push_back({{from.x(), from.y(), to.x(), to.y()}, kind});
    };
    const auto kind = [](int line) { return line % STRONG_EACH == 0 ? BedLine::Kind::Strong : BedLine::Kind::Fine; };
    for (int i = 1; float(i) * GRID_STEP < bed.x(); ++i)
        add(float(i) * GRID_STEP, 0.f, float(i) * GRID_STEP, bed.y(), kind(i));
    for (int i = 1; float(i) * GRID_STEP < bed.y(); ++i)
        add(0.f, float(i) * GRID_STEP, bed.x(), float(i) * GRID_STEP, kind(i));
    // In order around the bed, the page fills the shape they make.
    add(0.f, 0.f, bed.x(), 0.f, BedLine::Kind::Edge);
    add(bed.x(), 0.f, bed.x(), bed.y(), BedLine::Kind::Edge);
    add(bed.x(), bed.y(), 0.f, bed.y(), BedLine::Kind::Edge);
    add(0.f, bed.y(), 0.f, 0.f, BedLine::Kind::Edge);
    return lines;
}

}} // namespace Slic3r::GUI
