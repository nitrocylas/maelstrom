#include "ProjectTabSwitcher.hpp"

#include "GLCanvas3D.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "Notebook.hpp"
#include "MsgDialog.hpp"
#include "Plater.hpp"
#include "ProjectTabBar.hpp"
#include "format.hpp"

#include "libslic3r/Model.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <wx/utils.h>

namespace Slic3r { namespace GUI {

namespace {

constexpr const char* TABS_FOLDER = "tabs";

long long milliseconds_since(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}

} // namespace

ProjectTabSwitcher::ProjectTabSwitcher(Plater& plater, ProjectTabBar& bar)
    : m_plater(plater), m_bar(bar), m_store(boost::filesystem::path(data_dir()) / TABS_FOLDER)
{
    m_bar.on_select = [this](int id) { switch_to(id); };
    m_bar.on_close  = [this](int id) { close(id); };
    m_bar.on_new    = [this] { open_new(); };
}

ProjectTabSwitcher::~ProjectTabSwitcher()
{
    m_bar.on_select = nullptr;
    m_bar.on_close  = nullptr;
    m_bar.on_new    = nullptr;
}

void ProjectTabSwitcher::restore(bool recovered, const std::string& tab_copy)
{
    if (m_busy)
        return;
    ProjectTabs last;
    if (m_store.load(last)) {
        const bool plate_in_use = recovered || !m_plater.is_empty_project() || m_plater.only_gcode_mode() || m_plater.using_exported_file();
        m_tabs                  = std::move(last);
        if (!recovered && !m_tabs.active().has_snapshot) {
            // Crashed before it was ever stored, and he didn't want the crash backup.
            const int lost = m_tabs.active_id();
            m_tabs.set_active(m_tabs.after_closing_active());
            m_tabs.remove(lost);
        }
        if (!plate_in_use) {
            m_busy = true;
            ScopeGuard done([this] { m_busy = false; });
            resume(m_tabs.active_id(), ProjectTabs::NO_TAB);
        } else if (!recovered)
            // Opened from Explorer: his last tabs stay, this one is new.
            m_tabs.set_active(m_tabs.add({}));
        // A recovered project is newer than what its tab stored, so it simply takes that tab's place.
        if (recovered && !tab_copy.empty()) {
            for (const ProjectTab& tab : m_tabs.all())
                if (ProjectTabStore::project_file(m_store.folder(tab.id)).lexically_normal() == boost::filesystem::path(tab_copy).lexically_normal()) {
                    m_tabs.set_active(tab.id);
                    m_plater.name_project_after(tab);
                    m_tabs.drop_lost(); // the empty one that stood in for it
                    break;
                }
        }
    }
    m_store.clean(m_tabs);
    refresh();
    save();
}

bool ProjectTabSwitcher::can_leave() const
{
    if (m_busy || m_plater.is_loading_project())
        return false;
    if (m_plater.get_view3D_canvas3D()->get_gizmos_manager().is_in_editing_mode(true))
        return false; // it has told him to finish that first
    if (m_plater.is_background_process_slicing()) {
        show_info(&m_plater, _L("This project is still being sliced. Wait for it to finish or cancel it, then switch tabs."), _L("Project tabs"));
        return false;
    }
    return true;
}

bool ProjectTabSwitcher::suspend_active()
{
    m_plater.SetFocus(); // a setting he is still typing is only taken over when its field loses the focus
    const auto  start = std::chrono::steady_clock::now();
    ProjectTab& tab   = m_tabs.active();
    ProjectTab  before = tab;
    std::string error;
    if (!m_plater.suspend_project(tab, m_store.folder(tab.id), error)) {
        tab = std::move(before);
        show_error(&m_plater, format_wxstr(_L("This project couldn't be put aside, so it stays open.\n%1%"), from_u8(error)));
        return false;
    }
    BOOST_LOG_TRIVIAL(info) << "Project tabs: tab " << tab.id << " stored in " << milliseconds_since(start) << " ms";
    return true;
}

// The plate belongs to nobody here: what was on it is stored or given up.
void ProjectTabSwitcher::resume(int id, int fallback)
{
    const auto start = std::chrono::steady_clock::now();
    m_tabs.set_active(id);
    if (m_plater.resume_project(m_tabs.active(), m_store.folder(id))) {
        BOOST_LOG_TRIVIAL(info) << "Project tabs: tab " << id << " opened in " << milliseconds_since(start) << " ms";
        return;
    }
    BOOST_LOG_TRIVIAL(error) << "Project tabs: tab " << id << " couldn't be opened";
    show_error(&m_plater, _L("That project couldn't be opened again. Its tab stays, and so do its files."));
    if (fallback != ProjectTabs::NO_TAB && m_tabs.set_active(fallback) && m_plater.resume_project(m_tabs.active(), m_store.folder(fallback)))
        return;
    m_tabs.set_active(m_tabs.add({}));
    m_plater.resume_project(m_tabs.active(), m_store.folder(m_tabs.active_id()));
}

void ProjectTabSwitcher::switch_to(int id)
{
    if (id == m_tabs.active_id()) {
        show_active();
        return;
    }
    if (m_tabs.find(id) == nullptr || !can_leave())
        return;
    m_busy = true;
    ScopeGuard done([this] { m_busy = false; });
    wxBusyCursor wait;

    if (!suspend_active())
        return;
    save(); // before anything is freed, a crash while loading then costs nothing
    resume(id, m_tabs.active_id());
    release_spare_memory(); // what the project put aside left behind
    refresh();
    save();
}

// From Fleet or Device his open project's own tab is the way back to it; it was a dead click before.
void ProjectTabSwitcher::show_active()
{
    MainFrame* frame = wxGetApp().mainframe;
    if (frame == nullptr || frame->m_tabpanel == nullptr)
        return;
    const wxString page = frame->m_tabpanel->GetSelectedPageName();
    if (page == TAB_ID_PREPARE || page == TAB_ID_PREVIEW)
        return; // already looking at it
    frame->select_tab(m_tabs.active().kind == ProjectTabKind::Preview ? wxString(TAB_ID_PREVIEW) : wxString(TAB_ID_PREPARE));
}

void ProjectTabSwitcher::open_new()
{
    if (!can_leave())
        return;
    const int id = m_tabs.add(into_u8(_L("Untitled")));
    switch_to(id);
    if (m_tabs.active_id() != id) {
        m_tabs.remove(id); // the open project couldn't be put aside
        refresh();
    }
}

TabRoom ProjectTabSwitcher::show_or_make_room(const std::string& file)
{
    if (m_busy || m_plater.is_loading_project()) {
        show_info(&m_plater, _L("Another project is still being opened. Wait for it, then try again."), _L("Project tabs"));
        return TabRoom::Refused;
    }
    refresh();
    const boost::filesystem::path path(file);
    const int                     open_in = m_tabs.find_file(file, FileStamp::of(path));
    int                           outdated = ProjectTabs::NO_TAB;
    if (open_in != ProjectTabs::NO_TAB) {
        const ProjectTab& tab = *m_tabs.find(open_in);
        if (change_since(path, tab.file_stamp) == FileChange::None) {
            switch_to(open_in);
            return m_tabs.active_id() == open_in ? TabRoom::Shown : TabRoom::Refused;
        }
        // The file was rebuilt since, and the new one is what he wants to see. The old one only
        // keeps its tab if he changed something in it.
        if (!tab.unsaved) {
            if (open_in == m_tabs.active_id())
                return TabRoom::Made; // loaded again in its place
            outdated = open_in;
        }
    }
    if (!m_plater.is_empty_project()) {
        const int left = m_tabs.active_id();
        open_new();
        if (m_tabs.active_id() == left)
            return TabRoom::Refused; // loading it now would replace the open project
        // The empty tab still has the changed settings of the one he left. That one kept them, so opening the
        // file needn't ask what to do with them. A G-code preview keeps no settings.
        const ProjectTab* kept = m_tabs.find(left);
        if (kept != nullptr && kept->has_snapshot && kept->kind != ProjectTabKind::Preview &&
            wxGetApp().has_current_preset_changes())
            wxGetApp().discard_current_preset_changes();
    }
    if (outdated != ProjectTabs::NO_TAB && m_tabs.remove(outdated)) {
        refresh();
        save();
        m_store.clean(m_tabs);
    }
    return TabRoom::Made;
}

void ProjectTabSwitcher::step(int step) { switch_to(m_tabs.neighbour(step)); }

void ProjectTabSwitcher::close(int id)
{
    const ProjectTab* tab = m_tabs.find(id);
    if (tab == nullptr || m_busy)
        return;
    if (id != m_tabs.active_id()) {
        if (!tab->unsaved) {
            m_tabs.remove(id);
            refresh();
            save();
            m_store.clean(m_tabs);
            return;
        }
        // He should see what he is asked about, and saving needs it open anyway.
        switch_to(id);
        if (m_tabs.active_id() != id)
            return;
    }
    if (!can_leave())
        return;
    auto check_presets = [](bool saved) {
        return saved || wxGetApp().check_and_save_current_preset_changes(_L("Close project"), _L("Some presets are modified."));
    };
    if (m_plater.close_with_confirm(check_presets) == wxID_CANCEL)
        return;

    m_busy = true;
    ScopeGuard   done([this] { m_busy = false; });
    wxBusyCursor wait;
    int next = m_tabs.after_closing_active();
    if (next == ProjectTabs::NO_TAB)
        next = m_tabs.add({}); // the last tab leaves an empty plate behind
    resume(next, ProjectTabs::NO_TAB);
    m_tabs.remove(id);
    refresh();
    save();
    m_store.clean(m_tabs);
}

void ProjectTabSwitcher::refresh()
{
    ProjectTab& open = m_tabs.active();
    if (!m_busy) {
        open.name    = into_u8(m_plater.get_project_name());
        open.file    = into_u8(m_plater.get_project_filename(".3mf"));
        open.file_stamp = m_plater.project_file_stamp();
        open.content = m_plater.is_empty_project() ? std::string() : m_plater.model().objects.front()->name;
        open.unsaved = !m_plater.is_empty_project() && (m_plater.is_project_dirty() || !m_plater.up_to_date(false, false));
    }

    std::vector<ProjectTabBar::Item> items;
    for (const ProjectTab& tab : m_tabs.all()) {
        const wxString name = tab.label().empty() ? _L("Untitled") : from_u8(tab.label());
        items.push_back({tab.id, name, tab.file.empty() ? name : from_u8(tab.file), tab.unsaved});
    }
    m_bar.set_tabs(std::move(items), m_tabs.active_id());
}

void ProjectTabSwitcher::file_is_newer()
{
    ProjectTab& open = m_tabs.active();
    if (m_busy || !open.has_snapshot)
        return;
    refresh();
    open.kind              = ProjectTabKind::Project;
    open.unsaved           = false;
    open.in_preview        = false;
    open.snapshot_outdated = true;
    save();
}

bool ProjectTabSwitcher::store_all()
{
    if (m_tabs.size() < 2 || !m_store.keeps_tabs() || m_busy || m_plater.is_loading_project())
        return false;
    if (!suspend_active())
        return false;
    std::string error;
    if (!m_store.save(m_tabs, error)) {
        BOOST_LOG_TRIVIAL(error) << "Project tabs: " << error;
        return false;
    }
    // Stored now, so the crash backup would only offer him the same project twice.
    m_plater.model().set_backup_path("");
    m_plater.up_to_date(true, false);
    m_plater.up_to_date(true, true);
    return true;
}

bool ProjectTabSwitcher::may_lose_others() const
{
    const bool any_unsaved = std::any_of(m_tabs.all().begin(), m_tabs.all().end(),
                                         [this](const ProjectTab& tab) { return tab.unsaved && tab.id != m_tabs.active_id(); });
    if (m_store.keeps_tabs() || !any_unsaved)
        return true;
    MessageDialog ask(&m_plater, _L("Other project tabs in this window have unsaved changes. Only the first Maelstrom window keeps its tabs, so they would be lost.\nClose anyway?"),
                      _L("Project tabs"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
    return ask.ShowModal() == wxID_YES;
}

void ProjectTabSwitcher::drop_open()
{
    if (m_busy)
        return; // the active tab is the one being opened, and its folder may hold the only copy
    const int open = m_tabs.active_id();
    const int next = m_tabs.after_closing_active();
    if (next == ProjectTabs::NO_TAB)
        m_tabs = ProjectTabs();
    else {
        m_tabs.set_active(next);
        m_tabs.remove(open);
    }
    save();
    m_store.clean(m_tabs);
}

void ProjectTabSwitcher::save()
{
    std::string error;
    if (!m_store.save(m_tabs, error))
        BOOST_LOG_TRIVIAL(error) << "Project tabs: the list couldn't be saved: " << error;
}

}} // namespace Slic3r::GUI
