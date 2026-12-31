#include "ProjectTabStore.hpp"

#include "libslic3r/FlushToDisk.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <exception>
#include <iterator>
#include <system_error>
#include <thread>
#include <utility>

#include <boost/filesystem.hpp>
#include <boost/interprocess/exceptions.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

namespace {

constexpr const char* INDEX_NAME     = "tabs.json";
constexpr const char* NEW_INDEX_NAME = "tabs.json.new";
constexpr const char* LOCK_NAME      = "lock";
constexpr const char* PROJECT_NAME   = "project.3mf";
constexpr const char* GCODE_ENDING   = ".gcode";
constexpr const char* FOLDER_PREFIX  = "tab-";
constexpr const char* DAMAGED_NAME   = "tabs.json.damaged";
constexpr int         MOST_DAMAGED   = 50;
// Virus scanners and backups only hold a file for a moment.
constexpr int         READ_TRIES     = 4;
constexpr auto        READ_AGAIN_AFTER = std::chrono::milliseconds(150);

bool read_whole(const fs::path& path, std::string& text)
{
    for (int attempt = 1;; ++attempt) {
        boost::nowide::ifstream file(path.string(), std::ios::binary);
        if (file) {
            text.assign(std::istreambuf_iterator<char>(file), {});
            if (!file.bad())
                return true;
        }
        if (attempt == READ_TRIES)
            return false;
        std::this_thread::sleep_for(READ_AGAIN_AFTER);
    }
}

// 0 for anything that isn't one of our folders, so cleaning never touches it.
int tab_of_folder(const fs::path& folder)
{
    const std::string name   = folder.filename().string();
    const std::string prefix = FOLDER_PREFIX;
    if (name.compare(0, prefix.size(), prefix) != 0)
        return ProjectTabs::NO_TAB;
    const std::string digits = name.substr(prefix.size());
    constexpr std::size_t MAX_DIGITS = 9; // still fits an int
    if (digits.empty() || digits.size() > MAX_DIGITS || !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        return ProjectTabs::NO_TAB;
    return std::stoi(digits);
}

void remove_quietly(const fs::path& path)
{
    boost::system::error_code ec;
    fs::remove_all(path, ec);
    if (ec)
        BOOST_LOG_TRIVIAL(warning) << "Project tabs: couldn't delete " << path.string() << ": " << ec.message();
}

} // namespace

ProjectTabStore::ProjectTabStore(const fs::path& root) : m_root(root)
{
    try {
        fs::create_directories(root);
        const fs::path lock_path = root / LOCK_NAME;
        boost::nowide::ofstream(lock_path.string(), std::ios::app).close(); // file_lock needs the file to exist
        m_lock     = std::make_unique<boost::interprocess::file_lock>(lock_path.c_str());
        m_is_first = m_lock->try_lock();
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Project tabs: can't use " << root.string() << ": " << ex.what();
    }
    if (!m_is_first) {
        m_lock.reset();
        m_root = fs::temp_directory_path() / fs::unique_path("maelstrom-tabs-%%%%%%%%");
    }
}

ProjectTabStore::~ProjectTabStore()
{
    if (!m_is_first)
        remove_quietly(m_root);
}

fs::path ProjectTabStore::folder(int tab) const { return m_root / (FOLDER_PREFIX + std::to_string(tab)); }

fs::path ProjectTabStore::project_file(const fs::path& folder) { return folder / PROJECT_NAME; }

bool ProjectTabStore::is_project_file(const fs::path& file)
{
    return file.filename() == PROJECT_NAME && tab_of_folder(file.parent_path()) != ProjectTabs::NO_TAB;
}

std::vector<int> ProjectTabStore::stored_projects() const
{
    std::vector<int>          found;
    boost::system::error_code ec, file_ec;
    for (fs::directory_iterator it(m_root, ec), end; !ec && it != end; it.increment(ec))
        if (const int id = tab_of_folder(it->path()); id != ProjectTabs::NO_TAB && fs::exists(project_file(it->path()), file_ec))
            found.push_back(id);
    std::sort(found.begin(), found.end());
    return found;
}

bool ProjectTabStore::set_list_aside()
{
    boost::system::error_code ec;
    fs::path                  target = m_root / DAMAGED_NAME;
    for (int number = 2; fs::exists(target, ec) && number <= MOST_DAMAGED; ++number)
        target = m_root / (DAMAGED_NAME + ("." + std::to_string(number)));
    const std::error_code failed = rename_file((m_root / INDEX_NAME).string(), target.string());
    if (failed)
        BOOST_LOG_TRIVIAL(error) << "Project tabs: the damaged list can't be moved: " << failed.message();
    m_unread_list = bool(failed);
    return !failed;
}

bool ProjectTabStore::save(const ProjectTabs& tabs, std::string& error)
{
    if (m_unread_list && !set_list_aside()) {
        error = "the old list is still in use by another program";
        return false;
    }
    const fs::path fresh = m_root / NEW_INDEX_NAME;
    try {
        fs::create_directories(m_root);
        // Names can come from files with broken encodings, which must not cost him the whole list.
        const std::string text = tabs.to_json().dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
        boost::nowide::ofstream file(fresh.string(), std::ios::binary | std::ios::trunc);
        file << text;
        file.close();
        if (!file || !flush_to_disk(fresh.string())) {
            error = "couldn't write " + fresh.string();
            return false;
        }
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
    // Swapped in whole, so a power cut leaves the old list rather than half a one.
    if (const std::error_code ec = rename_file(fresh.string(), (m_root / INDEX_NAME).string())) {
        error = ec.message();
        return false;
    }
    return true;
}

bool ProjectTabStore::load(ProjectTabs& tabs)
{
    const std::vector<int>    projects = stored_projects();
    boost::system::error_code index_ec;
    const bool                has_list = fs::status(m_root / INDEX_NAME, index_ec).type() != fs::file_not_found;
    if (!has_list && projects.empty())
        return false;

    ProjectTabs loaded;
    std::string text;
    bool        damaged = true;
    if (has_list && read_whole(m_root / INDEX_NAME, text))
        loaded.from_json(nlohmann::json::parse(text, nullptr, false), &damaged);
    if (damaged) {
        BOOST_LOG_TRIVIAL(error) << "Project tabs: " << INDEX_NAME << (has_list ? " is damaged" : " is gone") << ", " << projects.size()
                                 << " projects are still in their folders";
        if (has_list)
            set_list_aside();
        // Without the list nothing in it is stored, and the plate then needs an id no folder has.
        if (std::none_of(loaded.all().begin(), loaded.all().end(), [](const ProjectTab& tab) { return tab.has_snapshot; })) {
            const int stand_in = loaded.active_id();
            loaded.reserve_ids(projects.empty() ? 0 : projects.back());
            loaded.set_active(loaded.add({}));
            loaded.remove(stand_in);
        }
        for (const int id : projects)
            if (loaded.find(id) == nullptr)
                loaded.add_recovered(id, "Recovered project " + std::to_string(id));
    }
    bool any = false;
    for (const ProjectTab& tab : loaded.all()) {
        boost::system::error_code ec;
        const fs::path            needed = tab.kind == ProjectTabKind::Preview ? fs::path(tab.file) : project_file(folder(tab.id));
        const bool                stored = tab.has_snapshot && fs::exists(needed, ec);
        if (tab.has_snapshot && !stored)
            BOOST_LOG_TRIVIAL(warning) << "Project tabs: " << needed.string() << " is gone";
        loaded.find(tab.id)->has_snapshot = stored;
        any |= stored;
    }
    if (!any)
        return false;
    loaded.drop_lost();
    tabs = std::move(loaded);
    return true;
}

void ProjectTabStore::clean(const ProjectTabs& tabs) const
{
    boost::system::error_code ec;
    for (fs::directory_iterator it(m_root, ec), end; !ec && it != end; it.increment(ec)) {
        const int id = tab_of_folder(it->path());
        if (id == ProjectTabs::NO_TAB)
            continue;
        const ProjectTab* tab = tabs.find(id);
        if (tab == nullptr) {
            remove_quietly(it->path());
            continue;
        }
        // The active tab's plates still read and write their G-code in here.
        if (id == tabs.active_id())
            continue;
        boost::system::error_code files_ec;
        for (fs::directory_iterator file(it->path(), files_ec); !files_ec && file != end; file.increment(files_ec)) {
            const std::string name = file->path().filename().string();
            if (file->path().extension() == GCODE_ENDING &&
                std::none_of(tab->sliced.begin(), tab->sliced.end(), [&name](const SlicedPlate& plate) { return plate.gcode == name; }))
                remove_quietly(file->path());
        }
    }
}

bool move_file(const fs::path& from, const fs::path& to, std::string& error)
{
    boost::system::error_code ec;
    if (fs::equivalent(from, to, ec))
        return true;
    ec.clear();
    fs::rename(from, to, ec);
    if (!ec)
        return true;
    ec.clear();
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    remove_quietly(from);
    return true;
}

}} // namespace Slic3r::GUI
