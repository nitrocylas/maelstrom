#include "PhoneFiles.hpp"

#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <wx/stdpaths.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace fs = boost::filesystem;

namespace Slic3r::GUI::Phone {

using nlohmann::json;

namespace {

constexpr std::size_t MAX_FOUND = 60;
constexpr int         MAX_DEPTH = 6;
// Documents can hold a whole game library. The phone is waiting.
constexpr auto        SEARCH_LIMIT = std::chrono::seconds(6);

std::string text_of(const fs::path& path) { return into_u8(from_path(path)); }

bool is_hidden(const fs::path& path)
{
    const std::string name = path.filename().string();
    return name.empty() || name[0] == '.' || name[0] == '$';
}

json file_json(const fs::path& file)
{
    boost::system::error_code failed;
    const std::time_t         changed = fs::last_write_time(file, failed);
    const std::uintmax_t      size    = fs::file_size(file, failed);
    return json{{"name", text_of(file.filename())},
                {"path", text_of(file)},
                {"folder", text_of(file.parent_path().filename())},
                {"changed", std::int64_t(changed)},
                {"size", failed ? 0 : size}};
}

void newest_first(std::vector<json>& files)
{
    std::sort(files.begin(), files.end(), [](const json& a, const json& b) { return a["changed"].get<std::int64_t>() > b["changed"].get<std::int64_t>(); });
}

} // namespace

bool is_project_file(const fs::path& file)
{
    const std::string name = boost::algorithm::to_lower_copy(file.filename().string());
    return boost::algorithm::ends_with(name, ".3mf") && !boost::algorithm::ends_with(name, ".gcode.3mf");
}

std::vector<fs::path> PhoneFiles::usual_folders()
{
    const wxStandardPaths& paths = wxStandardPaths::Get();
    std::vector<fs::path>  folders;
    for (const wxStandardPaths::Dir dir : {wxStandardPaths::Dir_Desktop, wxStandardPaths::Dir_Downloads, wxStandardPaths::Dir_Documents}) {
        boost::system::error_code failed;
        const fs::path            folder = into_path(paths.GetUserDir(dir));
        if (!folder.empty() && fs::is_directory(folder, failed))
            folders.push_back(folder);
    }
    return folders;
}

// Resolved first, so neither ".." nor a link in one of the folders leads out of them.
bool PhoneFiles::is_inside(const fs::path& path) const
{
    boost::system::error_code failed;
    const fs::path            real = fs::canonical(path, failed);
    if (failed)
        return false;
    return std::any_of(m_folders.begin(), m_folders.end(), [&real](const fs::path& folder) {
        boost::system::error_code missing;
        const fs::path            root = fs::canonical(folder, missing);
        if (missing)
            return false;
        const auto [in_root, in_real] = std::mismatch(root.begin(), root.end(), real.begin(), real.end());
        return in_root == root.end();
    });
}

json PhoneFiles::list(const std::string& folder) const
{
    json folders = json::array();
    if (folder.empty()) {
        for (const fs::path& root : m_folders)
            folders.push_back(json{{"name", text_of(root.filename())}, {"path", text_of(root)}});
        return json{{"path", ""}, {"up", nullptr}, {"folders", std::move(folders)}, {"files", json::array()}};
    }

    const fs::path            path = into_path(from_u8(folder));
    boost::system::error_code failed;
    if (!is_inside(path) || !fs::is_directory(path, failed))
        throw std::invalid_argument("That folder can't be opened from the phone.");

    std::vector<fs::path> inside;
    std::vector<json>     files;
    for (fs::directory_iterator it(path, failed), end; !failed && it != end; it.increment(failed)) {
        boost::system::error_code unreadable;
        if (is_hidden(it->path()))
            continue;
        if (fs::is_directory(it->path(), unreadable))
            inside.push_back(it->path());
        else if (is_project_file(it->path()))
            files.push_back(file_json(it->path()));
    }
    std::sort(inside.begin(), inside.end(), [](const fs::path& a, const fs::path& b) {
        return boost::algorithm::to_lower_copy(a.filename().wstring()) < boost::algorithm::to_lower_copy(b.filename().wstring());
    });
    for (const fs::path& sub : inside)
        folders.push_back(json{{"name", text_of(sub.filename())}, {"path", text_of(sub)}});
    newest_first(files);
    const bool is_root = std::find(m_folders.begin(), m_folders.end(), path) != m_folders.end();
    return json{{"path", folder}, {"up", is_root ? std::string() : text_of(path.parent_path())}, {"folders", std::move(folders)}, {"files", files}};
}

json PhoneFiles::find(const std::string& words) const
{
    std::vector<std::string> wanted;
    const std::string        lower = boost::algorithm::to_lower_copy(boost::algorithm::trim_copy(words));
    boost::algorithm::split(wanted, lower, boost::algorithm::is_space(), boost::algorithm::token_compress_on);
    wanted.erase(std::remove(wanted.begin(), wanted.end(), std::string()), wanted.end());
    std::vector<json> files;
    if (wanted.empty())
        return json{{"files", files}, {"more", false}};

    const auto end_at = std::chrono::steady_clock::now() + SEARCH_LIMIT;
    bool       stopped = false;
    for (const fs::path& root : m_folders) {
        boost::system::error_code            failed;
        fs::recursive_directory_iterator     it(root, fs::directory_options::skip_permission_denied, failed), end;
        while (!failed && it != end && !stopped) {
            boost::system::error_code unreadable;
            const fs::path&           path = it->path();
            if (fs::is_directory(path, unreadable)) {
                if (is_hidden(path) || it.depth() >= MAX_DEPTH || fs::is_symlink(path, unreadable))
                    it.disable_recursion_pending();
            } else if (is_project_file(path)) {
                const std::string text = boost::algorithm::to_lower_copy(text_of(path.parent_path().filename()) + " " + text_of(path.filename()));
                if (std::all_of(wanted.begin(), wanted.end(), [&text](const std::string& word) { return text.find(word) != std::string::npos; }))
                    files.push_back(file_json(path));
            }
            it.increment(failed);
            stopped = std::chrono::steady_clock::now() > end_at;
        }
    }
    newest_first(files);
    const bool more = stopped || files.size() > MAX_FOUND;
    if (files.size() > MAX_FOUND)
        files.resize(MAX_FOUND);
    return json{{"files", files}, {"more", more}};
}

fs::path PhoneFiles::checked_file(const std::string& file, const std::vector<std::string>& recent) const
{
    const fs::path            path = into_path(from_u8(file));
    boost::system::error_code failed;
    if (!is_project_file(path))
        throw std::invalid_argument("Only project files (.3mf) can be opened from the phone.");
    if (std::find(recent.begin(), recent.end(), file) == recent.end() && !is_inside(path))
        throw std::invalid_argument("That file can't be opened from the phone.");
    if (!fs::is_regular_file(path, failed))
        throw std::invalid_argument("That file isn't there any more.");
    return path;
}

} // namespace Slic3r::GUI::Phone
