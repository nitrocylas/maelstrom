#ifndef slic3r_ProjectTabSwitcher_hpp_
#define slic3r_ProjectTabSwitcher_hpp_

#include "ProjectTabs.hpp"
#include "ProjectTabStore.hpp"

#include <string>

namespace Slic3r { namespace GUI {

class Plater;
class ProjectTabBar;

// Several projects open at once, one of them loaded. Going to another tab stores the open project
// on disk and frees it, so ten open tabs cost about as much memory as one. Jobs already sent
// to a printer don't care, Fleet works from its own copy.
class ProjectTabSwitcher
{
public:
    ProjectTabSwitcher(Plater& plater, ProjectTabBar& bar);
    ~ProjectTabSwitcher();

    ProjectTabSwitcher(const ProjectTabSwitcher&)            = delete;
    ProjectTabSwitcher& operator=(const ProjectTabSwitcher&) = delete;

    // Once at startup. With a project on the plate already, recovered after a crash or opened
    // from Explorer, that one stays the active tab.
    // tab_copy is the stored project a recovered one was woken from, if it was.
    void restore(bool recovered, const std::string& tab_copy);

    void open_new();
    // For a project file he opens while another project is on the plate. It may only be loaded when this says Made.
    TabRoom show_or_make_room(const std::string& file);
    void switch_to(int id);
    void close(int id);
    void close_active() { close(m_tabs.active_id()); }
    void step(int step);

    // The name or the unsaved mark of the open project changed.
    void refresh();
    // The open project was saved to its file or opened from it. After a crash the older copy in the tab's folder
    // would come back otherwise.
    void file_is_newer();
    // Going from one project to another right now. What is on the plate belongs to neither.
    bool is_busy() const { return m_busy; }
    int  open_tab() const { return m_tabs.active_id(); }
    // Stores every tab for the next start. False when there is just one, or it couldn't be stored:
    // the open project then has to be saved or given up the usual way.
    bool store_all();
    // Before closing: sleeping tabs a second window can't keep may have unsaved work. False when he
    // would rather stay.
    bool may_lose_others() const;
    // The open project was saved or given up, only the sleeping tabs come back at the next start.
    void drop_open();

private:
    void show_active();
    bool can_leave() const; // tells him when it can't
    bool suspend_active();
    void resume(int id, int fallback);
    void save();

    Plater&         m_plater;
    ProjectTabBar&  m_bar;
    ProjectTabStore m_store;
    ProjectTabs     m_tabs;
    bool            m_busy = false; // loading pumps events, another click must not start a second switch
};

}} // namespace Slic3r::GUI

#endif // slic3r_ProjectTabSwitcher_hpp_
