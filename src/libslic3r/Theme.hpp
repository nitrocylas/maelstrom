#ifndef slic3r_Theme_hpp_
#define slic3r_Theme_hpp_

#include <cstdint>
#include <string>
#include <vector>

// Maelstrom's color themes. See docs/HLSD/themes.md.
//
// Code written for OrcaSlicer still says #009688 and its relatives. Those values are kept as names for
// "the accent" and go through from_token() on the way to the screen, so merges from upstream pick up the
// right color by themselves. Dark grays are written as the Storm theme has them and go through neutral().
//
// The theme is read from disk the first time anybody asks and then stays until the app is restarted. A lot
// of widget colors are static constants that are set before main(), so a change halfway would reach only
// some of them.
namespace Slic3r::Theme {

using Rgb = std::uint32_t; // 0xRRGGBB

struct Palette
{
    const char* id;
    const char* name;
    // Dark mode surfaces and text
    Rgb page, raised, sunken, line, text, quiet;
    Rgb accent, accent_hover;
};

const std::vector<Palette>& all();
// An unknown id gives the default theme.
const Palette& by_id(const std::string& id);
const Palette& active();

// The choice for the next start. False when the file can't be written.
bool save_choice(const std::string& id);
std::string saved_choice();

// `percent` of `color` over `background`.
constexpr Rgb blend(Rgb color, Rgb background, unsigned percent)
{
    Rgb out = 0;
    for (int shift = 16; shift >= 0; shift -= 8) {
        const Rgb over  = (color >> shift) & 0xFF;
        const Rgb under = (background >> shift) & 0xFF;
        out |= ((over * percent + under * (100 - percent) + 50) / 100) << shift;
    }
    return out;
}

inline constexpr Rgb WHITE = 0xFFFFFF;
inline constexpr Rgb BLACK = 0x000000;

constexpr Rgb accent(const Palette& p)            { return p.accent; }
constexpr Rgb accent_hover(const Palette& p)      { return p.accent_hover; }
constexpr Rgb accent_pressed(const Palette& p)    { return blend(p.accent, BLACK, 86); }
constexpr Rgb accent_bright(const Palette& p)     { return blend(p.accent, WHITE, 55); } // marks that sit on the accent itself
constexpr Rgb accent_dark(const Palette& p)       { return blend(p.accent, BLACK, 95); } // the accent in dark mode
constexpr Rgb accent_hover_dark(const Palette& p) { return blend(p.accent_hover, BLACK, 95); }
// Focused fields get the 10% tint, checked list rows the 25% one.
constexpr Rgb tint_10(const Palette& p)      { return blend(p.accent, WHITE, 10); }
constexpr Rgb tint_25(const Palette& p)      { return blend(p.accent, WHITE, 25); }
constexpr Rgb tint_10_dark(const Palette& p) { return blend(p.accent, p.page, 10); }
constexpr Rgb tint_25_dark(const Palette& p) { return blend(p.accent, p.page, 25); }

// OrcaSlicer's teal family to this theme's accent. Any other color comes back unchanged, and no result is
// itself a token, so translating twice is harmless.
Rgb from_token(Rgb rgb, const Palette& palette);
Rgb from_token(Rgb rgb);

// A dark mode gray or text color of the Storm theme to the one that sits at the same depth in this theme.
Rgb neutral(Rgb storm, const Palette& palette);
Rgb neutral(Rgb storm);

// The cold grays OrcaSlicer painted into its *_dark.svg buttons, to this theme's gray of the same depth. Any
// other color comes back unchanged. Only for those files: a few light icons use the same grays for their lines.
Rgb dark_icon_gray(Rgb rgb, const Palette& palette);
Rgb dark_icon_gray(Rgb rgb);

std::string to_hex(Rgb rgb); // "#RRGGBB"

// 0xAABBGGRR, the byte order of ImU32. With alpha 0 it is also a Windows COLORREF.
constexpr std::uint32_t to_abgr(Rgb rgb, unsigned alpha = 255)
{
    return alpha << 24 | (rgb & 0xFF) << 16 | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF);
}

} // namespace Slic3r::Theme

#endif // slic3r_Theme_hpp_
