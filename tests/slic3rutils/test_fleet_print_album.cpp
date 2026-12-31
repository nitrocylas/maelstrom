#include <catch2/catch_test_macros.hpp>

#include "slic3r/Fleet/PrintAlbum.hpp"

#include <boost/filesystem/operations.hpp>

#include <algorithm>
#include <iterator>

using namespace Slic3r::Fleet;
namespace fs = boost::filesystem;

namespace {

constexpr std::time_t START = 1797140000;

struct Shelf
{
    fs::path   folder = fs::temp_directory_path() / fs::unique_path("album-%%%%%%%%");
    PrintAlbum album{folder};

    ~Shelf()
    {
        boost::system::error_code ignored;
        fs::remove_all(folder, ignored);
    }

    void print(const std::string& job, std::time_t from, int pictures, bool is_new = true)
    {
        for (int i = 0; i < pictures; ++i) {
            album.begin("left", job, is_new && i == 0, from + i * PrintAlbum::SPACING);
            album.add("left", "jpeg " + std::to_string(i), from + i * PrintAlbum::SPACING);
        }
    }

    size_t kept(const char* kind) const
    {
        const fs::path at = folder / "left" / kind;
        return fs::exists(at) ? size_t(std::distance(fs::directory_iterator(at), fs::directory_iterator())) : 0;
    }
};

} // namespace

TEST_CASE("The album holds the last print, a picture a minute", "[Fleet][PrintAlbum]")
{
    Shelf shelf;
    shelf.print("cover", START, 5);
    CHECK(shelf.album.job("left") == "cover");
    REQUIRE(shelf.album.pictures("left").size() == 5);
    CHECK(shelf.album.picture("left", START + 60) == "jpeg 1");
    shelf.album.add("left", "too soon", START + 4 * 60 + 10);
    shelf.album.add("left", "", START + 600);
    CHECK(shelf.album.pictures("left").size() == 5);
    CHECK(shelf.album.pictures("right").empty());
    CHECK(shelf.album.picture("left", 1).empty());
    CHECK(shelf.album.marked("left") == -1);
}

TEST_CASE("A print over two days doesn't fill the disk", "[Fleet][PrintAlbum]")
{
    Shelf shelf;
    shelf.print("castle", START, 48 * 60);
    const std::vector<std::time_t> taken = shelf.album.pictures("left");
    CHECK(taken.size() <= PrintAlbum::MOST_PICTURES);
    CHECK(taken.size() > PrintAlbum::MOST_PICTURES / 3);
    CHECK(taken.front() == START);
    CHECK(taken.back() > START + 47 * 3600);
}

TEST_CASE("The album goes on after the app was closed for a moment", "[Fleet][PrintAlbum]")
{
    Shelf shelf;
    shelf.print("cover", START, 3);
    SECTION("the same print")
    {
        shelf.print("cover", START + 600, 2, false);
        CHECK(shelf.album.pictures("left").size() == 5);
    }
    SECTION("the same file, printed again the next day")
    {
        shelf.print("cover", START + 86400, 2, false);
        CHECK(shelf.album.pictures("left").size() == 2);
    }
    SECTION("the same file, seen starting again")
    {
        shelf.print("cover", START + 600, 2, true);
        CHECK(shelf.album.pictures("left").size() == 2);
    }
    SECTION("another file")
    {
        shelf.print("stand", START + 600, 2, false);
        CHECK(shelf.album.job("left") == "stand");
        CHECK(shelf.album.pictures("left").size() == 2);
    }
}

TEST_CASE("From the marked picture on it is spaghetti", "[Fleet][PrintAlbum]")
{
    Shelf       shelf;
    std::string error;
    shelf.print("cover", START, 20);
    REQUIRE(shelf.album.mark("left", START + 15 * 60, error));
    CHECK(shelf.album.marked("left") == START + 15 * 60);
    CHECK(shelf.kept("spaghetti") == 5);
    CHECK(shelf.kept("fine") == 8);

    SECTION("he looks again and it started later")
    {
        REQUIRE(shelf.album.mark("left", START + 18 * 60, error));
        CHECK(shelf.kept("spaghetti") == 2);
        CHECK(shelf.kept("fine") == 8);
    }
    SECTION("it wasn't any after all")
    {
        REQUIRE(shelf.album.mark("left", 0, error));
        CHECK(shelf.album.marked("left") == 0);
        CHECK(shelf.kept("spaghetti") == 0);
        CHECK(shelf.kept("fine") == 8);
    }
    SECTION("the next print leaves the lessons alone")
    {
        shelf.print("stand", START + 7200, 3);
        CHECK(shelf.album.marked("left") == -1);
        CHECK(shelf.kept("spaghetti") == 5);
        CHECK(shelf.kept("unsure") == 0);
    }
}

TEST_CASE("What comes after the mark counts too", "[Fleet][PrintAlbum]")
{
    Shelf       shelf;
    std::string error;
    shelf.print("cover", START, 10);
    REQUIRE(shelf.album.mark("left", START + 8 * 60, error));
    shelf.print("cover", START + 10 * 60, 3, false);
    shelf.print("stand", START + 7200, 1);
    CHECK(shelf.kept("spaghetti") == 5);
}

TEST_CASE("Only a picture that is there can be marked", "[Fleet][PrintAlbum]")
{
    Shelf       shelf;
    std::string error;
    CHECK_FALSE(shelf.album.mark("left", 0, error));
    CHECK_FALSE(error.empty());
    shelf.print("cover", START, 3);
    CHECK_FALSE(shelf.album.mark("left", START + 1, error));
    CHECK(shelf.kept("spaghetti") == 0);
}

TEST_CASE("A print he said nothing about is put aside as unsure", "[Fleet][PrintAlbum]")
{
    Shelf shelf;
    shelf.print("cover", START, 30);
    shelf.print("stand", START + 7200, 1);
    CHECK(shelf.kept("unsure") == 8);
    CHECK(shelf.kept("fine") == 0);
}

TEST_CASE("A false alarm is kept as fine", "[Fleet][PrintAlbum]")
{
    Shelf shelf;
    shelf.album.keep_as_fine("left", "jpeg", START);
    shelf.album.keep_as_fine("left", "", START + 1);
    CHECK(shelf.kept("fine") == 1);
}
