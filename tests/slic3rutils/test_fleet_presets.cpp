// Which filament settings a project gets on another printer of the Fleet.
#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/FleetPresets.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

Preset filament(const std::string& name, const std::string& vendor, const std::string& material, const std::vector<std::string>& printers)
{
    Preset preset(Preset::TYPE_FILAMENT, name);
    preset.is_system = true;
    preset.config.set_key_value("filament_vendor", new ConfigOptionStrings({vendor}));
    preset.config.set_key_value("filament_type", new ConfigOptionStrings({material}));
    preset.config.set_key_value("compatible_printers", new ConfigOptionStrings(printers));
    return preset;
}

const std::vector<std::string> K2{"Creality K2 0.4 nozzle"};

} // namespace

TEST_CASE("A library filament gets the tuning of the printer's own generic one", "[Fleet][FleetPresets]")
{
    const Preset silk    = filament("Bambu PLA Silk @System", "Bambu Lab", "PLA", {});
    const Preset library = filament("Generic PLA @System", "Generic", "PLA", {});
    const Preset petg    = filament("Generic PETG @K2-all", "Generic", "PETG", K2);
    const Preset pla     = filament("Generic PLA @K2-all", "Generic", "PLA", K2);
    const Preset hyper_pla = filament("Hyper PLA @K2-all", "Creality", "PLA", K2);

    CHECK(printer_tuning_for(silk, {&silk, &library, &petg, &hyper_pla, &pla}) == &pla);
    CHECK(printer_tuning_for(hyper_pla, {&hyper_pla, &pla}) == nullptr); // made for this printer, so it's tuned
    CHECK(printer_tuning_for(silk, {&silk, &library, &petg}) == nullptr);

    Preset his_own    = silk;
    his_own.is_system = false;
    CHECK(printer_tuning_for(his_own, {&his_own, &pla}) == nullptr);
}

TEST_CASE("Taking a printer's tuning leaves what belongs to the plastic", "[Fleet][FleetPresets]")
{
    DynamicPrintConfig silk, tuned;
    silk.set_deserialize_strict({{"filament_flow_ratio", "0.98,0.98"}, {"pressure_advance", "0.02"}, {"nozzle_temperature", "230"},
                                 {"filament_max_volumetric_speed", "7.5"}});
    tuned.set_deserialize_strict({{"filament_flow_ratio", "0.95"}, {"pressure_advance", "0.04"}, {"nozzle_temperature", "220"},
                                  {"filament_max_volumetric_speed", "14"}});
    take_printer_tuning(silk, tuned);
    CHECK(silk.opt_serialize("filament_flow_ratio") == "0.95,0.95");
    CHECK(silk.opt_serialize("pressure_advance") == "0.04");
    CHECK(silk.opt_serialize("nozzle_temperature") == "230");
    CHECK(silk.opt_serialize("filament_max_volumetric_speed") == "7.5");
}

TEST_CASE("Another printer gets every model choice the way it was sliced", "[Fleet][FleetPresets]")
{
    // The BioShock covers: a project on the Bambu profile, tree supports by Bambu's default, sent to a K2 whose own
    // profile says normal ones. It printed normal supports.
    DynamicPrintConfig project, k2;
    project.set_deserialize_strict({{"enable_support", "1"}, {"support_type", "tree(auto)"}, {"sparse_infill_pattern", "grid"},
                                    {"wall_loops", "3"}, {"outer_wall_speed", "200"}});
    k2.set_deserialize_strict({{"enable_support", "0"}, {"support_type", "normal(auto)"}, {"sparse_infill_pattern", "crosshatch"},
                               {"wall_loops", "2"}, {"outer_wall_speed", "150"}});

    carry_over_model_settings(project, k2);
    CHECK(k2.opt_serialize("enable_support") == "1");
    CHECK(k2.opt_serialize("support_type") == "tree(auto)");
    CHECK(k2.opt_serialize("sparse_infill_pattern") == "grid");
    CHECK(k2.opt_serialize("wall_loops") == "3");
    CHECK(k2.opt_serialize("outer_wall_speed") == "150"); // speeds belong to the machine
}

TEST_CASE("Nothing is sent to a printer Prepare isn't set up for", "[Fleet][FleetPresets]")
{
    CHECK(prepare_mismatch("Creality K2 0.4 nozzle", "K2 1", "Creality K2 0.4 nozzle").empty());

    const std::string why = prepare_mismatch("Bambu Lab P1S 0.4 nozzle", "K2 1", "Creality K2 0.4 nozzle");
    CHECK(why.find("Bambu Lab P1S 0.4 nozzle") != std::string::npos);
    CHECK(why.find("K2 1") != std::string::npos);
    CHECK(why.find("Nothing was sent") != std::string::npos);
}
