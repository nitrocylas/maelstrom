#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "slic3r/GUI/NozzleValues.hpp"
#include "slic3r/GUI/ProjectFilaments.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

// A cover the way the generator writes it: the panel in 1, the gold art in 2 and the red art in 3.
ModelObject* add_cover(Model& model)
{
    ModelObject* object = model.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(1));
    for (int filament = 1; filament <= 3; ++filament)
        object->add_volume(TriangleMesh(its_make_cube(10, 10, 10)))->config.set_key_value("extruder", new ConfigOptionInt(filament));
    return object;
}

} // namespace

TEST_CASE("An empty project needs no filament", "[ProjectFilaments]")
{
    CHECK(highest_filament_used(Model()) == 0);
}

TEST_CASE("The parts of a cover say how many filaments it needs", "[ProjectFilaments]")
{
    Model model;
    ModelObject* cover = add_cover(model);
    CHECK(highest_filament_used(model) == 3);

    cover->config.set_key_value("support_interface_filament", new ConfigOptionInt(4));
    CHECK(highest_filament_used(model) == 4);

    cover->layer_config_ranges[{0., 5.}].set_key_value("extruder", new ConfigOptionInt(6));
    CHECK(highest_filament_used(model) == 6);
}

TEST_CASE("A printer with one filament gets the colours of the project", "[ProjectFilaments]")
{
    const std::vector<std::string> before{"#141416", "#C69A40", "#C8252D", "#FFFFFF"};
    CHECK(colours_after_switch({"#FF0000"}, before, 3) == std::vector<std::string>{"#141416", "#C69A40", "#C8252D"});
}

TEST_CASE("Only the filaments the project doesn't use are the printer's", "[ProjectFilaments]")
{
    const std::vector<std::string> own{"#111111", "#222222", "#333333", "#444444"};
    CHECK(colours_after_switch(own, {"#141416", "#C69A40", "#C8252D", "#FFFFFF"}, 2) == std::vector<std::string>{"#141416", "#C69A40", "#333333", "#444444"});
    CHECK(colours_after_switch(own, {"#141416"}, 3) == std::vector<std::string>{"#141416", "#222222", "#333333", "#444444"});
    CHECK(colours_after_switch(own, {}, 0) == own);
}

TEST_CASE("A slot nobody has a colour for still gets one", "[ProjectFilaments]")
{
    const std::vector<std::string> colours = colours_after_switch({"#111111"}, {"#111111", ""}, 3);
    REQUIRE(colours.size() == 3);
    CHECK_FALSE(colours[1].empty());
    CHECK_FALSE(colours[2].empty());
}

TEST_CASE("A Z hop set on one nozzle can go to all four", "[NozzleValues]")
{
    DynamicPrintConfig config;
    config.set_key_value("z_hop", new ConfigOptionFloats{0.4, 0.9, 0.4, 0.4});
    CHECK(differs_between_nozzles(config, "z_hop"));

    use_for_every_nozzle(config, "z_hop", 1);
    CHECK(config.option<ConfigOptionFloats>("z_hop")->values == std::vector<double>(4, 0.9));
    CHECK_FALSE(differs_between_nozzles(config, "z_hop"));
}

TEST_CASE("A nozzle or setting that isn't there changes nothing", "[NozzleValues]")
{
    DynamicPrintConfig config;
    config.set_key_value("z_hop", new ConfigOptionFloats{0.4, 0.9});
    use_for_every_nozzle(config, "z_hop", 2);
    use_for_every_nozzle(config, "retraction_length", 0);
    CHECK(config.option<ConfigOptionFloats>("z_hop")->values == std::vector<double>{0.4, 0.9});
    CHECK_FALSE(differs_between_nozzles(config, "retraction_length"));
}

TEST_CASE("One nozzle's number can be changed within its limits", "[NozzleValues]")
{
    DynamicPrintConfig config;
    config.set_key_value("z_hop", new ConfigOptionFloats{0.4, 0.4});
    CHECK(set_nozzle_value(config, "z_hop", 1, 0.9));
    CHECK(config.option<ConfigOptionFloats>("z_hop")->values == std::vector<double>{0.4, 0.9});
    CHECK_FALSE(set_nozzle_value(config, "z_hop", 1, 50)); // it ends at 5 mm
    CHECK_FALSE(set_nozzle_value(config, "z_hop", 1, -1));
    CHECK_FALSE(set_nozzle_value(config, "z_hop", 2, 0.4));
    CHECK(config.option<ConfigOptionFloats>("z_hop")->values == std::vector<double>{0.4, 0.9});
}
