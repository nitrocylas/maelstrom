#pragma once

#include <nlohmann/json_fwd.hpp>

#include <boost/filesystem/path.hpp>

#include <string>
#include <vector>

namespace Slic3r::GUI::Phone {

// The project files on this PC a phone may look at and print: those in a few folders and the ones he opened lately.
class PhoneFiles
{
public:
    explicit PhoneFiles(std::vector<boost::filesystem::path> folders) : m_folders(std::move(folders)) {}

    // Desktop, Documents and Downloads, as far as they are there.
    static std::vector<boost::filesystem::path> usual_folders();

    // What is in a folder: {"path", "up", "folders": [{"name","path"}], "files": [{"name","path","changed","size"}]}.
    // An empty path gives the folders to start from. Throws std::invalid_argument for one outside of them.
    nlohmann::json list(const std::string& folder) const;
    // Every file whose name or folder has all these words in it, newest first.
    nlohmann::json find(const std::string& words) const;

    // The file to open, or an exception that says why not. `recent` are the ones he opened himself, they may be anywhere.
    boost::filesystem::path checked_file(const std::string& file, const std::vector<std::string>& recent) const;

private:
    bool is_inside(const boost::filesystem::path& path) const;

    std::vector<boost::filesystem::path> m_folders;
};

bool is_project_file(const boost::filesystem::path& file); // .3mf, but not a sliced .gcode.3mf

} // namespace Slic3r::GUI::Phone
