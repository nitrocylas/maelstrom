#include "Theme.hpp"

#include "libslic3r_version.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace Slic3r::Theme {

namespace {

// A file of its own instead of a key in the app config, because it is read before the config exists.
constexpr const char* CHOICE_FILE = "theme.txt";

// Straight from the environment: wxWidgets and data_dir() aren't set up yet when the first color is needed.
std::filesystem::path choice_path()
{
#ifdef _WIN32
    const wchar_t* base = _wgetenv(L"APPDATA");
#else
    const char* base = std::getenv("HOME");
#endif
    if (base == nullptr)
        return {};
    std::filesystem::path folder(base);
#ifndef _WIN32
    folder /= ".config";
#endif
    return folder / SLIC3R_APP_KEY / CHOICE_FILE;
}

double channel(Rgb rgb, int shift) { return double((rgb >> shift) & 0xFF); }

double brightness(Rgb rgb) { return 0.299 * channel(rgb, 16) + 0.587 * channel(rgb, 8) + 0.114 * channel(rgb, 0); }

// Darkest to lightest.
std::array<Rgb, 8> depth_scale(const Palette& p) { return { BLACK, p.sunken, p.page, p.raised, p.line, p.quiet, p.text, WHITE }; }

} // namespace

const std::vector<Palette>& all()
{
    static const std::vector<Palette> palettes{
        // id         name        page      raised    sunken    line      text      quiet     accent    hover
        { "cherry",   "Cherry",   0x241D1F, 0x2D2426, 0x1B1517, 0x554246, 0xF3EAEA, 0xB9A3A6, 0xB8505A, 0xC9646D },
        { "storm",    "Storm",    0x16242B, 0x1B2C34, 0x101B21, 0x3A515B, 0xE8F1F0, 0x9DB3BA, 0xD6336C, 0xE4557F },
        { "kelp",     "Kelp",     0x1B2520, 0x223029, 0x141C18, 0x405549, 0xEAF2EC, 0xA0B5A7, 0x47805A, 0x5A956D },
        { "abyss",    "Abyss",    0x1A202C, 0x212A39, 0x131822, 0x3E4B62, 0xE9EEF6, 0xA1AEC4, 0x4A76B8, 0x5F8ACB },
        { "ember",    "Ember",    0x262019, 0x302820, 0x1C1712, 0x594A3B, 0xF4EDE4, 0xBBAA97, 0xB0602E, 0xC4743F },
        { "orchid",   "Orchid",   0x231E29, 0x2D2635, 0x1A161F, 0x514560, 0xF0EBF5, 0xB0A3BF, 0x8E5BA6, 0xA171B9 },
        { "graphite", "Graphite", 0x202124, 0x292B2F, 0x17181A, 0x494C52, 0xEDEEF0, 0xA7ABB2, 0x6C7480, 0x7F8794 },
    };
    return palettes;
}

const Palette& by_id(const std::string& id)
{
    const auto it = std::find_if(all().begin(), all().end(), [&id](const Palette& p) { return id == p.id; });
    return it == all().end() ? all().front() : *it;
}

std::string saved_choice()
{
    std::string id;
    if (const std::filesystem::path path = choice_path(); !path.empty()) {
        std::ifstream file(path);
        file >> id;
    }
    return by_id(id).id;
}

bool save_choice(const std::string& id)
{
    const std::filesystem::path path = choice_path();
    if (path.empty())
        return false;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    std::ofstream file(path, std::ios::trunc);
    file << by_id(id).id;
    file.close();
    return !file.fail();
}

const Palette& active()
{
    static const Palette& palette = by_id(saved_choice());
    return palette;
}

Rgb from_token(Rgb rgb, const Palette& palette)
{
    switch (rgb) {
    case 0x009688:
    case 0x009789: return accent(palette);
    case 0x26A69A:
    case 0x33ABA1:
    case 0x4DB6AC: return accent_hover(palette);
    case 0x00897B: return accent_pressed(palette);
    case 0x52C7B8:
    case 0x22BFB0:
    case 0x00FFD4: return accent_bright(palette);
    case 0x00675B: return accent_dark(palette);
    case 0x008172: return accent_hover_dark(palette);
    case 0xE5F0EE: return tint_10(palette);
    case 0xBFE1DE: return tint_25(palette);
    case 0x283232: return tint_10_dark(palette);
    case 0x223C3C: return tint_25_dark(palette);
    default:       return rgb;
    }
}

Rgb from_token(Rgb rgb) { return from_token(rgb, active()); }

Rgb neutral(Rgb storm, const Palette& palette)
{
    static const std::array<Rgb, 8> from = depth_scale(by_id("storm"));
    const std::array<Rgb, 8>        to   = depth_scale(palette);
    const double                    depth = brightness(storm);

    std::size_t step = 1;
    while (step + 1 < from.size() && depth > brightness(from[step]))
        ++step;
    const double low = brightness(from[step - 1]);
    const double t   = std::clamp((depth - low) / (brightness(from[step]) - low), 0., 1.);

    Rgb out = 0;
    for (int shift = 16; shift >= 0; shift -= 8)
        out |= Rgb(std::lround(channel(to[step - 1], shift) * (1. - t) + channel(to[step], shift) * t)) << shift;
    return out;
}

Rgb neutral(Rgb storm) { return neutral(storm, active()); }

Rgb dark_icon_gray(Rgb rgb, const Palette& palette)
{
    switch (rgb) {
    case 0x393C42: // round buttons over the 3D view
    case 0x414147: // one layer button of the Preview slider
    case 0x3E3E45:
    case 0x323A3E: // notification buttons
    case 0x54545A: // plate buttons
        return neutral(rgb, palette);
    default: return rgb;
    }
}

Rgb dark_icon_gray(Rgb rgb) { return dark_icon_gray(rgb, active()); }

std::string to_hex(Rgb rgb)
{
    char text[8];
    std::snprintf(text, sizeof(text), "#%06X", unsigned(rgb & 0xFFFFFF));
    return text;
}

} // namespace Slic3r::Theme
