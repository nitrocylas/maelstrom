// Orca's texts and translations are reused as they are. This checks that the name on screen is ours, while
// the names of Orca's own things stay.

#include <catch2/catch_all.hpp>

#include "slic3r/GUI/I18N.hpp"

using Slic3r::GUI::I18N::branded;

TEST_CASE("The app's own name replaces OrcaSlicer on screen", "[Branding]")
{
    CHECK(branded("Welcome to Orca Slicer") == "Welcome to Maelstrom");
    CHECK(branded("Associate files to OrcaSlicer") == "Associate files to Maelstrom");
    CHECK(branded("Orca will remember your choice, so Orca won't ask again") ==
          "Maelstrom will remember your choice, so Maelstrom won't ask again");
    CHECK(branded("the printer and Orca") == "the printer and Maelstrom");
    CHECK(branded("Layer height") == "Layer height");
    CHECK(branded("") == "");
}

TEST_CASE("Names of Orca's own things stay", "[Branding]")
{
    CHECK(branded("Log in to Orca Cloud") == "Log in to Orca Cloud");
    CHECK(branded("Orca Cube") == "Orca Cube");
    CHECK(branded("Cube Orca") == "Cube Orca");
    CHECK(branded("OrcaCloud") == "OrcaCloud");
}
