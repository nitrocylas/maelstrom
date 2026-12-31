#include "ProjectFile.hpp"

#include <filesystem>
#include <system_error>

#include <boost/filesystem/operations.hpp>

namespace Slic3r { namespace GUI {

namespace {

constexpr int         FIRST_COPY     = 2;
constexpr std::size_t MOST_IN_A_NAME = 2;

} // namespace

FileStamp FileStamp::of(const boost::filesystem::path& file)
{
    const std::filesystem::path path(file.native());
    std::error_code             written_error, size_error;
    const auto                  written = std::filesystem::last_write_time(path, written_error);
    const auto                  size    = std::filesystem::file_size(path, size_error);
    if (written_error || size_error)
        return {};
    return {static_cast<long long>(written.time_since_epoch().count()), static_cast<long long>(size)};
}

FileStamp FileStamp::of_saved(const boost::filesystem::path& file)
{
    FileStamp stamp  = of(file);
    stamp.saved_here = stamp.known();
    return stamp;
}

FileChange change_since(const boost::filesystem::path& file, const FileStamp& stamp)
{
    const FileStamp now = FileStamp::of(file);
    if (!now.known()) {
        // Gone is fine. There but unreadable right now is not.
        boost::system::error_code error;
        return boost::filesystem::exists(file, error) ? FileChange::Unsure : FileChange::None;
    }
    if (!stamp.known())
        return FileChange::Unsure;
    return now == stamp ? FileChange::None : FileChange::Changed;
}

SaveQuestion question_before_saving(const boost::filesystem::path& file, const FileStamp& stamp)
{
    switch (change_since(file, stamp)) {
    case FileChange::Changed: return SaveQuestion::Changed;
    case FileChange::Unsure: return SaveQuestion::MaybeChanged;
    case FileChange::None: break;
    }
    boost::system::error_code error;
    return stamp.saved_here || !boost::filesystem::exists(file, error) ? SaveQuestion::None : SaveQuestion::OnlyOpened;
}

boost::filesystem::path free_name_beside(const boost::filesystem::path& file)
{
    boost::filesystem::path   candidate;
    boost::system::error_code error;
    int                       number = FIRST_COPY;
    do {
        candidate = file.parent_path() / file.stem();
        candidate += " (" + std::to_string(number++) + ")";
        candidate += file.extension();
    } while (boost::filesystem::exists(candidate, error));
    return candidate;
}

std::string name_for_several(const std::vector<std::string>& file_names)
{
    std::string name;
    for (std::size_t i = 0; i < file_names.size() && i < MOST_IN_A_NAME; ++i)
        name += (i == 0 ? "" : " + ") + file_names[i].substr(0, file_names[i].find_last_of('.'));
    if (file_names.size() > MOST_IN_A_NAME)
        name += " + " + std::to_string(file_names.size() - MOST_IN_A_NAME) + " more";
    return name;
}

}} // namespace Slic3r::GUI
