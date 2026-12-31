#ifndef slic3r_GUI_PlatePicture_hpp_
#define slic3r_GUI_PlatePicture_hpp_

#include "libslic3r/Point.hpp"

#include <admesh/stl.h>

#include <array>
#include <cstdint>
#include <vector>

// Draws what is on a plate as it looks part way through the print. In software, because it runs on a
// background thread while the 3D view keeps the graphics card to itself. No window and no app in here.
namespace Slic3r { namespace GUI {

struct PlatePart
{
    indexed_triangle_set shape; // in mm from the bed's front left corner
    std::uint32_t        color = 0x808080; // 0xRRGGBB
    int                  filament = 0;     // of the project, counted from 0
};

struct PlateScene
{
    Vec2f                  bed = Vec2f(256.f, 256.f);
    std::vector<PlatePart> parts;

    float  height() const; // of the tallest part
    size_t color_count() const;
};

// The same parts on a bed that is only as big as they are, so one cover fills the picture.
PlateScene close_up(PlateScene scene);

struct PlateImage
{
    int                       width  = 0;
    int                       height = 0;
    std::vector<std::uint8_t> rgba; // the bed is left out, the page draws that in the colours of the theme
};

// Looks down on the bed from the front left. Moves back as far as it takes for the bed and everything on it to fit.
class PlateCamera
{
public:
    PlateCamera(const Vec2f& bed, float height);

    // x and y from 0 to 1 across the picture, y down. z gets bigger towards the camera.
    Vec3f project(const Vec3f& point) const;
    bool  sees_front(const Vec3f& point, const Vec3f& normal) const { return normal.dot(m_eye - point) > 0.f; }

private:
    Vec3f look(const Vec3f& point) const;

    Vec3f m_eye, m_right, m_up, m_forward;
    Vec2f m_middle = Vec2f::Zero();
    float m_scale  = 1.f;
};

constexpr int PLATE_PICTURE_WIDTH  = 640;
constexpr int PLATE_PICTURE_HEIGHT = 480;

// Everything below `up_to` mm. The cut is filled in, like the top layer of a print that isn't done yet.
PlateImage draw_plate(const PlateScene& scene, float up_to, int width = PLATE_PICTURE_WIDTH, int height = PLATE_PICTURE_HEIGHT);

// Half as wide and half as high.
PlateImage half_size(const PlateImage& image);

// One line of the bed, from x1, y1 to x2, y2 in the same 0 to 1 coordinates as the picture.
struct BedLine
{
    enum class Kind { Fine, Strong, Edge };
    std::array<float, 4> ends{};
    Kind                 kind = Kind::Fine;
};
std::vector<BedLine> bed_lines(const Vec2f& bed, float height);

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_PlatePicture_hpp_
