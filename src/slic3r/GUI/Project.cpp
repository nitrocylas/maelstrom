#include "Project.hpp"

#include "Auxiliary.hpp"
#include "BedPictures.hpp"
#include "FleetJobs.hpp"
#include "FleetPresets.hpp"
#include "GLToolbar.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "PageFields.hpp"
#include "PartPlate.hpp"
#include "PlateSceneReader.hpp"
#include "ProjectPlates.hpp"
#include "Plater.hpp"
#include "PrintHistory.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <array>
#include <sstream>
#include <utility>

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <wx/sizer.h>

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr int         REFRESH_MS      = 1000;
constexpr std::size_t MOST_RUNS       = 8; // what fits next to the notes
constexpr std::size_t MAX_NOTES_BYTES = 64 * 1024;
constexpr const char* NOTES_FOLDER    = "Others"; // the editor's list for everything that isn't a picture or a manual
constexpr const char* NOTES_NAME      = "Notes.txt";
const std::array<std::string, 5> FILE_LISTS = {"Model Pictures", "Bill of Materials", "Assembly Guide", "Others", "Profile Pictures"};

fs::path project_files(Plater& plater) { return into_path(from_u8(plater.model().get_auxiliary_file_temp_path())); }

std::string read_notes(const fs::path& files)
{
    boost::nowide::ifstream file((files / NOTES_FOLDER / NOTES_NAME).string().c_str(), std::ios::binary);
    std::ostringstream      text;
    if (file)
        text << file.rdbuf();
    return text.str().substr(0, MAX_NOTES_BYTES);
}

// Two scenes that look the same give the same text, whatever he did in between.
std::string looks_of(const PlateScene& scene)
{
    std::size_t seed = 0;
    const auto  mix  = [&seed](std::size_t value) { seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2); };
    mix(std::hash<float>()(scene.bed.x()));
    mix(std::hash<float>()(scene.bed.y()));
    for (const PlatePart& part : scene.parts) {
        mix(part.color);
        mix(part.shape.indices.size());
        for (const stl_vertex& vertex : part.shape.vertices)
            for (int axis = 0; axis < 3; ++axis)
                mix(std::hash<float>()(vertex[axis]));
    }
    return std::to_string(seed);
}

json history_json(const std::string& project)
{
    json list = json::array();
    for (const PrintRun& run : wxGetApp().fleet_jobs()->print_log().of_project(project, MOST_RUNS))
        list.push_back(json{{"printer", run.printer_name},
                            {"how", to_key(run.end)},
                            {"when", run.started},
                            {"seconds", run.ended > run.started ? run.ended - run.started : 0},
                            {"progress", run.progress}});
    return list;
}

// What the editor lists. It only looks at the paths.
std::map<std::string, std::vector<json>> listed_files(const fs::path& files)
{
    std::map<std::string, std::vector<json>> lists;
    for (const std::string& list : FILE_LISTS) {
        fs::create_directories(files / list); // the editor copies into them without asking
        std::vector<json>& paths = lists[list];
        for (const fs::directory_entry& entry : fs::directory_iterator(files / list))
            if (fs::is_regular_file(entry.path()))
                paths.push_back(json{{"_filepath", entry.path().string()}});
    }
    return lists;
}

} // namespace

ProjectPanel::ProjectPanel(wxWindow* parent)
    : FleetView(parent, "web/project/index.html", Fleet::FleetService::Listener::Project)
    , m_refresh_timer(this)
    , m_pictures(fs::path(temporary_dir()) / fs::unique_path("maelstrom_project_%%%%%%"))
{
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { refresh(); }, m_refresh_timer.GetId());
    Bind(EVT_AUXILIARY_DONE, [this](wxCommandEvent&) { show_files(false); });
}

ProjectPanel::~ProjectPanel() { ProjectPanel::shutdown(); }

void ProjectPanel::shutdown()
{
    m_refresh_timer.Stop();
    FleetView::shutdown();
    m_worker.reset(); // waits for the picture it is drawing
    boost::system::error_code ignored;
    fs::remove_all(m_pictures, ignored);
}

void ProjectPanel::msw_rescale()
{
    if (m_editor != nullptr)
        m_editor->msw_rescale();
}

void ProjectPanel::on_page_ready()
{
    m_last_state.clear();
    on_page_back();
}

void ProjectPanel::on_page_closed() { m_refresh_timer.Stop(); }

void ProjectPanel::on_page_back()
{
    m_drawn.clear(); // he may have changed anything in Prepare. A plate that looks the same isn't drawn again
    refresh();
    m_refresh_timer.Start(REFRESH_MS);
}

void ProjectPanel::refresh()
{
    if (!is_on_screen()) {
        m_refresh_timer.Stop();
        return;
    }
    if (!is_page_ready())
        return;
    json        state = state_json();
    std::string text  = state.dump(-1, ' ', false, json::error_handler_t::replace);
    if (text == m_last_state)
        return;
    m_last_state = std::move(text);
    post(state);
}

json ProjectPanel::state_json()
{
    Plater*             plater = wxGetApp().plater();
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    json                state{{"type", "state"}, {"id", ""}, {"chosen", 0}, {"name", ""}, {"printer", ""}, {"quality", ""},
               {"bed", empty_bed_json(Vec2f(256.f, 256.f))}, {"notes", ""}, {"plates", json::array()}, {"history", json::array()}};
    // A sliced file has no models, and nothing on this page could be changed about it.
    if (plater == nullptr || bundle == nullptr || plater->model().objects.empty())
        return state;

    m_files                = project_files(*plater);
    const std::string id   = m_files.string();
    if (id != m_drawn_project) {
        m_drawn_project = id;
        m_drawn.clear();
    }
    PartPlateList&     plates = plater->get_partplate_list();
    const BoundingBoxf room   = plater->build_volume().bounding_volume2d();
    state["id"]               = id;
    state["chosen"]           = plates.get_curr_plate_index();
    state["name"]             = into_u8(plater->get_project_name());
    state["printer"]          = bundle->printers.get_edited_preset().name;
    state["quality"]          = bundle->prints.get_edited_preset().name;
    state["bed"]              = empty_bed_json(room.size().cast<float>());
    state["notes"]            = read_notes(m_files);
    state["history"]          = history_json(into_u8(plater->get_project_filename(".3mf")));
    for (int plate = 0; plate < plates.get_plate_count(); ++plate) {
        json entry       = plate_json(*plater, *bundle, plate);
        entry["picture"] = picture_json(plate);
        state["plates"].push_back(std::move(entry));
    }
    return state;
}

json ProjectPanel::picture_json(int plate)
{
    if (m_drawn.count(plate) == 0)
        draw(plate);
    const std::string looks = m_drawn[plate];
    return looks.empty() ? json() : plate_picture_json(m_pictures / looks, 1., PictureSize::Big);
}

void ProjectPanel::draw(int plate)
{
    m_drawn[plate].clear();
    std::optional<PlateScene> scene = read_plate_scene(*wxGetApp().plater(), plate);
    if (!scene)
        return;
    const std::string looks = m_drawn[plate] = looks_of(*scene);
    const fs::path    folder                 = m_pictures / looks;
    if (read_plate_set(folder))
        return;
    if (m_worker == nullptr)
        m_worker = std::make_unique<PlatePictureWorker>();
    // The timer shows it as soon as it is there.
    m_worker->add([folder, scene = std::move(*scene)](const std::atomic<bool>& cancelled) {
        PlatePictureSet set;
        set.source = folder.filename().string();
        if (!read_plate_set(folder))
            draw_plate_set(folder, scene, set, cancelled, PlatePictureSet::STAGES);
    });
}

bool ProjectPanel::handle(const std::string& type, const json& message)
{
    Plater*   plater = wxGetApp().plater();
    const int plate  = int_field(message, "plate", -1);
    if (type == "plate.choose" || type == "plate.slice") {
        if (plater == nullptr || plate < 0 || plate >= plater->get_partplate_list().get_plate_count())
            return true;
        if (plater->is_background_process_slicing()) {
            refresh(); // changing the plate would throw away what is being sliced
            return true;
        }
        if (plater->get_partplate_list().get_curr_plate_index() != plate)
            plater->select_plate(plate);
        if (type == "plate.slice") {
            plater->update(true, true);
            wxPostEvent(plater, SimpleEvent(EVT_GLTOOLBAR_SLICE_PLATE));
        }
    } else if (type == "notes.set") {
        if (text_field(message, "id") == m_files.string())
            save_notes(text_field(message, "text"));
        else
            BOOST_LOG_TRIVIAL(warning) << "Project: notes came for a project that isn't shown any more";
    } else if (type == "prepare.open")
        wxGetApp().mainframe->request_select_tab(TAB_ID_PREPARE);
    else if (type == "files.open")
        CallAfter([this] { show_files(true); }); // not from inside the page it hides
    else
        return false;
    return true;
}

void ProjectPanel::save_notes(const std::string& text)
{
    if (m_files.empty() || text == read_notes(m_files))
        return;
    if (text.size() > MAX_NOTES_BYTES) {
        send_error("These notes are too long to keep.");
        return;
    }
    const fs::path path = m_files / NOTES_FOLDER / NOTES_NAME;
    if (text.empty())
        fs::remove(path);
    else {
        fs::create_directories(path.parent_path());
        boost::nowide::ofstream file(path.string().c_str(), std::ios::binary | std::ios::trunc);
        file << text;
        file.close();
        if (!file) {
            send_error("The notes couldn't be saved.");
            return;
        }
    }
    // They travel inside the 3mf, so he has to be asked about saving it.
    if (Plater* plater = wxGetApp().plater(); plater != nullptr && project_files(*plater) == m_files)
        plater->set_plater_dirty(true);
}

void ProjectPanel::show_files(bool show)
{
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr)
        return;
    if (show && m_editor == nullptr) {
        m_editor = new AuxiliaryPanel(this);
        while (m_editor->build_step()) {}
        wxGetApp().UpdateDarkUIWin(m_editor); // it is made in light colours
        GetSizer()->Add(m_editor, 1, wxEXPAND);
    }
    if (show) {
        const fs::path files = project_files(*plater);
        m_editor->Reload(from_u8(files.string()), listed_files(files));
    }
    if (m_editor != nullptr)
        m_editor->Show(show);
    show_page(!show);
    if (!show)
        refresh();
}

}} // namespace Slic3r::GUI
