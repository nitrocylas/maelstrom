#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "slic3r/GUI/PlateUsage.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;
using Catch::Matchers::WithinAbs;

TEST_CASE("Grams and cost come from volume, density and the price per kilo", "[Project][PlateUsage]")
{
    GCodeProcessorResult result;
    result.filament_densities                          = {1.24f, 1.24f, 1.27f};
    result.filament_costs                              = {20.f, 0.f};
    result.print_statistics.total_volumes_per_extruder = {{0, 80000.}, {1, 10000.}, {2, 1000.}, {7, 500.}};

    const auto usage = plate_usage(result);
    REQUIRE(usage.size() == 3); // nothing is known about the eighth
    CHECK_THAT(usage.at(0).grams, WithinAbs(99.2, 0.01));
    CHECK_THAT(usage.at(0).cost, WithinAbs(1.984, 0.001));
    CHECK(usage.at(1).cost == 0); // he never typed a price
    CHECK_THAT(usage.at(2).grams, WithinAbs(1.27, 0.001));
}

TEST_CASE("A plate that isn't sliced takes nothing", "[Project][PlateUsage]") { CHECK(plate_usage(GCodeProcessorResult()).empty()); }
