#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <nlohmann/json.hpp>

#include "slic3r/GUI/ProjectTabLayout.hpp"
#include "slic3r/GUI/ProjectTabStore.hpp"
#include "slic3r/GUI/ProjectTabs.hpp"
#include "test_utils.hpp"

namespace fs = boost::filesystem;
using namespace Slic3r::GUI;
using nlohmann::json;

namespace {

void write_text(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path.string(), std::ios::binary) << text;
}

// A sleeping tab as the Plater leaves it, with its project on disk.
int add_sleeping(ProjectTabs& tabs, const ProjectTabStore& store, const std::string& name)
{
    const int id = tabs.add(name);
    tabs.find(id)->has_snapshot = true;
    write_text(ProjectTabStore::project_file(store.folder(id)), "3mf");
    return id;
}

constexpr ProjectTabMetrics METRICS{200, 80, 2, 20, 30, 60};

} // namespace

TEST_CASE("Project tabs start with one active tab", "[ProjectTabs]")
{
    ProjectTabs tabs;
    REQUIRE(tabs.size() == 1);
    CHECK(tabs.active_id() == tabs.all().front().id);
    CHECK(tabs.after_closing_active() == ProjectTabs::NO_TAB);
    CHECK(tabs.neighbour(1) == tabs.active_id());
    CHECK_FALSE(tabs.remove(tabs.active_id()));
}

TEST_CASE("A new project tab opens next to the active one", "[ProjectTabs]")
{
    ProjectTabs tabs;
    const int   first = tabs.active_id();
    const int   last  = tabs.add("last");
    const int   mid   = tabs.add("mid");
    CHECK(tabs.active_id() == first);
    CHECK(tabs.all()[1].id == mid);
    CHECK(tabs.all()[2].id == last);

    CHECK(tabs.neighbour(1) == mid);
    CHECK(tabs.neighbour(-1) == last);
    CHECK_FALSE(tabs.set_active(99));
}

TEST_CASE("Closing a project tab goes to its right neighbour first", "[ProjectTabs]")
{
    ProjectTabs tabs;
    const int   first  = tabs.active_id();
    const int   second = tabs.add("second");
    CHECK(tabs.after_closing_active() == second);
    REQUIRE(tabs.set_active(second));
    CHECK(tabs.after_closing_active() == first);
    REQUIRE(tabs.set_active(first));
    CHECK(tabs.remove(second));
    CHECK(tabs.size() == 1);
}

TEST_CASE("Project tabs survive a round trip through their file", "[ProjectTabs]")
{
    ProjectTabs tabs;
    ProjectTab& cover  = tabs.active();
    cover.name         = "cover";
    cover.file         = "C:/covers/cover.3mf";
    cover.file_stamp   = {133784512345678901, 36719661, true};
    cover.unsaved      = true;
    cover.has_snapshot = true;
    cover.in_preview   = true;
    cover.plate        = 2;
    cover.sliced       = {{0, "a.gcode"}, {2, "b.gcode"}};
    const int       cover_id    = cover.id;
    const FileStamp cover_stamp = cover.file_stamp;
    tabs.add("empty one"); // asleep with nothing to bring back

    ProjectTabs loaded;
    REQUIRE(loaded.from_json(tabs.to_json()));
    REQUIRE(loaded.size() == 1);
    const ProjectTab& back = loaded.active();
    CHECK(back.id == cover_id);
    CHECK(back.name == "cover");
    CHECK(back.file == "C:/covers/cover.3mf");
    CHECK(back.file_stamp == cover_stamp);
    CHECK(back.file_stamp.saved_here);
    CHECK(back.unsaved);
    CHECK(back.has_snapshot);
    CHECK(back.in_preview);
    CHECK(back.plate == 2);
    REQUIRE(back.sliced.size() == 2);
    CHECK(back.sliced[1].plate == 2);
    CHECK(back.sliced[1].gcode == "b.gcode");
    CHECK(loaded.add("next") > cover_id);
}

TEST_CASE("A damaged tab list is refused and changes nothing", "[ProjectTabs]")
{
    ProjectTabs tabs;
    const int   id = tabs.active_id();
    CHECK_FALSE(tabs.from_json(json::object()));
    CHECK_FALSE(tabs.from_json({{"version", 99}, {"tabs", json::array()}}));
    CHECK_FALSE(tabs.from_json({{"version", 1}, {"tabs", json::array()}}));
    CHECK_FALSE(tabs.from_json({{"version", 1}, {"tabs", {{{"id", "one"}, {"name", "x"}}}}}));
    CHECK_FALSE(tabs.from_json({{"version", 1}, {"tabs", {{{"id", 3}, {"name", "never stored"}}}}}));
    CHECK(tabs.active_id() == id);

    // A G-code name that leads out of the tab's folder is dropped, the tab stays.
    REQUIRE(tabs.from_json({{"version", 1},
                            {"active", 42},
                            {"tabs", {{{"id", 7}, {"name", "x"}, {"stored", true}, {"sliced", {{{"plate", 0}, {"gcode", "../../other.gcode"}}}}}}}}));
    CHECK(tabs.active_id() == 7);
    CHECK(tabs.active().sliced.empty());
}

TEST_CASE("The tab store brings back the last session", "[ProjectTabs]")
{
    ScopedTemporaryDir dir;
    std::string        error;
    int                kept = 0, open = 0;
    {
        ProjectTabStore store(dir.path());
        REQUIRE(store.keeps_tabs());
        ProjectTabs tabs;
        open           = tabs.active_id();
        const int lost = add_sleeping(tabs, store, "lost");
        kept           = add_sleeping(tabs, store, "kept");
        REQUIRE(store.save(tabs, error));
        fs::remove_all(store.folder(lost));
    }
    ProjectTabStore store(dir.path());
    ProjectTabs     tabs;
    REQUIRE(store.load(tabs));
    REQUIRE(tabs.size() == 2);
    // The one that was open keeps its place for a crash backup, though nothing is stored of it.
    CHECK(tabs.active_id() == open);
    CHECK_FALSE(tabs.active().has_snapshot);
    CHECK(tabs.neighbour(1) == kept);
    CHECK(tabs.find(kept)->has_snapshot);

    fs::remove_all(store.folder(kept));
    ProjectTabs nothing;
    CHECK_FALSE(store.load(nothing));
    CHECK(nothing.size() == 1);
}

TEST_CASE("A second window keeps its tabs to itself", "[ProjectTabs]")
{
    ScopedTemporaryDir dir;
    fs::path           second_folder;
    {
        ProjectTabStore first(dir.path());
        ProjectTabStore second(dir.path());
        REQUIRE(first.keeps_tabs());
        CHECK_FALSE(second.keeps_tabs());
        CHECK(second.folder(1) != first.folder(1));

        ProjectTabs tabs;
        std::string error;
        second_folder = second.folder(add_sleeping(tabs, second, "other window"));
        REQUIRE(second.save(tabs, error));
        CHECK_FALSE(fs::exists(dir.path() / "tabs.json"));
        CHECK(fs::exists(second_folder));
    }
    CHECK_FALSE(fs::exists(second_folder));
    CHECK(ProjectTabStore(dir.path()).keeps_tabs());
}

TEST_CASE("The tab store ignores a broken list", "[ProjectTabs]")
{
    ScopedTemporaryDir dir;
    ProjectTabStore    store(dir.path());
    ProjectTabs        tabs;
    CHECK_FALSE(store.load(tabs));
    write_text(dir.path() / "tabs.json", "{\"version\": 1, \"tabs\": [");
    CHECK_FALSE(store.load(tabs));
    write_text(dir.path() / "tabs.json", "[1, 2]");
    CHECK_FALSE(store.load(tabs));
    CHECK(tabs.size() == 1);
}

TEST_CASE("A damaged tab list doesn't cost him the projects in it", "[ProjectTabs]")
{
    ScopedTemporaryDir dir;
    std::string        error;
    {
        ProjectTabStore store(dir.path());
        ProjectTabs     tabs;
        add_sleeping(tabs, store, "one");
        add_sleeping(tabs, store, "two");
        // The open one was stored before too, so its folder is called like the first tab of a new list.
        tabs.active().has_snapshot = true;
        write_text(ProjectTabStore::project_file(store.folder(tabs.active_id())), "3mf");
        REQUIRE(tabs.active_id() == 1);
        REQUIRE(store.save(tabs, error));
    }
    const fs::path list = dir.path() / "tabs.json";
    json           saved;
    fs::ifstream(list) >> saved;

    std::string damaged;
    SECTION("cut off") { damaged = saved.dump().substr(0, 60); }
    SECTION("empty") { damaged = ""; }
    SECTION("zeros after a power cut") { damaged = std::string(300, '\0'); }
    SECTION("another version")
    {
        saved["version"] = 99;
        damaged          = saved.dump();
    }
    SECTION("one bad entry")
    {
        saved["tabs"][1]["id"] = "two";
        damaged                = saved.dump();
    }
    write_text(list, damaged);

    ProjectTabStore store(dir.path());
    ProjectTabs     tabs;
    REQUIRE(store.load(tabs));
    int with_project = 0;
    for (const int id : {1, 2, 3}) {
        REQUIRE(tabs.find(id) != nullptr);
        CHECK(tabs.find(id)->has_snapshot);
        with_project += tabs.find(id)->unsaved;
    }
    CHECK(with_project >= 1); // the ones without their entry are never thrown away without asking
    CHECK(tabs.add("next") > 3);

    // What the app does at every start.
    store.clean(tabs);
    REQUIRE(store.save(tabs, error));
    for (const int id : {1, 2, 3})
        CHECK(fs::exists(ProjectTabStore::project_file(store.folder(id))));
    CHECK(fs::exists(dir.path() / "tabs.json.damaged"));
    ProjectTabs again;
    REQUIRE(store.load(again));
    CHECK(again.find(3) != nullptr);
}

TEST_CASE("Project folders without a tab list come back", "[ProjectTabs]")
{
    ScopedTemporaryDir dir;
    ProjectTabStore    store(dir.path());
    write_text(ProjectTabStore::project_file(store.folder(1)), "3mf");
    ProjectTabs tabs;
    REQUIRE(store.load(tabs));
    CHECK(tabs.active_id() != 1); // the empty plate must not be stored over it
    CHECK(tabs.find(1)->name == "Recovered project 1");
    tabs.set_active(1);
    tabs.drop_lost();
    CHECK(tabs.size() == 1);
}

TEST_CASE("A tab whose file is newer than its stored copy comes back from the file", "[ProjectTabs]")
{
    ProjectTab tab;
    tab.file         = "C:/covers/cover.3mf";
    tab.has_snapshot = true;
    CHECK_FALSE(wakes_from_file(tab, true));
    tab.snapshot_outdated = true;
    CHECK(wakes_from_file(tab, true));
    CHECK_FALSE(wakes_from_file(tab, false)); // the older copy is all there is
    tab.kind = ProjectTabKind::Preview;
    CHECK_FALSE(wakes_from_file(tab, true));

    ProjectTabs tabs;
    tabs.active().has_snapshot = tabs.active().snapshot_outdated = true;
    ProjectTabs loaded;
    REQUIRE(loaded.from_json(tabs.to_json()));
    CHECK(loaded.active().snapshot_outdated);
}

TEST_CASE("Closing the window while a project is being opened leaves the tabs alone", "[ProjectTabs]")
{
    CHECK(close_step(false, true) == CloseStep::Ask);
    CHECK(close_step(true, true) == CloseStep::Stay);
    CHECK(close_step(true, false) == CloseStep::LeaveTabs);
}

TEST_CASE("Cleaning the tab store only deletes what no tab uses", "[ProjectTabs]")
{
    ScopedTemporaryDir dir;
    ProjectTabStore    store(dir.path());
    ProjectTabs        tabs;
    const int          asleep = add_sleeping(tabs, store, "asleep");
    const int          closed = add_sleeping(tabs, store, "closed");
    tabs.find(asleep)->sliced = {{0, "used.gcode"}};
    write_text(store.folder(asleep) / "used.gcode", "G1");
    write_text(store.folder(asleep) / "old.gcode", "G1");
    write_text(store.folder(tabs.active_id()) / "open.gcode", "G1");
    write_text(dir.path() / "tab-mine" / "note.txt", "not a tab");
    REQUIRE(tabs.remove(closed));

    store.clean(tabs);
    CHECK(fs::exists(store.folder(asleep) / "used.gcode"));
    CHECK_FALSE(fs::exists(store.folder(asleep) / "old.gcode"));
    CHECK(fs::exists(ProjectTabStore::project_file(store.folder(asleep))));
    CHECK_FALSE(fs::exists(store.folder(closed)));
    CHECK(fs::exists(store.folder(tabs.active_id()) / "open.gcode"));
    CHECK(fs::exists(dir.path() / "tab-mine" / "note.txt"));
}

TEST_CASE("Moving G-code into a tab's folder", "[ProjectTabs]")
{
    ScopedTemporaryDir dir;
    std::string        error;
    write_text(dir.path() / "from.gcode", "G1 X1");
    write_text(dir.path() / "to.gcode", "older");
    REQUIRE(move_file(dir.path() / "from.gcode", dir.path() / "to.gcode", error));
    CHECK_FALSE(fs::exists(dir.path() / "from.gcode"));
    CHECK(fs::file_size(dir.path() / "to.gcode") == 5);

    // Already there after waking up, the same file must not be deleted.
    REQUIRE(move_file(dir.path() / "to.gcode", dir.path() / "to.gcode", error));
    CHECK(fs::exists(dir.path() / "to.gcode"));

    CHECK_FALSE(move_file(dir.path() / "missing.gcode", dir.path() / "x.gcode", error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("Project tabs share the title bar", "[ProjectTabs]")
{
    const ProjectTabLayout one(1, 0, 1000, METRICS);
    CHECK(one.tab_width() == METRICS.max_tab);
    CHECK(one.hit(10).part == ProjectTabLayout::Part::Tab);
    CHECK(one.hit(190).part == ProjectTabLayout::Part::Close);
    CHECK(one.hit(201).part == ProjectTabLayout::Part::None);
    CHECK(one.hit(210).part == ProjectTabLayout::Part::NewTab);
    CHECK(one.hit(400).part == ProjectTabLayout::Part::None); // the window is dragged from here
    CHECK(one.hit(-1).part == ProjectTabLayout::Part::None);

    const ProjectTabLayout five(5, 0, 600, METRICS);
    CHECK(five.visible() == 5);
    CHECK(five.tab_width() == 100);
    CHECK(five.hit(five.tab_left(3) + 5).tab == 3);
}

TEST_CASE("Project tabs that don't fit scroll with the active one", "[ProjectTabs]")
{
    const ProjectTabLayout start(10, 0, 420, METRICS); // room for 4
    CHECK(start.visible() == 4);
    CHECK(start.first() == 0);
    const ProjectTabLayout end(10, 9, 420, METRICS);
    CHECK(end.first() == 6);
    CHECK(end.hit(end.tab_left(9) + 5).tab == 9);

    const ProjectTabLayout squeezed(3, 2, 10, METRICS);
    CHECK(squeezed.visible() == 1);
    CHECK(squeezed.first() == 2);
    CHECK(ProjectTabLayout(0, 0, 500, METRICS).hit(5).part == ProjectTabLayout::Part::None);
}

TEST_CASE("An untitled project tab is named after what is on its plate", "[ProjectTabs]")
{
    ProjectTab tab;
    tab.name = "Untitled";
    CHECK(tab.label() == "Untitled");
    tab.content = "block.stl";
    CHECK(tab.label() == "block.stl");
    tab.file = "C:/prints/cover.3mf";
    tab.name = "cover";
    CHECK(tab.label() == "cover");
}

TEST_CASE("A project that is open already is found by its file", "[ProjectTabs]")
{
    ProjectTabs tabs;
    const int   cover     = tabs.add("cover");
    tabs.find(cover)->file = "C:/prints/cover.3mf";

    CHECK(tabs.find_file("C:/prints/cover.3mf") == cover);
    CHECK(tabs.find_file("C:/prints/../prints/Cover.3mf") == cover);
    CHECK(tabs.find_file("C:/prints/other.3mf") == ProjectTabs::NO_TAB);
    CHECK(tabs.find_file("") == ProjectTabs::NO_TAB); // the untitled one has no file either
}

TEST_CASE("A tab's own copy isn't mistaken for his project file", "[ProjectTabs]")
{
    ScopedTemporaryDir    dir;
    const ProjectTabStore store(dir.path());
    CHECK(ProjectTabStore::is_project_file(ProjectTabStore::project_file(store.folder(12))));
    CHECK_FALSE(ProjectTabStore::is_project_file("C:/prints/project.3mf"));
    CHECK_FALSE(ProjectTabStore::is_project_file("C:/prints/tab-12/cover.3mf"));
    CHECK_FALSE(ProjectTabStore::is_project_file(""));
}

TEST_CASE("A project file that was rebuilt while it was open is noticed", "[ProjectTabs][ProjectFile]")
{
    ScopedTemporaryDir            dir;
    const boost::filesystem::path file = dir.path() / "kirby_body.3mf";
    CHECK(change_since(file, {}) == FileChange::None); // nothing there to lose

    const auto write = [&file](const std::string& content) { boost::filesystem::ofstream(file) << content; };
    write("old");
    const FileStamp opened = FileStamp::of(file);
    REQUIRE(opened.known());
    CHECK(change_since(file, opened) == FileChange::None);
    CHECK(change_since(file, {}) == FileChange::Unsure);

    write("rebuilt");
    CHECK(change_since(file, opened) == FileChange::Changed);
    write("new");
    boost::filesystem::last_write_time(file, boost::filesystem::last_write_time(file) + 60); // as long as the old one
    CHECK(change_since(file, opened) == FileChange::Changed);
    boost::filesystem::remove(file);
    CHECK(change_since(file, opened) == FileChange::None);
}

TEST_CASE("A file he only opened is never saved over without a question", "[ProjectTabs][ProjectFile]")
{
    ScopedTemporaryDir            dir;
    const boost::filesystem::path file = dir.path() / "cover.3mf";
    CHECK(question_before_saving(file, {}) == SaveQuestion::None); // gone, saving only brings it back
    CHECK_FALSE(FileStamp::of_saved(file).saved_here);

    boost::filesystem::ofstream(file) << "cover";
    CHECK(question_before_saving(file, FileStamp::of(file)) == SaveQuestion::OnlyOpened);
    CHECK(question_before_saving(file, {}) == SaveQuestion::MaybeChanged);

    const FileStamp saved = FileStamp::of_saved(file);
    CHECK(question_before_saving(file, saved) == SaveQuestion::None);
    boost::filesystem::ofstream(file) << "rebuilt cover";
    CHECK(question_before_saving(file, saved) == SaveQuestion::Changed); // his own save doesn't excuse this one
}

TEST_CASE("Tab lists from before saved_here count every file as only opened", "[ProjectTabs][ProjectFile]")
{
    ProjectTabs tabs;
    tabs.active().file       = "C:/covers/cover.3mf";
    tabs.active().file_stamp = {1, 10, true};
    tabs.active().has_snapshot = true;
    nlohmann::json old = tabs.to_json();
    for (nlohmann::json& tab : old["tabs"])
        tab.erase("saved_here");
    ProjectTabs loaded;
    REQUIRE(loaded.from_json(old));
    CHECK_FALSE(loaded.active().file_stamp.saved_here);
}

TEST_CASE("A copy never takes the place of another file", "[ProjectTabs][ProjectFile]")
{
    ScopedTemporaryDir            dir;
    const boost::filesystem::path file = dir.path() / "kirby v1.5.3mf";
    boost::filesystem::ofstream(file) << "a";
    CHECK(free_name_beside(file) == dir.path() / "kirby v1.5 (2).3mf");
    boost::filesystem::ofstream(dir.path() / "kirby v1.5 (2).3mf") << "b";
    CHECK(free_name_beside(file) == dir.path() / "kirby v1.5 (3).3mf");
}

TEST_CASE("Several files together aren't named after one of them", "[ProjectTabs][ProjectFile]")
{
    CHECK(name_for_several({"kirby_body.3mf", "kirby_feet.3mf"}) == "kirby_body + kirby_feet");
    CHECK(name_for_several({"a.3mf", "b.3mf", "c.stl", "d.stl"}) == "a + b + 2 more");
}

TEST_CASE("Of two tabs with the same file the up to date one is found", "[ProjectTabs][ProjectFile]")
{
    ProjectTabs     tabs;
    const FileStamp before{1, 10}, now{2, 10};
    const int       old_one = tabs.add("cover"), new_one = tabs.add("cover");
    for (const int id : {old_one, new_one}) {
        tabs.find(id)->file       = "C:/prints/cover.3mf";
        tabs.find(id)->file_stamp = id == old_one ? before : now;
    }
    CHECK(tabs.find_file("C:/prints/cover.3mf", now) == new_one);
    CHECK(tabs.find_file("C:/prints/cover.3mf", before) == old_one);
    CHECK(tabs.find_file("C:/prints/cover.3mf", {3, 10}) != ProjectTabs::NO_TAB);
}
