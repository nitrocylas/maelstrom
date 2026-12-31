#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <wx/colour.h>

#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/Theme.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/Widgets/TabCtrl.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <string>

using namespace Slic3r;


namespace {

// Colors closer than this are easy to mix up in a small label.
constexpr double MIN_DISTANCE_FROM_ACCENT = 25.;

// Puts the global dark mode flag back however the test ends.
struct DarkModeScope
{
    explicit DarkModeScope(bool dark) { StateColor::SetDarkMode(dark); }
    ~DarkModeScope() { StateColor::SetDarkMode(false); }
};

} // namespace

TEST_CASE("OrcaSlicer's teal family comes out as each theme's accent", "[Theme]")
{
    const Theme::Palette& palette = GENERATE(from_range(Theme::all()));
    INFO(palette.id);
    CHECK(Theme::from_token(0x009688, palette) == palette.accent);
    CHECK(Theme::from_token(0x26A69A, palette) == palette.accent_hover);

    CHECK(Theme::from_token(0x33ABA1, palette) == palette.accent_hover);
    CHECK(Theme::from_token(0x4DB6AC, palette) == palette.accent_hover);

    for (const Theme::Rgb token : { 0x009688u, 0x009789u, 0x26A69Au, 0x33ABA1u, 0x4DB6ACu, 0x00897Bu, 0x52C7B8u,
                                    0x22BFB0u, 0x00FFD4u, 0x00675Bu, 0x008172u, 0xE5F0EEu, 0xBFE1DEu, 0x283232u, 0x223C3Cu }) {
        INFO(Theme::to_hex(token));
        const Theme::Rgb once = Theme::from_token(token, palette);
        CHECK(once != token);
        CHECK(Theme::from_token(once, palette) == once);
    }
}

TEST_CASE("Colors outside the accent family pass through the theme unchanged", "[Theme]")
{
    const Theme::Rgb color = GENERATE(0x000000u, 0xFFFFFFu, 0xFF6F00u, 0xD01B1Bu, 0x262E30u);
    CHECK(Theme::from_token(color) == color);
}

TEST_CASE("An unknown theme falls back to Cherry", "[Theme]")
{
    CHECK(std::string(Theme::by_id("").id) == "cherry");
    CHECK(std::string(Theme::by_id("no such theme").id) == "cherry");
    CHECK(std::string(Theme::by_id("kelp").id) == "kelp");
}

TEST_CASE("Storm's surfaces land on the same surface of another theme", "[Theme]")
{
    const Theme::Palette& storm   = Theme::by_id("storm");
    const Theme::Palette& palette = GENERATE(from_range(Theme::all()));
    INFO(palette.id);
    CHECK(Theme::neutral(storm.page, palette) == palette.page);
    CHECK(Theme::neutral(storm.raised, palette) == palette.raised);
    CHECK(Theme::neutral(storm.sunken, palette) == palette.sunken);
    CHECK(Theme::neutral(storm.line, palette) == palette.line);
    CHECK(Theme::neutral(storm.text, palette) == palette.text);
    CHECK(Theme::neutral(storm.quiet, palette) == palette.quiet);
    CHECK(Theme::neutral(Theme::BLACK, palette) == Theme::BLACK);
    CHECK(Theme::neutral(Theme::WHITE, palette) == Theme::WHITE);
}

TEST_CASE("The grays of the dark button pictures follow the theme", "[Theme]")
{
    const Theme::Palette& palette = GENERATE(from_range(Theme::all()));
    INFO(palette.id);
    // Darkest first. The disc under a notification symbol has to stay lighter than the symbol.
    const Theme::Rgb grays[] = { 0x323A3E, 0x393C42, 0x3E3E45, 0x414147, 0x54545A };
    unsigned previous_green = 0;
    for (const Theme::Rgb gray : grays) {
        INFO(Theme::to_hex(gray));
        const Theme::Rgb themed = Theme::dark_icon_gray(gray, palette);
        CHECK(themed == Theme::neutral(gray, palette));
        CHECK(themed != gray);
        const unsigned green = (themed >> 8) & 0xFF;
        CHECK(green > previous_green);
        previous_green = green;
    }
    // The line color of the same pictures
    CHECK(Theme::dark_icon_gray(0xB6B6B6, palette) == 0xB6B6B6);
}

// WCAG: 4.5 to 1 for text
TEST_CASE("Text can be read in every theme", "[Theme]")
{
    auto luminance = [](Theme::Rgb rgb) {
        auto linear = [](double c) { c /= 255.; return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
        return 0.2126 * linear((rgb >> 16) & 0xFF) + 0.7152 * linear((rgb >> 8) & 0xFF) + 0.0722 * linear(rgb & 0xFF);
    };
    auto contrast = [&luminance](Theme::Rgb a, Theme::Rgb b) {
        const auto [low, high] = std::minmax({ luminance(a), luminance(b) });
        return (high + 0.05) / (low + 0.05);
    };
    const Theme::Palette& palette = GENERATE(from_range(Theme::all()));
    INFO(palette.id);
    CHECK(contrast(Theme::WHITE, palette.accent) >= 4.5);
    CHECK(contrast(Theme::WHITE, Theme::accent_dark(palette)) >= 4.5);
    CHECK(contrast(palette.text, palette.raised) >= 4.5);
    CHECK(contrast(palette.quiet, palette.raised) >= 4.5);
}

TEST_CASE("A tint of nothing is the background and a full tint is the color", "[Theme]")
{
    CHECK(Theme::blend(0xD6336C, 0x16242B, 0) == 0x16242B);
    CHECK(Theme::blend(0xD6336C, 0x16242B, 100) == 0xD6336C);
}

TEST_CASE("Packed colors have red in the lowest byte", "[Theme]")
{
    CHECK(Theme::to_abgr(0x112233) == 0xFF332211);
    CHECK(Theme::to_abgr(0x112233, 0) == 0x00332211);
    CHECK(Theme::to_hex(0x0A0B0C) == "#0A0B0C");
}

TEST_CASE("Every dark color belongs to one light color", "[Theme]")
{
    std::set<wxUint32> seen;
    for (const auto& [light, dark] : StateColor::GetDarkMap()) {
        INFO("dark color " << dark.GetAsString(wxC2S_HTML_SYNTAX).ToStdString());
        CHECK(seen.insert(dark.GetRGBA()).second);
    }
}

TEST_CASE("Switching to the dark theme and back restores every light color", "[Theme]")
{
    for (const auto& [light, dark] : StateColor::GetDarkMap()) {
        INFO("light color " << light.GetAsString(wxC2S_HTML_SYNTAX).ToStdString());
        DarkModeScope dark_mode(true);
        const wxColour shown = StateColor::darkModeColorFor(light);
        CHECK(shown == dark);
        // The theme is applied to the same widget more than once.
        CHECK(StateColor::darkModeColorFor(shown) == dark);
        CHECK(StateColor::lightModeColorFor(shown) == light);
    }
}

TEST_CASE("A widget asking for OrcaSlicer teal gets the accent of the current theme", "[Theme]")
{
    StateColor color(wxColour("#009688"));
    {
        DarkModeScope light_mode(false);
        CHECK(color.defaultColor() == Theme::to_wx(Theme::active().accent));
        CHECK(StateColor::darkModeColorFor(wxColour("#009688")) == Theme::to_wx(Theme::active().accent));
    }
    {
        DarkModeScope dark_mode(true);
        CHECK(color.defaultColor() == Theme::to_wx(Theme::accent_dark(Theme::active())));
        CHECK(StateColor::darkModeColorFor(wxColour("#009688")) == Theme::to_wx(Theme::accent_dark(Theme::active())));
    }
}

TEST_CASE("Only the tabs that are not selected react to the mouse", "[Theme]")
{
    const DarkModeScope light_mode(false);
    const wxColour      selected("#363636");
    StateColor          caption = TabCtrl::ItemTextColour(selected);
    const wxColour      idle    = caption.colorForStates(StateColor::Enabled);
    CHECK(caption.colorForStates(StateColor::Enabled | StateColor::Hovered) != idle);
    // A clicked tab keeps the focus after another one is selected.
    CHECK(caption.colorForStates(StateColor::Enabled | StateColor::Focused) == idle);
    CHECK(caption.colorForStates(StateColor::Enabled | StateColor::Checked) == selected);
    CHECK(caption.colorForStates(StateColor::Enabled | StateColor::Checked | StateColor::Hovered) == selected);

    const DarkModeScope dark_mode(true);
    CHECK(caption.colorForStates(StateColor::Enabled) != idle);
}

TEST_CASE("Warnings and errors cannot be mistaken for the accent", "[Theme]")
{
    const bool          dark = GENERATE(false, true);
    const char* const   name = GENERATE("#FF6F00", "#D01B1B");
    const DarkModeScope mode(dark);
    INFO(name << (dark ? " on dark" : " on light"));
    const wxColour signal = StateColor::darkModeColorFor(wxColour(name));
    const wxColour accent = StateColor::darkModeColorFor(Theme::to_wx(Theme::active().accent));
    CHECK(StateColor::GetColorDifference(signal, accent) > MIN_DISTANCE_FROM_ACCENT);
}

TEST_CASE("G-code keeps naming OrcaSlicer as its producer under the new app name", "[Theme]")
{
    CHECK(std::string(SLIC3R_APP_KEY) != "OrcaSlicer");
    CHECK(header_slic3r_generated() == std::string("OrcaSlicer ") + SoftFever_VERSION);
}
