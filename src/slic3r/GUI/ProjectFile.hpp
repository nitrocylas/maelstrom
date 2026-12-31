#ifndef slic3r_ProjectFile_hpp_
#define slic3r_ProjectFile_hpp_

#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>

namespace Slic3r { namespace GUI {

// What a project file looked like when it was opened or saved here. His models are also rebuilt by other programs
// while they are open, and saving must not put the old one back over the new one.
struct FileStamp
{
    long long written = 0; // in the ticks of the file system, seconds would miss a quick second save
    long long size    = -1;
    bool      saved_here = false; // he saved this project to it, so it isn't only a file he opened

    bool known() const { return size >= 0; }
    bool operator==(const FileStamp& other) const { return written == other.written && size == other.size; }
    bool operator!=(const FileStamp& other) const { return !(*this == other); }

    static FileStamp of(const boost::filesystem::path& file); // not known() when there is no such file
    static FileStamp of_saved(const boost::filesystem::path& file); // right after saving the project to it
};

enum class FileChange {
    None,    // as it was, or gone, so there is nothing to lose
    Changed,
    Unsure,  // there is a file, but nobody noted what it looked like
};

FileChange change_since(const boost::filesystem::path& file, const FileStamp& stamp);

// What he has to be asked before a project is saved over its file. He lost models to a save he never noticed,
// so a file he only opened is never replaced without one.
enum class SaveQuestion {
    None,         // no file there, or the one he saved himself
    OnlyOpened,
    Changed,      // by another program
    MaybeChanged,
};

SaveQuestion question_before_saving(const boost::filesystem::path& file, const FileStamp& stamp);

// "cover.3mf" -> "cover (2).3mf", or the next number that is free.
boost::filesystem::path free_name_beside(const boost::filesystem::path& file);

// For a project put together from several files. It mustn't be named after one of them: saving would then
// write the others into it.
std::string name_for_several(const std::vector<std::string>& file_names);

}} // namespace Slic3r::GUI

#endif // slic3r_ProjectFile_hpp_
