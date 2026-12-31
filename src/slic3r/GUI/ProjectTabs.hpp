#ifndef slic3r_ProjectTabs_hpp_
#define slic3r_ProjectTabs_hpp_

#include <cstddef>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "ProjectFile.hpp"

namespace Slic3r { namespace GUI {

// What a tab shows when it is opened again.
enum class ProjectTabKind {
    Project, // a project he can edit
    Preview, // a G-code or .gcode.3mf he only looks at, reopened from its own file
};

// The G-code of a plate that was sliced when its tab went to sleep.
struct SlicedPlate
{
    int         plate = 0;
    std::string gcode; // file name inside the tab's folder
};

struct ProjectTab
{
    int            id = 0;
    std::string    name;
    std::string    file; // where he saved or opened it, empty for an untitled project
    FileStamp      file_stamp; // how that file looked then
    std::string    content; // its first object, which tells two untitled projects apart
    ProjectTabKind kind         = ProjectTabKind::Project;
    bool           unsaved      = false;
    bool           has_snapshot = false; // false for an empty plate, which has nothing to bring back
    bool           snapshot_outdated = false; // he saved or opened `file` since, so that one is newer
    bool           in_preview   = false;
    int            plate        = 0;
    std::vector<SlicedPlate> sliced;

    const std::string& label() const { return file.empty() && !content.empty() ? content : name; }
};

// Whether his file is what a tab comes back with, and not the copy stored for it.
bool wakes_from_file(const ProjectTab& tab, bool file_exists);

// What opening a file from the list or from Explorer came to.
enum class TabRoom {
    Shown,   // it was open already
    Made,    // there is an empty plate to load it onto
    Refused, // the open project has to stay, and he was told why
};

// What closing the window does about the open project.
enum class CloseStep {
    Ask,       // the usual way
    Stay,      // another one is just being opened, so not now
    LeaveTabs, // the same, but Windows doesn't wait. The list on disk is right as it is
};
CloseStep close_step(bool is_opening, bool can_stay);

// The projects open side by side, in the order their tabs are shown. Only the active one is
// loaded in the Plater, the others sleep on disk (ProjectTabStore). There is always an active tab.
class ProjectTabs
{
public:
    static constexpr int NO_TAB = 0;

    ProjectTabs(); // one untitled tab

    const std::vector<ProjectTab>& all() const { return m_tabs; }
    std::size_t       size() const { return m_tabs.size(); }
    int               active_id() const { return m_active; }
    ProjectTab&       active();
    const ProjectTab* find(int id) const;
    ProjectTab*       find(int id);
    // The tab a project is open in, else NO_TAB. Of several, the one that has the file as it looks now.
    int               find_file(const std::string& file, const FileStamp& now = {}) const;

    // Goes to the right of the active tab, like a browser's. Doesn't switch to it.
    int  add(const std::string& name);
    bool set_active(int id);
    // Drops a sleeping tab. The active one has to hand over first (after_closing_active).
    bool remove(int id);
    int  after_closing_active() const; // its right neighbour, else the left one, NO_TAB when it is the only one
    int  neighbour(int step) const;    // wraps around

    // The active tab is always written. After a crash its project may come back from OrcaSlicer's
    // own backup, which then has to find its place in the row again.
    nlohmann::json to_json() const;
    // False, with nothing changed, when the file isn't ours or no tab in it can be brought back. Single tabs that can't be
    // read are left out. `damaged` tells whether anything was missing or wrong.
    bool from_json(const nlohmann::json& saved, bool* damaged = nullptr);
    // For a tab whose folder is there but not its place in the list. Goes to the end.
    void add_recovered(int id, const std::string& name);
    // Ids up to this one belong to folders on disk. A new tab would store itself over one of them.
    void reserve_ids(int highest);
    // Drops the sleeping tabs nothing is stored of.
    void drop_lost();

private:
    std::size_t index_of(int id) const;

    std::vector<ProjectTab> m_tabs;
    int                     m_active  = NO_TAB;
    int                     m_next_id = NO_TAB + 1;
};

}} // namespace Slic3r::GUI

#endif // slic3r_ProjectTabs_hpp_
