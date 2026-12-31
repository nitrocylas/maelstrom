#include "StateColor.hpp"
#include "../Theme.hpp"
#include <algorithm>
#include <cmath>
#include <set>
#include <wx/colour.h>
#include <map>
#include <tuple>
#include <wx/string.h>

static bool gDarkMode = false;

static bool operator<(wxColour const &l, wxColour const &r) { return l.GetRGBA() < r.GetRGBA(); }

namespace Theme = Slic3r::Theme;

static Theme::Rgb to_rgb(wxColour const &color)
{
    return Theme::Rgb(color.Red()) << 16 | Theme::Rgb(color.Green()) << 8 | Theme::Rgb(color.Blue());
}

// Turns OrcaSlicer's teal family into our accent. Touches no globals of this file, because StateColors
// in other files are built during static initialization.
static wxColour themed(wxColour const &color)
{
    if (!color.IsOk())
        return color;
    const Theme::Rgb rgb = to_rgb(color);
    const Theme::Rgb out = Theme::from_token(rgb);
    return out == rgb ? color : wxColour((out >> 16) & 0xFF, (out >> 8) & 0xFF, out & 0xFF, color.Alpha());
}

struct DarkPair
{
    Theme::Rgb light, dark;
};

// The dark palette. Keys are OrcaSlicer's light colors.
// These mean something and look the same in every theme.
static constexpr DarkPair SIGNAL_COLORS[]{
    {0x1F8EEA, 0x2778D2}, // rgb(31, 142, 234)   ???
    {0xFF6F00, 0xD15B00}, // rgb(255, 111, 0)    Secondary color
    {0xD01B1B, 0xE5452E}, // rgb(208, 27, 27)    Error color. Leans to orange in dark mode, a plain red reads as the accent there.
                          // It also stands in for OrcaSlicer's lighter #E14747, which sits too close to cherry
    {0xABABAB, 0xABABAB},
};

// Surfaces and text, as the Storm theme has them.
static constexpr DarkPair NEUTRAL_COLORS[]{
    {0x262E30, 0xE8F1F0}, // rgb(38, 46, 48)     Button text color | Input Text Color
    {0xDFDFDF, 0x263A43}, // rgb(223, 223, 223)  Button Background color
    {0xD4D4D4, 0x304751}, // rgb(212, 212, 212)  Button Background color on Hover
    {0x6B6A6A, 0x8FA6AD}, // rgb(107, 107, 106)  Button Dimmed text
    {0x6B6B6A, 0x9DB3BA}, // rgb(107, 107, 106)  Input box side text
    {0x2C2C2E, 0x9CB2B9}, // rgb(44, 44, 46)     ???
    {0x6B6B6B, 0x7D949C}, // rgb(107, 107, 107)  Disabled Text
    {0xACACAC, 0x5A7078}, // rgb(172, 172, 172)  Disabled Text on boxes | Dimmed Elements
    {0xEEEEEE, 0x2E434C}, // rgb(238, 238, 238)  Separator Line | Title Line Color
    {0xE8E8E8, 0x273B44}, // rgb(232, 232, 232)  ???
    {0x323A3D, 0xDCE7E6}, // rgb(50, 58, 61)     Softer text color
    {0xFFFFFF, 0x16242B}, // rgb(255, 255, 255)  Window background
    {0xF8F8F8, 0x1B2C34}, // rgb(248, 248, 248)  Sidebar > Titlebar > Gradient Top | BBL monitor page titlebar bg
    {0xF1F1F1, 0x1A2B33}, // rgb(241, 241, 241)  Sidebar > Titlebar > Gradient Bottom
    {0x3B4446, 0x101B21}, // rgb(59, 68, 78)     Top Bar / Main tab bar bg color
    {0xCECECE, 0x3F5761}, // rgb(206, 206, 206)  Sidebar wxPanel bg | 
    {0xDBFDD5, 0x263B44}, // rgb(219, 253, 213)  Not Used anymore // Was used for BBS combo boxes etc
    {0x000000, 0xE9F2F1}, // rgb(0, 0, 0)        Mostly Text color wxBlack
    {0xF4F4F4, 0x1C2D35}, // rgb(244, 244, 244)  ???
    {0xDBDBDB, 0x3A515B}, // rgb(219, 219, 219)  Input/Combo Box Border Color
    {0xEDFAF2, 0x20302F}, // rgb(237, 250, 242)  Not Used anymore // Was used for BBS Combo / Dropdown focused background color
    {0x323A3C, 0xDDE8E7}, // rgb(50, 58, 60)     Text color used on search list | 
    {0x303A3C, 0xDEE9E8}, // rgb(48, 58, 60)     Object Table > Column header text color | StaticBox Border Color
    {0xFEFFFF, 0x121F26}, // rgb(254, 255, 255)  Side Tabbar bg | 
    {0xA6A9AA, 0x17252C}, // rgb(166, 169, 170)  Seperator color
    {0x363636, 0xB9C9CD}, // rgb(54, 54, 54)     Sidebar > Parameter Label/Title color | Sidebar tab text | Create Filament window text
    {0xF0F0F1, 0x1D2E36}, // rgb(240, 240, 241)  Disabled element background // ORCA Used better background color for dark mode
    {0x9E9E9E, 0x4F666F}, // rgb(158, 158, 158)  ???
    {0xD7E8DE, 0x1E2B2E}, // rgb(215, 232, 222)  Not Used anymore // Leftover from BBS
    {0x2B3436, 0x7F969E}, // rgb(43, 52, 54)     Not Used anymore // Leftover from BBS. Was used as main fill color of icons
    {0xD9D9D9, 0x0E181D}, // rgb(217, 217, 217)  Sidebar > Toggle button track color
    {0xFFFEFE, 0xD5E0DF}, // rgb(255, 254, 254)  Sidebar > Toggle button thumb color
    {0xEBF9F0, 0x293F34},
    //{0xF0F0F0, 0x4C4C54},
};

static std::map<wxColour, wxColour> make_dark_colors()
{
    std::map<wxColour, wxColour> colors;
    std::set<Theme::Rgb>         taken;
    for (auto [light, dark] : SIGNAL_COLORS)
        taken.insert({light, dark});
    for (auto [light, dark] : NEUTRAL_COLORS)
        taken.insert(light);

    // lightModeColorFor() reads the map backwards, so no two entries may share a dark value and none may be
    // another entry's light one. Where two would land on the same color, one step of blue keeps them apart.
    auto add = [&colors, &taken](Theme::Rgb light, Theme::Rgb dark) {
        while (taken.count(dark) != 0 || Theme::from_token(dark) != dark)
            dark = (dark & 0xFF) < 0xFF ? dark + 1 : dark - 0x100;
        taken.insert(dark);
        colors[Theme::to_wx(light)] = Theme::to_wx(dark);
    };

    for (auto [light, dark] : SIGNAL_COLORS)
        colors[Theme::to_wx(light)] = Theme::to_wx(dark);
    const Theme::Palette &theme = Theme::active();
    taken.insert({Theme::accent(theme), Theme::accent_hover(theme), Theme::tint_10(theme), Theme::tint_25(theme)});
    add(Theme::accent(theme), Theme::accent_dark(theme));
    add(Theme::accent_hover(theme), Theme::accent_hover_dark(theme));
    add(Theme::tint_25(theme), Theme::tint_25_dark(theme)); // Dropdown checked item background color
    add(Theme::tint_10(theme), Theme::tint_10_dark(theme)); // Combo / Dropdown focused background color
    for (auto [light, dark] : NEUTRAL_COLORS)
        add(light, Theme::neutral(dark));
    return colors;
}

static std::map<wxColour, wxColour> gDarkColors = make_dark_colors();

std::tuple<double, double, double> StateColor::GetLAB(const wxColour& color) {
    // Convert color to RGB color space
    double r = color.Red() / 255.0;
    double g = color.Green() / 255.0;
    double b = color.Blue() / 255.0;

    // Convert to XYZ color space
    double x = 0.412453*r + 0.357580*g + 0.180423*b;
    double y = 0.212671*r + 0.715160*g + 0.072169*b;
    double z = 0.019334*r + 0.119193*g + 0.950227*b;

    // Normalize XYZ values
    double x_n = x / 0.950456;
    double y_n = y / 1.0;
    double z_n = z / 1.088754;

    // Convert to LAB color space
    double epsilon = 0.008856;
    double kappa = 903.3;
    double fx = (x_n > epsilon) ? cbrt(x_n) : (kappa*x_n + 16.0) / 116.0;
    double fy = (y_n > epsilon) ? cbrt(y_n) : (kappa*y_n + 16.0) / 116.0;
    double fz = (z_n > epsilon) ? cbrt(z_n) : (kappa*z_n + 16.0) / 116.0;

    double l = 116.0 * fy - 16.0;
    double a = 500.0 * (fx - fy);
    double b_lab = 200.0 * (fy - fz);

    return std::tuple<double, double, double>(l, a, b_lab);
}

double StateColor::LAB_Delta_E(const wxColour& color1, const wxColour& color2) {
    auto [l1, a1, b1] = GetLAB(color1);
    auto [l2, a2, b2] = GetLAB(color2);
    return sqrt((l1 - l2) * (l1 - l2) + (a1 - a2) * (a1 - a2) + (b1 - b2) * (b1 - b2));
}

double StateColor::GetColorDifference(const wxColour& color1, const wxColour& color2) {
    return LAB_Delta_E(color1, color2);
}

double StateColor::GetLightness(const wxColour& color) {
    auto [l, a, b_lab] = GetLAB(color);
    return l;
}

// Function to lighten or darken a wxColour using LAB color space
wxColour StateColor::SetLightness(const wxColour& color, double lightness) {
    auto [l, a, b_lab] = GetLAB(color);

    // Clamp lightness value
    l = std::max(0.0, std::min(100.0, lightness));

    // Convert back to XYZ color space
    double fy_3 = (l + 16.0) / 116.0;
    double fx_3 = a / 500.0 + fy_3;
    double fz_3 = fy_3 - b_lab / 200.0;

    double epsilon = 0.008856;
    double kappa = 903.3;
    double x_3 = (fx_3 > epsilon) ? fx_3 * fx_3 * fx_3 : (116.0 * fx_3 - 16.0) / kappa;
    double y_3 = (l > kappa*epsilon) ? fy_3 * fy_3 * fy_3 : l / kappa;
    double z_3 = (fz_3 > epsilon) ? fz_3 * fz_3 * fz_3 : (116.0 * fz_3 - 16.0) / kappa;

    // Denormalize XYZ values
    double x = x_3 * 0.950456;
    double y = y_3 * 1.0;
    double z = z_3 * 1.088754;

    // Convert XYZ to RGB
    double r_new = 3.240479*x - 1.537150*y - 0.498535*z;
    double g_new = -0.969256*x + 1.875992*y + 0.041556*z;
    double b_new = 0.055648*x - 0.204043*y + 1.057311*z;

    // Clamp RGB values
    r_new = std::max(0.0, std::min(1.0, r_new));
    g_new = std::max(0.0, std::min(1.0, g_new));
    b_new = std::max(0.0, std::min(1.0, b_new));

    // Convert back to wxColour
    int r_int = static_cast<int>(r_new * 255);
    int g_int = static_cast<int>(g_new * 255);
    int b_int = static_cast<int>(b_new * 255);

    return wxColour(r_int, g_int, b_int);
}

wxColour StateColor::LightenDarkenColor(const wxColour& color, int amount) {
    auto [l, a, b_lab] = GetLAB(color);

    // Modify lightness
    l += amount;

    // Clamp lightness value
    l = std::max(0.0, std::min(100.0, l));

    // Convert back to XYZ color space
    double fy_3 = (l + 16.0) / 116.0;
    double fx_3 = a / 500.0 + fy_3;
    double fz_3 = fy_3 - b_lab / 200.0;

    double epsilon = 0.008856;
    double kappa = 903.3;
    double x_3 = (fx_3 > epsilon) ? fx_3 * fx_3 * fx_3 : (116.0 * fx_3 - 16.0) / kappa;
    double y_3 = (l > kappa*epsilon) ? fy_3 * fy_3 * fy_3 : l / kappa;
    double z_3 = (fz_3 > epsilon) ? fz_3 * fz_3 * fz_3 : (116.0 * fz_3 - 16.0) / kappa;

    // Denormalize XYZ values
    double x = x_3 * 0.950456;
    double y = y_3 * 1.0;
    double z = z_3 * 1.088754;

    // Convert XYZ to RGB
    double r_new = 3.240479*x - 1.537150*y - 0.498535*z;
    double g_new = -0.969256*x + 1.875992*y + 0.041556*z;
    double b_new = 0.055648*x - 0.204043*y + 1.057311*z;

    // Clamp RGB values
    r_new = std::max(0.0, std::min(1.0, r_new));
    g_new = std::max(0.0, std::min(1.0, g_new));
    b_new = std::max(0.0, std::min(1.0, b_new));

    // Convert back to wxColour
    int r_int = static_cast<int>(r_new * 255);
    int g_int = static_cast<int>(g_new * 255);
    int b_int = static_cast<int>(b_new * 255);

    return wxColour(r_int, g_int, b_int);
}

std::map<wxColour, wxColour> const & StateColor::GetDarkMap()
{
    return gDarkColors;
}

void StateColor::SetDarkMode(bool dark) { gDarkMode = dark; }

inline wxColour darkModeColorFor2(wxColour const &original)
{
    const wxColour color = themed(original);
    if (!gDarkMode)
        return color;
    auto iter = gDarkColors.find(color);
    if (iter != gDarkColors.end()) return iter->second;
    return color;
}

std::map<wxColour, wxColour> revert(std::map<wxColour, wxColour> const & map)
{
    std::map<wxColour, wxColour> map2;
    for (auto &p : map) map2.emplace(p.second, p.first);
    return map2;
}

wxColour StateColor::lightModeColorFor(wxColour const &original)
{
    const wxColour color = themed(original);
    static std::map<wxColour, wxColour> gLightColors = revert(gDarkColors);
    auto iter = gLightColors.find(color);
    if (iter != gLightColors.end()) return iter->second;
    return color;
}

wxColour StateColor::darkModeColorFor(wxColour const &color) { return darkModeColorFor2(color); }

StateColor::StateColor(wxColour const &color) { append(color, 0); }

StateColor::StateColor(wxString const &color) { append(color, 0); }

StateColor::StateColor(unsigned long color) { append(color, 0); }

void StateColor::append(wxColour const & color, int states)
{
    statesList_.push_back(states);
    colors_.push_back(themed(color));
}

void StateColor::append(wxString const & color, int states)
{
    wxColour c1(color);
    append(c1, states);
}

void StateColor::append(unsigned long color, int states)
{
    if ((color & 0xff000000) == 0)
        color |= 0xff000000;
    wxColour cl; cl.SetRGBA((color & 0xff00ff00) | ((color & 0xff) << 16) | ((color >> 16) & 0xff));
    append(cl, states);
}

void StateColor::clear()
{
    statesList_.clear();
    colors_.clear();
}

int StateColor::states() const
{
    int states = 0;
    for (auto s : statesList_) states |= s;
    states = (states & 0xffff) | (states >> 16);
    if (takeFocusedAsHovered_ && (states & Hovered))
        states |= Focused;
    return states;
}

wxColour StateColor::defaultColor() {
    return colorForStates(0);
}

wxColour StateColor::colorForStates(int states)
{
    bool focused = takeFocusedAsHovered_ && (states & Focused);
    for (int i = 0; i < statesList_.size(); ++i) {
        int s = statesList_[i];
        int on = s & 0xffff;
        int off = s >> 16;
        if ((on & states) == on && (off & ~states) == off) {
            return darkModeColorFor2(colors_[i]);
        }
        if (focused && (on & Hovered)) {
            on |= Focused;
            on &= ~Hovered;
            if ((on & states) == on && (off & ~states) == off) {
                return darkModeColorFor2(colors_[i]);
            }
        }
    }
    return wxColour(0, 0, 0, 0);
}

wxColour StateColor::colorForStatesNoDark(int states)
{
    bool focused = takeFocusedAsHovered_ && (states & Focused);
    for (int i = 0; i < statesList_.size(); ++i) {
        int s = statesList_[i];
        int on = s & 0xffff;
        int off = s >> 16;
        if ((on & states) == on && (off & ~states) == off) {
            return colors_[i];
        }
        if (focused && (on & Hovered)) {
            on |= Focused;
            on &= ~Hovered;
            if ((on & states) == on && (off & ~states) == off) {
                return colors_[i];
            }
        }
    }
    return wxColour(0, 0, 0, 0);
}

int StateColor::colorIndexForStates(int states)
{
    for (int i = 0; i < statesList_.size(); ++i) {
        int s   = statesList_[i];
        int on  = s & 0xffff;
        int off = s >> 16;
        if ((on & states) == on && (off & ~states) == off) { return i; }
    }
    return -1;
}

bool StateColor::setColorForStates(wxColour const &color, int states)
{
    for (int i = 0; i < statesList_.size(); ++i) {
        if (statesList_[i] == states) {
            colors_[i] = themed(color);
            return true;
        }
    }
    return false;
}

void StateColor::setTakeFocusedAsHovered(bool set) { takeFocusedAsHovered_ = set; }
