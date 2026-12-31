#ifndef slic3r_ProjectTabStore_hpp_
#define slic3r_ProjectTabStore_hpp_

#include "ProjectTabs.hpp"

#include <memory>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>
#include <boost/interprocess/sync/file_lock.hpp>

namespace Slic3r { namespace GUI {

// The folder sleeping tabs live in: tabs.json and one folder per tab with its project and G-code.
// A second Maelstrom window can't share it, two would overwrite each other's tabs, so that one
// keeps its tabs in a temporary folder and they end with it.
class ProjectTabStore
{
public:
    explicit ProjectTabStore(const boost::filesystem::path& root);
    ~ProjectTabStore();

    ProjectTabStore(const ProjectTabStore&)            = delete;
    ProjectTabStore& operator=(const ProjectTabStore&) = delete;

    bool keeps_tabs() const { return m_is_first; } // until the next start

    boost::filesystem::path folder(int tab) const;
    static boost::filesystem::path project_file(const boost::filesystem::path& folder);
    static bool is_project_file(const boost::filesystem::path& file); // of any window's tabs

    bool save(const ProjectTabs& tabs, std::string& error);
    // The tabs of the last session, without the sleeping ones whose files are gone. The active one
    // may have nothing stored. False when nothing can be brought back.
    // When the list is damaged or missing, the projects still in their folders come back without it.
    bool load(ProjectTabs& tabs);
    // Deletes the folders of tabs that are no longer open and G-code their last slice replaced.
    void clean(const ProjectTabs& tabs) const;

private:
    std::vector<int> stored_projects() const; // the tabs that have a project in their folder
    // Moves a list that can't be read out of the way. False when it is locked.
    bool             set_list_aside();

    boost::filesystem::path                        m_root;
    std::unique_ptr<boost::interprocess::file_lock> m_lock;
    bool                                           m_is_first = false;
    bool                                           m_unread_list = false; // still there, so it must not be written over
};

// Renames, or copies when the two are on different drives.
bool move_file(const boost::filesystem::path& from, const boost::filesystem::path& to, std::string& error);

}} // namespace Slic3r::GUI

#endif // slic3r_ProjectTabStore_hpp_
