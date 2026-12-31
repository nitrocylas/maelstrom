#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include "slic3r/Fleet/CostSheet.hpp"
#include "slic3r/Fleet/FilamentCatalogue.hpp"
#include "slic3r/Fleet/FilamentMatcher.hpp"
#include "slic3r/Fleet/SpoolShelf.hpp"
#include "test_utils.hpp"

namespace fs = boost::filesystem;
using namespace Slic3r::Fleet;
using Catch::Approx;

namespace {

struct ShelfFile
{
    ScopedTemporaryDir dir;
    std::string        path = (dir.path() / "fleet" / "spools.json").string();
};

Spool spool(const std::string& name, const std::string& color, const std::string& spot = {}, const std::string& material = "PLA")
{
    Spool made;
    made.name     = name;
    made.color    = color;
    made.spot     = spot;
    made.material = material;
    return made;
}

std::string id_of(const SpoolShelf& shelf, const std::string& name)
{
    for (const Spool& known : shelf.spools())
        if (known.name == name)
            return known.id;
    return {};
}

} // namespace

TEST_CASE("Shelf spots are a letter and a number", "[Fleet][Spools]")
{
    const ShelfSize size{3, 15};
    CHECK(spot_name(1, 6) == "B7");
    CHECK(is_spot_on("A1", size));
    CHECK(is_spot_on("C15", size));
    for (const char* wrong : {"", "B", "D1", "A16", "A0", "B07", "B7x", "b7", "77", "A-1"})
        CHECK_FALSE(is_spot_on(wrong, size));
}

TEST_CASE("Spools are still there after a restart", "[Fleet][Spools]")
{
    ShelfFile   file;
    std::string error;
    {
        SpoolShelf shelf(file.path);
        REQUIRE(shelf.load(error));
        Spool cherry      = spool("Cherry", "#b8505a", "B7");
        cherry.price      = 18;
        cherry.left_grams = 420.5;
        REQUIRE(shelf.put(cherry, error));
        REQUIRE(shelf.resize({4, 20}, error));
    }
    SpoolShelf shelf(file.path);
    REQUIRE(shelf.load(error));
    REQUIRE(shelf.spools().size() == 1);
    CHECK(shelf.size().rows == 4);
    CHECK(shelf.spools()[0].color == "#B8505A");
    CHECK(shelf.spools()[0].spot == "B7");
    CHECK(shelf.spools()[0].left_grams == Approx(420.5));
    CHECK_FALSE(shelf.spools()[0].opened);
}

TEST_CASE("Two spools can't share a spot", "[Fleet][Spools]")
{
    ShelfFile   file;
    SpoolShelf  shelf(file.path);
    std::string error;
    REQUIRE(shelf.put(spool("Cherry", "#B8505A", "B7"), error));
    CHECK_FALSE(shelf.put(spool("Black", "#101010", "B7"), error));
    CHECK(error == "B7 is already the place of Cherry.");
    CHECK_FALSE(shelf.put(spool("Black", "#101010", "Z9"), error));
    CHECK_FALSE(shelf.put(spool("Black", "no colour"), error));
    CHECK(shelf.spools().size() == 1);
    // The spool itself may be saved again in its own spot.
    CHECK(shelf.put(shelf.spools()[0], error));
    CHECK_FALSE(shelf.resize({1, 15}, error)); // row B would be gone
    CHECK(shelf.size().rows == 3);
}

TEST_CASE("Loading a spool sends the one before back to its spot", "[Fleet][Spools]")
{
    ShelfFile   file;
    SpoolShelf  shelf(file.path);
    std::string error;
    Spool       black = spool("Black", "#101010", "A1");
    black.printer     = "k2";
    black.unit        = 1;
    black.index       = 0;
    REQUIRE(shelf.put(black, error));
    CHECK(shelf.spools()[0].opened);
    Spool white   = spool("White", "#FFFFFF", "A2");
    white.printer = "k2";
    white.unit    = 1;
    white.index   = 0;
    REQUIRE(shelf.put(white, error));
    REQUIRE(shelf.in_slot("k2", 1, 0) != nullptr);
    CHECK(shelf.in_slot("k2", 1, 0)->name == "White");
    CHECK(shelf.find(id_of(shelf, "Black"))->printer.empty());
    CHECK(shelf.find(id_of(shelf, "Black"))->spot == "A1");
    CHECK(shelf.in_slot("k2", 1, 1) == nullptr);
}

TEST_CASE("A print comes off its spools and never below zero", "[Fleet][Spools]")
{
    ShelfFile   file;
    SpoolShelf  shelf(file.path);
    std::string error;
    REQUIRE(shelf.put(spool("Black", "#101010"), error));
    REQUIRE(shelf.put(spool("White", "#FFFFFF"), error));
    const std::string black = id_of(shelf, "Black"), white = id_of(shelf, "White");
    REQUIRE(shelf.use({{black, 70.5}, {white, 5000}, {"thrown away", 10}}, error));
    CHECK(shelf.find(black)->left_grams == Approx(929.5));
    CHECK(shelf.find(black)->opened);
    CHECK(shelf.find(white)->left_grams == Approx(0));
    REQUIRE(shelf.remove(white, error));
    CHECK(shelf.spools().size() == 1);
}

TEST_CASE("The closest colour leaves out other materials and empty spools", "[Fleet][Spools]")
{
    ShelfFile   file;
    SpoolShelf  shelf(file.path);
    std::string error;
    Spool       empty = spool("Empty red", "#C12E1F");
    empty.left_grams  = 0;
    REQUIRE(shelf.put(empty, error));
    REQUIRE(shelf.put(spool("Black", "#101010"), error));
    REQUIRE(shelf.put(spool("Red PETG", "#C12E1F", {}, "PETG"), error));
    REQUIRE(shelf.put(spool("Dark red", "#A82A20"), error));
    const std::vector<CloseSpool> found = shelf.closest("#C12E1F", "PLA", 3);
    REQUIRE(found.size() == 2);
    CHECK(found[0].spool == id_of(shelf, "Dark red"));
    CHECK(closeness(found[0].distance) == Closeness::Shade);
    CHECK(closeness(found[1].distance) == Closeness::None);
    CHECK(closeness(0) == Closeness::Same);
}

TEST_CASE("A damaged spool list comes back from its copy", "[Fleet][Spools]")
{
    ShelfFile   file;
    std::string error;
    {
        SpoolShelf shelf(file.path);
        REQUIRE(shelf.put(spool("Black", "#101010"), error));
        REQUIRE(shelf.load(error)); // the next start makes the copy
    }
    std::ofstream(file.path, std::ios::binary) << "{\"version\": 1, \"spo";
    SpoolShelf shelf(file.path);
    CHECK_FALSE(shelf.load(error));
    CHECK_FALSE(error.empty());
    REQUIRE(shelf.spools().size() == 1);
    CHECK(fs::exists(file.path + ".damaged"));
    // And stays, when he changes something right after.
    REQUIRE(shelf.put(spool("White", "#FFFFFF"), error));
    CHECK(shelf.spools().size() == 2);
}

TEST_CASE("His own spool weights go before the printer's percentage", "[Fleet][Spools]")
{
    FilamentSlot slot;
    slot.loaded            = true;
    slot.remaining_percent = 100;
    const std::vector<SlotAssignment> print = {{{0, "PLA", "#101010", 82}, slot}};
    CHECK(low_spools(print).empty());
    const std::vector<LowSpool> low = low_spools(print, [](const FilamentSlot&) { return 60.; });
    REQUIRE(low.size() == 1);
    CHECK(low[0].grams_left == Approx(60));
    CHECK(low_spools(print, [](const FilamentSlot&) { return -1.; }).empty()); // not one of his listed spools
}

TEST_CASE("Filament to buy comes from the real list", "[Fleet][Spools]")
{
    FilamentCatalogue catalogue;
    std::string       error;
    const fs::path    list = fs::path(PROFILES_DIR) / "BBL" / "filament" / "filaments_color_codes.json";
    REQUIRE(catalogue.load(list.string(), error));
    const std::vector<FilamentProduct> orange = catalogue.closest("#FF9016", "PLA", 2);
    REQUIRE_FALSE(orange.empty());
    CHECK(orange[0].line.rfind("PLA", 0) == 0);
    CHECK_FALSE(orange[0].code.empty());
    for (const FilamentProduct& product : catalogue.closest("#000000", "PLA", 20))
        CHECK(product.line.find("PLA-CF") == std::string::npos);
    CHECK(catalogue.closest("#FF9016", "Unobtainium", 2).empty());
    CHECK_FALSE(catalogue.load((list.parent_path() / "not there.json").string(), error));
}

TEST_CASE("Prices are kept and nonsense is refused", "[Fleet][Costs]")
{
    ScopedTemporaryDir dir;
    const std::string  path = (dir.path() / "costs.json").string();
    std::string        error;
    CostSheet          sheet;
    REQUIRE(sheet.load(path, error));
    CHECK(sheet.set("watts", 180));
    CHECK(sheet.set("fee_percent", 13.5));
    CHECK_FALSE(sheet.set("fee_percent", 120));
    CHECK_FALSE(sheet.set("watts", -1));
    CHECK_FALSE(sheet.set("rent", 5));
    sheet.prices["C:\\Covers\\kirby.3mf"] = 45;
    REQUIRE(sheet.save(path, error));
    CostSheet again;
    REQUIRE(again.load(path, error));
    CHECK(again.watts == Approx(180));
    CHECK(again.prices.at("C:\\Covers\\kirby.3mf") == Approx(45));
}
