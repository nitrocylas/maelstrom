#include "ProjectTabs.hpp"

#include <algorithm>
#include <set>
#include <utility>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr int         FILE_VERSION = 1;
constexpr const char* PREVIEW_KIND = "preview";
constexpr const char* PROJECT_KIND = "project";

// It is joined to the tab's folder and the file gets moved and deleted, so a name edited in the
// file must not lead out of there.
bool is_plain_file_name(const std::string& name)
{
    return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:") == std::string::npos;
}

json to_file_json(const ProjectTab& tab)
{
    json sliced = json::array();
    for (const SlicedPlate& plate : tab.sliced)
        sliced.push_back({{"plate", plate.plate}, {"gcode", plate.gcode}});
    return {{"id", tab.id},
            {"name", tab.name},
            {"file", tab.file},
            {"file_written", tab.file_stamp.written},
            {"file_size", tab.file_stamp.size},
            {"saved_here", tab.file_stamp.saved_here},
            {"content", tab.content},
            {"kind", tab.kind == ProjectTabKind::Preview ? PREVIEW_KIND : PROJECT_KIND},
            {"stored", tab.has_snapshot},
            {"outdated", tab.snapshot_outdated},
            {"unsaved", tab.unsaved},
            {"preview", tab.in_preview},
            {"plate", tab.plate},
            {"sliced", std::move(sliced)}};
}

ProjectTab from_file_json(const json& saved)
{
    ProjectTab tab;
    tab.id           = saved.at("id").get<int>();
    tab.name         = saved.at("name").get<std::string>();
    tab.file         = saved.value("file", std::string());
    tab.file_stamp   = {saved.value("file_written", FileStamp().written), saved.value("file_size", FileStamp().size), saved.value("saved_here", false)};
    tab.content      = saved.value("content", std::string());
    tab.kind         = saved.value("kind", std::string(PROJECT_KIND)) == PREVIEW_KIND ? ProjectTabKind::Preview : ProjectTabKind::Project;
    tab.unsaved      = saved.value("unsaved", false);
    tab.in_preview   = saved.value("preview", false);
    tab.plate        = std::max(0, saved.value("plate", 0));
    tab.has_snapshot = saved.value("stored", false);
    tab.snapshot_outdated = saved.value("outdated", false);
    for (const json& plate : saved.value("sliced", json::array())) {
        SlicedPlate sliced{plate.at("plate").get<int>(), plate.at("gcode").get<std::string>()};
        if (sliced.plate >= 0 && is_plain_file_name(sliced.gcode))
            tab.sliced.push_back(std::move(sliced));
    }
    return tab;
}

} // namespace

bool wakes_from_file(const ProjectTab& tab, bool file_exists)
{
    return tab.kind == ProjectTabKind::Project && tab.snapshot_outdated && !tab.file.empty() && file_exists;
}

CloseStep close_step(bool is_opening, bool can_stay)
{
    return !is_opening ? CloseStep::Ask : can_stay ? CloseStep::Stay : CloseStep::LeaveTabs;
}

ProjectTabs::ProjectTabs() { m_active = add({}); }

std::size_t ProjectTabs::index_of(int id) const
{
    return std::find_if(m_tabs.begin(), m_tabs.end(), [id](const ProjectTab& tab) { return tab.id == id; }) - m_tabs.begin();
}

int ProjectTabs::find_file(const std::string& file, const FileStamp& now) const
{
    // Explorer and the app's own dialogs don't write the same path the same way.
    const auto same_file = [&file](const ProjectTab& tab) {
        return !tab.file.empty() && boost::iequals(boost::filesystem::path(tab.file).lexically_normal().generic_string(),
                                                   boost::filesystem::path(file).lexically_normal().generic_string());
    };
    auto it = std::find_if(m_tabs.begin(), m_tabs.end(), [&](const ProjectTab& tab) { return same_file(tab) && tab.file_stamp == now; });
    if (it == m_tabs.end())
        it = std::find_if(m_tabs.begin(), m_tabs.end(), same_file);
    return it == m_tabs.end() ? NO_TAB : it->id;
}

const ProjectTab* ProjectTabs::find(int id) const
{
    const std::size_t index = index_of(id);
    return index < m_tabs.size() ? &m_tabs[index] : nullptr;
}

ProjectTab* ProjectTabs::find(int id) { return const_cast<ProjectTab*>(std::as_const(*this).find(id)); }

ProjectTab& ProjectTabs::active() { return m_tabs[index_of(m_active)]; }

int ProjectTabs::add(const std::string& name)
{
    ProjectTab tab;
    tab.id   = m_next_id++;
    tab.name = name;
    const std::size_t after = index_of(m_active);
    m_tabs.insert(after < m_tabs.size() ? m_tabs.begin() + after + 1 : m_tabs.end(), tab);
    return tab.id;
}

bool ProjectTabs::set_active(int id)
{
    if (find(id) == nullptr)
        return false;
    m_active = id;
    return true;
}

bool ProjectTabs::remove(int id)
{
    const std::size_t index = index_of(id);
    if (id == m_active || index == m_tabs.size())
        return false;
    m_tabs.erase(m_tabs.begin() + index);
    return true;
}

int ProjectTabs::after_closing_active() const
{
    if (m_tabs.size() < 2)
        return NO_TAB;
    const std::size_t index = index_of(m_active);
    return m_tabs[index + 1 < m_tabs.size() ? index + 1 : index - 1].id;
}

int ProjectTabs::neighbour(int step) const
{
    const int count = int(m_tabs.size());
    return m_tabs[((int(index_of(m_active)) + step) % count + count) % count].id;
}

json ProjectTabs::to_json() const
{
    json tabs = json::array();
    for (const ProjectTab& tab : m_tabs)
        if (tab.has_snapshot || tab.id == m_active)
            tabs.push_back(to_file_json(tab));
    return {{"version", FILE_VERSION}, {"active", m_active}, {"tabs", std::move(tabs)}};
}

bool ProjectTabs::from_json(const json& saved, bool* damaged)
{
    bool                    ignored = false;
    bool&                   is_damaged = damaged != nullptr ? *damaged : ignored;
    std::vector<ProjectTab> tabs;
    int                     active = NO_TAB;
    is_damaged = true;
    try {
        if (saved.at("version").get<int>() != FILE_VERSION || !saved.at("tabs").is_array())
            return false;
        active = saved.value("active", NO_TAB);
    } catch (const json::exception&) {
        return false;
    }
    is_damaged = false;
    std::set<int> ids;
    for (const json& entry : saved.at("tabs")) {
        // One bad entry used to cost him all the others.
        try {
            ProjectTab tab = from_file_json(entry);
            if (tab.id > NO_TAB && ids.insert(tab.id).second) {
                tabs.push_back(std::move(tab));
                continue;
            }
        } catch (const json::exception&) {
        }
        is_damaged = true;
    }
    if (std::none_of(tabs.begin(), tabs.end(), [](const ProjectTab& tab) { return tab.has_snapshot; }))
        return false;

    m_tabs   = std::move(tabs);
    m_active = find(active) != nullptr ? active : m_tabs.front().id;
    m_next_id = 1 + std::max_element(m_tabs.begin(), m_tabs.end(), [](const ProjectTab& a, const ProjectTab& b) { return a.id < b.id; })->id;
    return true;
}

void ProjectTabs::add_recovered(int id, const std::string& name)
{
    ProjectTab tab;
    tab.id           = id;
    tab.name         = name;
    tab.has_snapshot = true;
    tab.unsaved      = true; // nobody knows, and then nothing may be thrown away without asking
    m_tabs.push_back(std::move(tab));
    reserve_ids(id);
}

void ProjectTabs::reserve_ids(int highest) { m_next_id = std::max(m_next_id, highest + 1); }

void ProjectTabs::drop_lost()
{
    m_tabs.erase(std::remove_if(m_tabs.begin(), m_tabs.end(), [this](const ProjectTab& tab) { return !tab.has_snapshot && tab.id != m_active; }),
                 m_tabs.end());
}

}} // namespace Slic3r::GUI
