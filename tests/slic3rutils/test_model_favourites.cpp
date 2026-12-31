#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "slic3r/GUI/ModelFavourites.hpp"
#include "test_utils.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/nowide/fstream.hpp>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

using namespace Slic3r::GUI;
namespace fs = boost::filesystem;

namespace {

constexpr std::int64_t NOW = 1765500000;
constexpr std::time_t  DAY = 24 * 60 * 60;

ModelFavourite favourite(const std::string& link, const std::string& title)
{
    const auto item = make_favourite("printables", link, title, "", NOW);
    REQUIRE(item.has_value());
    return *item;
}

void write(const fs::path& path, const std::string& text)
{
    boost::nowide::ofstream file(path.string(), std::ios::binary);
    file << text;
}

std::string read(const fs::path& path)
{
    boost::nowide::ifstream file(path.string(), std::ios::binary);
    return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
}

} // namespace

TEST_CASE("Addresses that only look like a model site are turned away", "[ModelFavourites]")
{
    const std::string url = GENERATE(as<std::string>{},
        "http://makerworld.com/en/models/1",
        "https://makerworld.com.evil.example/en/models/1",
        "https://notmakerworld.com/en/models/1",
        "https://makerworld.com@evil.example/models/1",
        "https://makerworld.com:8443/en/models/1",
        "https://evil.example/?https://makerworld.com/",
        "https://evil.example\\.makerworld.com/",
        "https://m\xC3\xA4kerworld.com/",
        "file:///C:/Windows/win.ini",
        "javascript:alert(1)",
        "https://",
        "");
    CAPTURE(url);
    CHECK(model_site_for_url(url) == nullptr);
    CHECK_FALSE(is_model_site_file(url));
}

TEST_CASE("A site is recognised on its own host and subdomains", "[ModelFavourites]")
{
    const ModelSite* site = model_site_for_url("HTTPS://WWW.Printables.com/model/3161-3d-benchy?x=1");
    REQUIRE(site != nullptr);
    CHECK(site->id == "printables");
    CHECK(model_site_for_url("https://makerworld.bblmw.com/a.3mf") == nullptr);
    CHECK(is_model_site_file("https://makerworld.bblmw.com/a.3mf"));
}

TEST_CASE("An address with characters that could end a string is refused", "[ModelFavourites]")
{
    CHECK_FALSE(parse_https_url("https://makerworld.com/\"onload=x").has_value());
    CHECK_FALSE(parse_https_url("https://makerworld.com/<b>").has_value());
    CHECK_FALSE(parse_https_url("https://makerworld.com/a\nb").has_value());
}

TEST_CASE("Sign-in pages are told apart from model pages", "[ModelFavourites]")
{
    CHECK(is_sign_in_url("https://accounts.google.com/o/oauth2/auth?client_id=1"));
    CHECK(is_sign_in_url("https://www.thingiverse.com/login/google"));
    CHECK(is_sign_in_url("https://id.creality.com/__/auth/handler?providerId=google.com"));
    CHECK_FALSE(is_sign_in_url("https://id.creality.com.evil.example/__/auth/handler"));
    CHECK_FALSE(is_sign_in_url("https://www.crealitycloud.com/model-detail/abc"));
    CHECK_FALSE(is_sign_in_url("https://www.thingiverse.com/thing:763622"));
    CHECK_FALSE(is_sign_in_url("https://accounts.google.com.evil.example/login"));
}

TEST_CASE("An open in slicer link gives the file address and name", "[ModelFavourites]")
{
    const std::string link = GENERATE(as<std::string>{},
        "bambustudio://open?file=https%3A%2F%2Fmakerworld.bblmw.com%2Fm%2Fabc.3mf%3Fexp%3D9%26key%3Dk%26name%3DMy%2520box.3mf",
        "bambustudio://open/?file=https%3A%2F%2Fmakerworld.bblmw.com%2Fm%2Fabc.3mf%3Fexp%3D9%26key%3Dk&name=My%20box.3mf",
        "bambustudioopen://https%3A%2F%2Fmakerworld.bblmw.com%2Fm%2Fabc.3mf%3Fexp%3D9%26key%3Dk%26name%3DMy%2520box.3mf",
        "OrcaSlicer://open?file=https://makerworld.bblmw.com/m/abc.3mf?exp=9&key=k&name=My%20box.3mf");
    CAPTURE(link);
    REQUIRE(is_slicer_link(link));
    const auto file = parse_slicer_link(link);
    REQUIRE(file.has_value());
    CHECK(file->url == "https://makerworld.bblmw.com/m/abc.3mf?exp=9&key=k");
    CHECK(file->file_name == "My box.3mf");
}

TEST_CASE("An open in slicer link to anywhere else is refused", "[ModelFavourites]")
{
    const std::string link = GENERATE(as<std::string>{},
        "bambustudio://open?file=https%3A%2F%2Fevil.example%2Fa.3mf",
        "orcaslicer://open?file=http%3A%2F%2Ffiles.printables.com%2Fa.stl",
        "orcaslicer://open?file=C%3A%5CWindows%5Ca.3mf",
        "orcaslicer://open?file=file%3A%2F%2F%2FC%3A%2Fa.3mf",
        "crealityprintlink://open?code=12345",
        "orcaslicer://open",
        "https://files.printables.com/a.stl");
    CAPTURE(link);
    CHECK_FALSE(parse_slicer_link(link).has_value());
}

TEST_CASE("Only models from a site's own page may be downloaded", "[ModelFavourites]")
{
    const std::string page = "https://www.printables.com/model/3161-3d-benchy";
    const std::string file = "https://files.printables.com/media/benchy";

    const std::string model = GENERATE(as<std::string>{}, "a.3mf", "A.STL", "a.step", "a.stp", "a.zip");
    CAPTURE(model);
    CHECK(check_model_download(page, file, model, 1000) == DownloadCheck::Ok);
    CHECK(check_model_download(page, file, model, -1) == DownloadCheck::Ok);
    CHECK(check_model_download(page, "blob:https://www.printables.com/1234", model, 1000) == DownloadCheck::Ok);
    CHECK(check_model_download(page, file, model, MAX_MODEL_DOWNLOAD_BYTES + 1) == DownloadCheck::TooBig);
    CHECK(check_model_download("https://evil.example/", file, model, 1000) == DownloadCheck::NotFromASite);
    CHECK(check_model_download(page, "blob:https://evil.example/1", model, 1000) == DownloadCheck::NotFromASite);
    CHECK(check_model_download(page, "http://files.printables.com/a", model, 1000) == DownloadCheck::NotFromASite);
}

TEST_CASE("Programs, pages and sliced files are not models", "[ModelFavourites]")
{
    const std::string page = "https://makerworld.com/en/models/1";
    const std::string file = "https://makerworld.bblmw.com/x";
    CHECK(check_model_download(page, file, "setup.exe", 1) == DownloadCheck::NotAModel);
    CHECK(check_model_download(page, file, "model.stl.exe", 1) == DownloadCheck::NotAModel);
    CHECK(check_model_download(page, file, "", 1) == DownloadCheck::NotAModel);
    CHECK(check_model_download(page, file, "Box.GCODE.3mf", 1) == DownloadCheck::Sliced);
}

TEST_CASE("A download name cannot leave its folder or name a device", "[ModelFavourites]")
{
    CHECK(clean_download_name("C:\\Users\\me\\Downloads\\box.3mf") == "box.3mf");
    CHECK(clean_download_name("../../box.stl") == "box.stl");
    CHECK(clean_download_name("con.stl") == "_con.stl");
    CHECK(clean_download_name("box.stl. ") == "box.stl");
    CHECK(clean_download_name("..").empty());

    const std::string cut = clean_download_name(std::string(400, 'a') + ".step");
    CHECK(cut.size() <= 120);
    CHECK_THAT(cut, Catch::Matchers::EndsWith("a.step"));
}

TEST_CASE("The same model under another address is the same favourite", "[ModelFavourites]")
{
    const auto english = make_favourite("makerworld", "https://makerworld.com/en/models/1235145-chainsaw-holder?from=search#profile-2", "Holder", "", NOW);
    const auto german  = make_favourite("makerworld", "https://makerworld.com/de/models/1235145", "Halter", "", NOW);
    REQUIRE(english.has_value());
    REQUIRE(german.has_value());
    CHECK(english->id == german->id);
    CHECK(english->link == "https://makerworld.com/en/models/1235145-chainsaw-holder");
}

TEST_CASE("A favourite keeps nothing from a page but clean text and the site's own links", "[ModelFavourites]")
{
    const auto item = make_favourite("printables", "https://www.printables.com/model/1-box", "  Box\n\twith\x01 lid ", "https://evil.example/track.gif", NOW);
    REQUIRE(item.has_value());
    CHECK(item->title == "Box with lid");
    CHECK(item->thumb.empty());

    CHECK_FALSE(make_favourite("printables", "https://makerworld.com/en/models/1", "Box", "", NOW).has_value());
    CHECK_FALSE(make_favourite("printables", "https://www.printables.com/", "Box", "", NOW).has_value());
    CHECK_FALSE(make_favourite("nowhere", "https://www.printables.com/model/1", "Box", "", NOW).has_value());
}

TEST_CASE("A long title is cut between characters", "[ModelFavourites]")
{
    std::string title;
    for (int i = 0; i < 200; ++i)
        title += "\xE2\x82\xAC";
    const auto item = make_favourite("printables", "https://www.printables.com/model/1-box", title, "", NOW);
    REQUIRE(item.has_value());
    CHECK(item->title.size() <= 200);
    CHECK(item->title.size() % 3 == 0);
}

TEST_CASE("Cards read from a page are checked one by one", "[ModelFavourites]")
{
    const std::string page = R"({"cards":[
        {"title":"Gecko","link":"https://www.thingiverse.com/thing:1","thumb":"https://cdn.thingiverse.com/a.jpg"},
        {"title":"Advert","link":"https://shop.example/thing:2","thumb":""},
        {"title":"A person","link":"https://www.thingiverse.com/someone/designs"},
        {"title":5,"link":"https://www.thingiverse.com/thing:3"},
        "nonsense", null]})";
    std::vector<ModelFavourite> cards;
    std::size_t                 skipped = 0;
    REQUIRE(parse_page_cards(page, "thingiverse", NOW, cards, skipped));
    REQUIRE(cards.size() == 2);
    CHECK(skipped == 4);
    CHECK(cards[0].title == "Gecko");
    CHECK(cards[0].thumb == "https://cdn.thingiverse.com/a.jpg");
    CHECK(cards[0].added == NOW);
    CHECK_FALSE(cards[1].title.empty());
}

TEST_CASE("An answer from a page that is not a list of cards is an error", "[ModelFavourites]")
{
    const std::string page = GENERATE(as<std::string>{}, "", "null", "[]", "{\"cards\":5}", "{\"cards\":[");
    CAPTURE(page);
    std::vector<ModelFavourite> cards;
    std::size_t                 skipped = 0;
    CHECK_FALSE(parse_page_cards(page, "thingiverse", NOW, cards, skipped));
    CHECK(cards.empty());
}

TEST_CASE("A saved page is linked by its real address and not by what it claims", "[ModelFavourites]")
{
    const std::string answer = R"({"title":"Lamp","thumb":"","link":"https://evil.example/"})";
    const auto item = parse_page_model(answer, "creality", "https://www.crealitycloud.com/model-detail/aquaflora-lamp?source=1", NOW);
    REQUIRE(item.has_value());
    CHECK(item->link == "https://www.crealitycloud.com/model-detail/aquaflora-lamp");
    CHECK_FALSE(parse_page_model(answer, "creality", "https://www.crealitycloud.com/user/me", NOW).has_value());
}

TEST_CASE("Favourites survive a save and a load", "[ModelFavourites]")
{
    const ScopedTemporaryFile file(".json");
    std::string               error;

    ModelFavourites saved(file.string());
    REQUIRE(saved.load(error));
    CHECK(saved.items().empty());
    CHECK(saved.add(favourite("https://www.printables.com/model/1-box", "Box \"one\" \xF0\x9F\xA6\x8E")) == ModelFavourites::AddResult::Added);
    CHECK(saved.add(favourite("https://www.printables.com/model/2-lid", "Lid")) == ModelFavourites::AddResult::Added);
    REQUIRE(saved.save(error));

    ModelFavourites loaded(file.string());
    REQUIRE(loaded.load(error));
    REQUIRE(loaded.items().size() == 2);
    CHECK(loaded.items()[0].title == "Box \"one\" \xF0\x9F\xA6\x8E");
    CHECK(loaded.items()[0].added == NOW);
    CHECK(loaded.items()[1].id == "printables:2");
}

TEST_CASE("A broken favourites file is reported and never overwritten", "[ModelFavourites]")
{
    const std::string content = GENERATE(as<std::string>{}, "{\"version\":1,\"items\":[", "[]", "{\"version\":99,\"items\":[]}");
    CAPTURE(content);
    const ScopedTemporaryFile file(".json");
    write(file.path(), content);

    ModelFavourites favourites(file.string());
    std::string     error;
    CHECK_FALSE(favourites.load(error));
    CHECK_FALSE(error.empty());
    favourites.add(favourite("https://www.printables.com/model/1-box", "Box"));
    CHECK_FALSE(favourites.save(error));
    CHECK(read(file.path()) == content);
}

TEST_CASE("Saving a model again refreshes it and keeps its date", "[ModelFavourites]")
{
    ModelFavourites favourites("unused.json");
    auto            first = favourite("https://www.printables.com/model/1-box", "Box");
    first.thumb           = "https://media.printables.com/a.jpg";
    favourites.add(first);

    auto again  = favourite("https://www.printables.com/model/1-better-box", "Better box");
    again.added = NOW + 5;
    CHECK(favourites.add(again) == ModelFavourites::AddResult::AlreadyThere);
    REQUIRE(favourites.items().size() == 1);
    CHECK(favourites.items()[0].title == "Better box");
    CHECK(favourites.items()[0].thumb == first.thumb);
    CHECK(favourites.items()[0].added == NOW);
}

TEST_CASE("A removed favourite can be put back where it was", "[ModelFavourites]")
{
    ModelFavourites favourites("unused.json");
    for (const char* number : { "1", "2", "3" })
        favourites.add(favourite(std::string("https://www.printables.com/model/") + number, number));

    CHECK_FALSE(favourites.undo_remove());
    CHECK_FALSE(favourites.remove("printables:9"));
    REQUIRE(favourites.remove("printables:2"));
    CHECK(favourites.items().size() == 2);
    REQUIRE(favourites.undo_remove());
    REQUIRE(favourites.items().size() == 3);
    CHECK(favourites.items()[1].id == "printables:2");
    CHECK_FALSE(favourites.undo_remove());
}

TEST_CASE("The list for the page is JSON with an id for every favourite", "[ModelFavourites]")
{
    ModelFavourites favourites("unused.json");
    favourites.add(favourite("https://www.printables.com/model/1-box", "</script><b>Box"));
    const nlohmann::json list = nlohmann::json::parse(favourites.to_json());
    REQUIRE(list.size() == 1);
    CHECK(list[0]["id"] == "printables:1");
    CHECK(list[0]["title"] == "</script><b>Box");
}

TEST_CASE("Old downloads are cleared unless the user saved over them", "[ModelFavourites]")
{
    const ScopedTemporaryDir root;
    std::string              error;
    const fs::path untouched = make_download_folder(root.path(), error);
    const fs::path saved     = make_download_folder(root.path(), error);
    const fs::path half      = make_download_folder(root.path(), error);
    REQUIRE_FALSE(untouched.empty());
    REQUIRE(untouched != saved);

    write(untouched / "a.3mf", "model");
    mark_downloaded(untouched / "a.3mf");
    write(saved / "b.3mf", "model");
    mark_downloaded(saved / "b.3mf");
    fs::last_write_time(saved / "b.3mf", fs::last_write_time(saved / "b.3mf") + 60);
    write(half / "c.3mf", "mod");

    const std::time_t now = fs::last_write_time(untouched);
    remove_old_downloads(root.path(), now + DAY);
    CHECK(fs::exists(untouched / "a.3mf"));

    remove_old_downloads(root.path(), now + 30 * DAY);
    CHECK_FALSE(fs::exists(untouched));
    CHECK_FALSE(fs::exists(half));
    CHECK(fs::exists(saved / "b.3mf"));
}
