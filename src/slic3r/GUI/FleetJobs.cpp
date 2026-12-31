#include "FleetJobs.hpp"

#include "BedPictures.hpp"
#include "LayerFix.hpp"
#include "FleetPlateCheck.hpp"
#include "FleetPresets.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "PageFields.hpp"
#include "PartPlate.hpp"
#include "PlateSceneReader.hpp"
#include "Plater.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <optional>
#include <utility>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/dll/runtime_symbol_info.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#endif

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr double PROGRESS_STEP       = 0.01;
constexpr const char* TEMP_ROOT      = "maelstrom_fleet";
constexpr const char* PROJECT_NAME   = "project.3mf";
constexpr const char* PICTURES_NAME  = "pictures";
constexpr const char* COLORS_NAME    = "colors.json";
constexpr const char* HISTORY_NAME   = "history.json";
constexpr const char* SPOOLS_NAME    = "spools.json";
constexpr std::size_t RUN_PICTURES   = 150;
constexpr std::chrono::minutes MAY_STILL_START{15}; // a slow printer heats and checks itself first
constexpr const char* SLOTS_CHANGED  = "The loaded filament changed. Check the colours again.";
constexpr const char* PLATE_CHANGED  = "The plate changed after this was sliced. Slice it again, or send it once more to print the version from before.";
constexpr const char* PRESET_CHANGED = "Its printer preset was changed after slicing. Discard this job and slice it again.";

const char* describe(StartProblem problem)
{
    switch (problem) {
    case StartProblem::None: return "";
    case StartProblem::NotFree: return "It isn't free right now, so nothing was started.";
    case StartProblem::NeedsClearing: return "It still shows an error. Clear it on the printer first, then start the job.";
    case StartProblem::HasPrint: return "It is busy, so the file wasn't sent. Add the job to the queue instead.";
    case StartProblem::SlotsNotRead: return "The printer hasn't said what is loaded yet. Try again in a moment.";
    case StartProblem::SpoolsChanged: return SLOTS_CHANGED;
    }
    return "";
}

fs::path temp_root()
{
    const std::string& app_temp = temporary_dir();
    return (app_temp.empty() ? fs::temp_directory_path() : fs::path(app_temp)) / TEMP_ROOT;
}

bool is_process_alive(unsigned long pid)
{
#ifdef _WIN32
    HANDLE process = ::OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
    if (process == nullptr)
        return false;
    const bool alive = ::WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    ::CloseHandle(process);
    return alive;
#else
    return ::kill(pid_t(pid), 0) == 0;
#endif
}

// Folders are called <process id>-<number>. Those of a crashed run stay behind, those of a
// second window that is slicing right now have to be left alone.
void delete_leftovers()
{
    boost::system::error_code ec;
    const fs::path            root = temp_root();
    if (!fs::is_directory(root, ec))
        return;
    std::vector<fs::path> dead;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const unsigned long pid = std::strtoul(it->path().filename().string().c_str(), nullptr, 10);
        if (pid == get_current_pid() || !is_process_alive(pid))
            dead.push_back(it->path());
    }
    for (const fs::path& folder : dead) {
        fs::remove_all(folder, ec);
        if (ec)
            BOOST_LOG_TRIVIAL(warning) << "Fleet: an old job folder couldn't be deleted: " << ec.message();
    }
}

// Empty when the plate can be sliced.
std::string plate_problem(Plater* plater, int plate)
{
    if (plater == nullptr || plater->model().objects.empty())
        return "There is nothing on the plate to print.";
    PartPlateList& plates = plater->get_partplate_list();
    if (plate < 1 || plate > plates.get_plate_count())
        return "Plate " + std::to_string(plate) + " doesn't exist any more.";
    if (!plates.get_plate(plate - 1)->has_printable_instances())
        return "Nothing on plate " + std::to_string(plate) + " can be printed. Objects that hang over the edge don't count.";
    return {};
}

// Which slice of that plate Prepare has right now, empty when the plate changed since or was never sliced there.
std::optional<unsigned> slice_in_prepare(int plate)
{
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr || plate < 1 || plate > plater->get_partplate_list().get_plate_count())
        return std::nullopt;
    PartPlate& part_plate = *plater->get_partplate_list().get_plate(plate - 1);
    if (!part_plate.is_slice_result_valid() || part_plate.get_slice_result() == nullptr)
        return std::nullopt;
    return part_plate.get_slice_result()->id;
}

// Empty when there is no such plate, or its project is just being opened.
std::optional<PlateFingerprint> plate_now(int plate)
{
    Plater*          plater = wxGetApp().plater();
    const MainFrame* frame  = wxGetApp().mainframe;
    if (plater == nullptr || frame == nullptr || frame->is_opening_project() || plate < 1 || plate > plater->get_partplate_list().get_plate_count())
        return std::nullopt;
    const Model&                     model      = plater->model();
    PartPlate&                       part_plate = *plater->get_partplate_list().get_plate(plate - 1);
    std::vector<std::pair<int, int>> instances;
    for (int i = 0; i < int(model.objects.size()); ++i)
        for (int j = 0; model.objects[i]->printable && j < int(model.objects[i]->instances.size()); ++j)
            if (model.objects[i]->instances[j]->printable && part_plate.contain_instance(i, j))
                instances.emplace_back(i, j);
    const PresetBundle& bundle = *wxGetApp().preset_bundle;
    PlateFingerprint    print  = take_fingerprint(model, instances, part_plate.get_origin(), bundle.full_config(), *part_plate.config());
    // Heads the slicer picks don't count, his own do.
    if (const FilamentMapMode heads = part_plate.get_real_filament_map_mode(bundle.project_config); heads == fmmManual || heads == fmmNozzleManual)
        for (const int head : part_plate.get_real_filament_maps(bundle.project_config))
            print.settings += "head " + std::to_string(head) + "\n";
    print.project        = frame->open_project_tab();
    print.printer_preset = bundle.printers.get_edited_preset().name;
    return print;
}

json filament_json(const Fleet::ProjectFilament& filament)
{
    return json{{"index", filament.index}, {"material", filament.material}, {"color", filament.color}, {"grams", filament.grams}};
}

json filament_list(const std::vector<Fleet::ProjectFilament>& filaments)
{
    json list = json::array();
    for (const Fleet::ProjectFilament& filament : filaments)
        list.push_back(filament_json(filament));
    return list;
}

PlateSize plate_size(const Model& model, PartPlate& plate)
{
    BoundingBoxf3 box;
    for (size_t i = 0; i < model.objects.size(); ++i) {
        const ModelObject& object = *model.objects[i];
        for (size_t j = 0; object.printable && j < object.instances.size(); ++j)
            if (object.instances[j]->printable && plate.contain_instance(int(i), int(j)))
                box.merge(object.instance_bounding_box(j));
    }
    if (!box.defined)
        return {};
    return {box.size().x(), box.size().y(), box.max.z()};
}

// What another program could get without Windows swapping. Empty when the system doesn't say.
std::optional<uint64_t> free_memory()
{
#ifdef _WIN32
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (::GlobalMemoryStatusEx(&memory))
        return uint64_t(memory.ullAvailPhys);
#endif
    return std::nullopt;
}

// Passes on a call only when the number moved enough to see. Uploads report every few kilobytes.
class ProgressThrottle
{
public:
    explicit ProgressThrottle(std::function<void(double)> report) : m_report(std::move(report)) {}

    void operator()(double progress)
    {
        if (progress - m_last < PROGRESS_STEP && !(progress >= 1. && m_last < 1.))
            return;
        m_last = progress;
        m_report(progress);
    }

private:
    std::function<void(double)> m_report;
    double                      m_last = 0;
};

} // namespace

// Gone, with everything in it, as soon as the last job or thread that needs it lets go.
class FleetJobs::TempFolder
{
public:
    TempFolder()
    {
        static std::atomic<unsigned> s_count{0};
        m_path = temp_root() / (std::to_string(get_current_pid()) + "-" + std::to_string(++s_count));
        fs::create_directories(m_path);
    }
    ~TempFolder()
    {
        boost::system::error_code ec;
        fs::remove_all(m_path, ec);
        if (ec)
            BOOST_LOG_TRIVIAL(warning) << "Fleet: a job folder couldn't be deleted: " << ec.message();
    }
    TempFolder(const TempFolder&)            = delete;
    TempFolder& operator=(const TempFolder&) = delete;

    const fs::path& path() const { return m_path; }

private:
    fs::path m_path;
};

FleetJobs::FleetJobs(Fleet::FleetService& service, const std::string& queue_folder, const std::string& picture_folder)
    : m_service(service), m_queue(queue_folder), m_print_log(std::make_shared<PrintLog>((fs::path(queue_folder) / HISTORY_NAME).string())), m_shelf((fs::path(queue_folder) / SPOOLS_NAME).string()), m_colors_path((fs::path(queue_folder) / COLORS_NAME).string()), m_self(std::make_shared<FleetJobs*>(this)), m_pictures(picture_folder)
{
    m_service.set_status_listener(
        [log = m_print_log, self = std::weak_ptr<FleetJobs*>(m_self)](const std::string& id, const Fleet::PrinterStatus& status) {
            if (log->observe(id, status))
                post_to_ui(self, [](FleetJobs& jobs) { jobs.count_spools(); });
            if (status.state == Fleet::PrinterState::Printing || status.state == Fleet::PrinterState::Preparing)
                post_to_ui(self, [id, name = status.job_name](FleetJobs& jobs) { jobs.on_running(id, name); });
            post_to_ui(self, [id, status](FleetJobs& jobs) { jobs.follow_taken(id, status); });
        },
        Fleet::FleetService::Listener::History);
    if (!m_shelf.load(m_shelf_error))
        BOOST_LOG_TRIVIAL(error) << "Fleet: " << m_shelf_error;
    m_log_error = m_print_log->take_error();
    if (m_log_error.empty()) { // or every picture would go, only because the list couldn't be read
        std::vector<std::string> runs;
        for (const PrintRun& run : m_print_log->latest(RUN_PICTURES))
            runs.push_back(run.id);
        m_pictures.keep_runs(runs);
    }
    std::string colors_error;
    if (!m_colors.load(m_colors_path, colors_error))
        BOOST_LOG_TRIVIAL(warning) << "Fleet: the remembered colours can't be read, starting over: " << colors_error;
    if (!m_queue.load(m_queue_error))
        BOOST_LOG_TRIVIAL(error) << "Fleet: " << m_queue_error;
    else {
        std::vector<std::string> waiting;
        for (const Fleet::PrinterRecord& record : m_service.printers())
            for (const QueuedJob& job : m_queue.jobs(record.id))
                waiting.push_back(job.id);
        m_pictures.keep_queued(waiting);
    }
    try {
        delete_leftovers();
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: looking for old job folders failed: " << ex.what();
    }
}

FleetJobs::~FleetJobs()
{
    m_self.reset();
    m_service.set_status_listener(nullptr, Fleet::FleetService::Listener::History);
    for (auto& [printer, job] : m_jobs)
        job.cancelled->store(true);
    for (Slice& slice : m_slices) {
        slice.cancelled->store(true);
        slice.thread.join();
    }
}

void FleetJobs::post_to_ui(const std::weak_ptr<FleetJobs*>& self, std::function<void(FleetJobs&)> fn)
{
    wxGetApp().CallAfter([self, fn = std::move(fn)]() {
        if (const std::shared_ptr<FleetJobs*> jobs = self.lock())
            fn(**jobs);
    });
}

const char* FleetJobs::to_key(Stage stage)
{
    switch (stage) {
    case Stage::Waiting: return "waiting";
    case Stage::Slicing: return "slicing";
    case Stage::Review: return "review";
    case Stage::Uploading: return "uploading";
    case Stage::Starting: return "starting";
    case Stage::Done: return "done";
    case Stage::Failed: return "failed";
    case Stage::Cancelled: return "cancelled";
    case Stage::Queued: return "queued";
    }
    return "failed";
}

json FleetJobs::project_json()
{
    Plater*             plater = wxGetApp().plater();
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    // Also empty while a sliced file is open: there are no models to slice again.
    if (plater == nullptr || bundle == nullptr || plater->model().objects.empty())
        return nullptr;

    return json{{"name", into_u8(plater->get_project_name())},
                {"plates", plater->get_partplate_list().get_plate_count()},
                {"filaments", filament_list(fleet_project_filaments(*bundle))}};
}

FleetJobs::Job* FleetJobs::find(const std::string& printer)
{
    const auto it = m_jobs.find(printer);
    return it == m_jobs.end() ? nullptr : &it->second;
}

FleetJobs::Job* FleetJobs::find(uint64_t serial)
{
    for (auto& [printer, job] : m_jobs)
        if (job.serial == serial)
            return &job;
    return nullptr;
}

double FleetJobs::grams_left(const std::string& printer, const Fleet::FilamentSlot& slot) const
{
    const Fleet::Spool* spool = m_shelf.in_slot(printer, slot.unit, slot.index);
    return spool != nullptr ? spool->left_grams : -1.;
}

bool FleetJobs::is_outdated(const Job& job)
{
    if (job.prepare_slice && slice_in_prepare(job.request.plate) != job.prepare_slice)
        return true;
    if (!job.sliced_plate)
        return false;
    const MainFrame* frame = wxGetApp().mainframe;
    if (frame == nullptr || frame->is_opening_project() || frame->open_project_tab() != job.sliced_plate->project)
        return false; // another project is in Prepare, this one waits as it was
    const std::optional<PlateFingerprint> now = plate_now(job.request.plate);
    return !now || !is_same_plate(*job.sliced_plate, *now);
}

void FleetJobs::tell(const json& message) const
{
    if (m_listener)
        m_listener(message);
    if (m_phone_listener)
        m_phone_listener(message);
}

bool FleetJobs::must_ask_first(Job& job)
{
    if (!is_heard() || job.told_outdated || !is_outdated(job))
        return false;
    report(job); // with the check in it, so next time the page asks
    complain(job.printer, PLATE_CHANGED);
    return true;
}

void FleetJobs::report(Job& job)
{
    if (!is_heard())
        return;
    job.told_outdated = job.stage == Stage::Review && is_outdated(job);
    json assignments = json::array(), low = json::array();
    const auto left_in = [&](const Fleet::FilamentSlot& slot) { return grams_left(job.printer, slot); };
    for (const Fleet::SlotAssignment& assignment : job.match.assignments)
        assignments.push_back(json{{"filament", filament_json(assignment.filament)},
                                   {"slot", Fleet::to_json(assignment.slot)},
                                   {"left", left_in(assignment.slot)}});
    json checks = json::array();
    if (job.stage == Stage::Review)
        for (const Fleet::SliceCheck& check :
             Fleet::check_slice(job.notes, int(job.output.filaments.size()), job.scene != nullptr ? double(job.scene->height()) : 0.))
            checks.push_back(json{{"key", check.key}, {"ok", check.ok}, {"title", check.title}, {"text", check.text}});
    if (job.stage == Stage::Review)
        for (const std::string& warning : job.output.warnings)
            checks.push_back(json{{"key", "slicer"}, {"ok", false}, {"title", "The slicer has a warning"}, {"text", warning}});
    if (const std::optional<Fleet::SliceCheck> priming = Fleet::check_priming(job.notes, job.output.unprimed.unprimed, job.output.unprimed.swaps);
        job.stage == Stage::Review && priming)
        checks.push_back(json{{"key", priming->key}, {"ok", priming->ok}, {"title", priming->title}, {"text", priming->text}});
    if (const Fleet::TowerMoves& tower = job.output.tower; job.stage == Stage::Review && tower.has_tower())
        checks.push_back(json{{"key", "tower_moves"}, {"ok", tower.is_safe()},
                              {"title", tower.is_safe()        ? "Nozzle stays off the prime tower" :
                                        tower.in_parts > 0 ? "The prime tower is inside a part" :
                                                             "The nozzle hits the prime tower"}, {"text", Fleet::describe(tower)}});
    if (job.stage == Stage::Review && job.output.tower_moved && job.output.tower.has_tower())
        checks.push_back(json{{"key", "tower_moved"}, {"ok", true}, {"title", "Moved the prime tower to a free spot"},
                              {"text", "It was on a part or off the bed. Only this print is changed, not the project."}});
    if (job.stage == Stage::Review && job.output.parts_moved)
        checks.push_back(json{{"key", "parts_moved"}, {"ok", true}, {"title", "Moved the parts off a blocked corner"},
                              {"text", "This printer needs that corner free. Only this print is changed, not the project."}});
    if (job.stage == Stage::Review) {
        const std::optional<Fleet::PrinterRecord> record = find_record(job.printer);
        const bool looks_at_its_plate = !job.bed_seen.empty() || (record && record->kind == Fleet::LinkKind::Bambu);
        if (const std::optional<Fleet::SliceCheck> bed = check_bed_type(job.bed_type, job.bed_seen); looks_at_its_plate && bed)
            checks.push_back(json{{"key", bed->key}, {"ok", bed->ok}, {"title", bed->title}, {"text", bed->text}});
        if (job.told_outdated)
            checks.push_back(json{{"key", "outdated"}, {"ok", false}, {"title", "The plate changed after this was sliced"},
                                  {"text", "This is still the version from before. Slice it again to print the new one."}});
    }
    for (const Fleet::LowSpool& spool : Fleet::low_spools(job.match.assignments, left_in))
        low.push_back(json{{"filament", spool.filament}, {"left", spool.grams_left}, {"needed", spool.grams_needed}});
    tell(json{{"type", "job"},
              {"printer", job.printer},
              {"stage", to_key(job.stage)},
              {"progress", job.progress},
              {"error", job.error},
              {"title", job.title},
              {"queued", job.queued},
              {"start", job.start},
              {"seconds", job.output.seconds},
              {"plate", job.request.plate},
              {"grams", job.output.grams},
              {"waste_grams", job.output.waste_grams},
              {"filament_changes", job.output.filament_changes},
              {"assignments", std::move(assignments)},
              {"unmatched", filament_list(job.match.unmatched)},
              {"uncertain", job.match.uncertain},
              {"loose", job.match.loose},
              {"low", std::move(low)},
              {"checks", std::move(checks)},
              {"look", job.look.empty() ? json() : plate_picture_json(job.look, 1., PictureSize::Big)}});
}

void FleetJobs::report_no_job(const std::string& printer, Stage stage, const std::string& error)
{
    if (is_heard())
        tell(json{{"type", "job"}, {"printer", printer}, {"stage", to_key(stage)}, {"error", error}});
}

void FleetJobs::complain(const std::string& printer, const std::string& message)
{
    if (!is_heard())
        return;
    const std::optional<Fleet::PrinterRecord> record = find_record(printer);
    tell(json{{"type", "error"}, {"message", (record ? record->name + ": " : std::string()) + message}});
}

void FleetJobs::report_queue(const std::string& printer)
{
    const std::optional<Fleet::PrinterRecord> record = find_record(printer);
    if (is_heard() && record)
        tell(json{{"type", "queue"}, {"printer", printer}, {"jobs", queue_json(*record)}});
}

std::optional<Fleet::PrinterRecord> FleetJobs::find_record(const std::string& printer) const
{
    for (const Fleet::PrinterRecord& record : m_service.printers())
        if (record.id == printer)
            return record;
    return std::nullopt;
}

void FleetJobs::repeat_all()
{
    if (m_listener && !m_queue_error.empty()) {
        m_listener(json{{"type", "error"}, {"message", m_queue_error}});
        m_queue_error.clear();
    }
    if (m_listener && !m_log_error.empty())
        m_listener(json{{"type", "error"}, {"message", std::exchange(m_log_error, {})}});
    std::vector<std::string> seen;
    for (auto& [printer, job] : m_jobs) {
        report(job);
        if (job.stage == Stage::Failed)
            seen.push_back(printer);
    }
    for (const std::string& printer : seen)
        m_jobs.erase(printer);
}

void FleetJobs::repeat_reviews()
{
    for (auto& [printer, job] : m_jobs)
        if (job.stage == Stage::Review)
            report(job);
}

void FleetJobs::end(Job& job, Stage stage, const std::string& error)
{
    job.stage = stage;
    job.error = error;
    job.cancelled->store(true);
    report(job);
    job.folder.reset();
    job.project.reset();
    job.drawn.reset();
    // With the page closed nobody has read why it failed, so that has to wait for repeat_all().
    if (stage != Stage::Failed || m_listener)
        m_jobs.erase(std::string(job.printer)); // a copy, erase() destroys the job its argument lives in
}

bool FleetJobs::set_up(Job& job, const Fleet::PrinterRecord& record, int plate, std::shared_ptr<TempFolder>& project, std::string& error)
{
    Plater* plater = wxGetApp().plater();
    job.folder     = std::make_shared<TempFolder>();
    if (project == nullptr)
        project = std::make_shared<TempFolder>();
    job.project                = project;
    job.title                  = printer_file_title(into_u8(plater->get_project_name()), plate, plater->get_partplate_list().get_plate_count());
    job.project_file           = into_u8(plater->get_project_filename(".3mf"));
    job.project_filament_count = int(wxGetApp().preset_bundle->filament_presets.size());
    job.printer_preset         = record.printer_preset;
    job.request.plate          = plate;
    job.request.work_dir       = job.folder->path().string();
    job.request.project_path   = (project->path() / PROJECT_NAME).string();
    const PresetBundle&        bundle = *wxGetApp().preset_bundle;
    const PartPlate&           sliced = *plater->get_partplate_list().get_plate(plate - 1);
    if (const BedType bed = sliced.get_bed_type(true); bed != btDefault)
        job.bed_type = ConfigOptionEnum<BedType>(bed).serialize();
    job.prepare_slice                 = slice_in_prepare(plate);
    job.sliced_plate                  = plate_now(plate);
    const Fleet::PrinterStatus status = m_service.status(record.id);
    job.request.hotends               = status.hotends;
    // Heads he set himself in Prepare stay the way he set them.
    const FilamentMapMode heads = sliced.get_real_filament_map_mode(bundle.project_config);
    if (heads != fmmManual && heads != fmmNozzleManual) {
        const std::vector<Fleet::ProjectFilament> filaments = fleet_plate_filaments(bundle, sliced);
        job.request.heads = Fleet::pick_heads(filaments, status.slots, job.project_filament_count, m_colors);
        if (const auto wishes = m_head_wishes.find(record.id); wishes != m_head_wishes.end())
            Fleet::follow_wishes(job.request.heads, wishes->second, wxGetApp().mainframe->open_project_tab(), filaments, status.slots);
    }
    return write_fleet_presets(bundle, *wxGetApp().app_config, record, job.request, error);
}

void FleetJobs::check(int plate)
{
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    Plater*             plater = wxGetApp().plater();
    if (!is_heard() || bundle == nullptr)
        return;
    if (!plate_problem(plater, plate).empty()) {
        // What is wrong is said when he presses Slice. This only clears the page's last answer.
        tell(json{{"type", "check"}, {"plate", plate}, {"filaments", 0}, {"printers", json::array()}});
        return;
    }

    PartPlate&                                part_plate = *plater->get_partplate_list().get_plate(plate - 1);
    std::vector<Fleet::ProjectFilament>       filaments  = fleet_plate_filaments(*bundle, part_plate);
    const PlateSize                           size       = plate_size(plater->model(), part_plate);
    // set_up() keeps the heads he set himself, so a spool on the other head is no use for those colours.
    const FilamentMapMode heads = part_plate.get_real_filament_map_mode(bundle->project_config);
    if (heads == fmmManual || heads == fmmNozzleManual) {
        const std::vector<int> map = part_plate.get_real_filament_maps(bundle->project_config);
        for (Fleet::ProjectFilament& filament : filaments)
            if (std::size_t(filament.index) < map.size())
                filament.head = Fleet::head_from_slicer(map[std::size_t(filament.index)]);
    }

    json printers = json::array();
    for (const Fleet::PrinterRecord& record : m_service.printers()) {
        const Fleet::PrinterStatus status = m_service.status(record.id);
        if (status.state == Fleet::PrinterState::Offline || status.state == Fleet::PrinterState::NeedsAuth)
            continue;
        const PlateCheck found = check_plate(filaments, size, fleet_printer_room(*bundle, record.printer_preset), status, m_colors);
        printers.push_back(json{{"printer", record.id}, {"verdict", GUI::to_key(found.verdict)}, {"missing", filament_list(found.missing)}});
    }
    tell(json{{"type", "check"}, {"plate", plate}, {"filaments", filaments.size()}, {"printers", std::move(printers)}});
}

void FleetJobs::prepare(const std::vector<std::string>& printers, int plate)
{
    Plater*           plater  = wxGetApp().plater();
    const std::string problem = plate_problem(plater, plate);

    std::vector<uint64_t>                   ready;
    std::shared_ptr<TempFolder>             project;
    const std::vector<Fleet::PrinterRecord> records = m_service.printers();
    for (const std::string& printer : printers) {
        const auto record = std::find_if(records.begin(), records.end(), [&printer](const Fleet::PrinterRecord& r) { return r.id == printer; });
        if (record == records.end()) {
            report_no_job(printer, Stage::Failed, "This printer is no longer in the list.");
            continue;
        }
        if (Job* running = find(printer)) {
            if (is_sending(printer)) {
                complain(printer, "The last job is still being sent.");
                report(*running);
                continue;
            }
            running->cancelled->store(true);
            m_jobs.erase(printer);
        }

        Job& job    = m_jobs[printer];
        job.serial  = ++m_last_serial;
        job.printer = printer;
        if (!problem.empty()) {
            end(job, Stage::Failed, problem);
            continue;
        }
        // Whatever goes wrong in here, the page has to hear how it ended.
        std::string error;
        bool        fine = false;
        try {
            fine = set_up(job, *record, plate, project, error);
        } catch (const std::exception& ex) {
            error = std::string("The job couldn't be prepared: ") + ex.what();
        }
        if (!fine) {
            end(job, Stage::Failed, error);
            continue;
        }
        ready.push_back(job.serial);
        report(job);
    }
    if (ready.empty())
        return;

    bool        saved = false;
    std::string why;
    try {
        saved = plater->export_3mf_copy(project->path() / PROJECT_NAME);
    } catch (const std::exception& ex) {
        why = std::string(" ") + ex.what();
    }
    if (!saved) {
        for (const uint64_t serial : ready)
            if (Job* job = find(serial))
                end(*job, Stage::Failed, "The project couldn't be saved for slicing." + why);
        return;
    }
    if (std::optional<PlateScene> read = read_plate_scene(*plater, plate - 1)) {
        const auto      scene = std::make_shared<const PlateScene>(std::move(*read));
        const auto      drawn = std::make_shared<TempFolder>();
        PlatePictureSet set;
        for (const uint64_t serial : ready)
            if (Job* job = find(serial)) {
                job->drawn = drawn;
                job->scene = scene;
                set.title  = job->title;
            }
        m_picture_worker.add([drawn, set, scene](const std::atomic<bool>& cancelled) {
            draw_plate_set(drawn->path() / PICTURES_NAME, *scene, set, cancelled);
        });
    }
    start_waiting();
}

void FleetJobs::draw_project(Plater& plater, const std::string& file, std::function<void()> done)
{
    const fs::path folder = m_pictures.project(file);
    PlatePictureSet set;
    set.source = file_stamp(into_path(from_u8(file)));
    if (set.source.empty() || is_up_to_date(read_plate_set(folder), set.source))
        return;
    set.plates = plater.get_partplate_list().get_plate_count();
    std::optional<PlateScene> scene;
    for (int plate = 0; plate < set.plates; ++plate)
        if (std::optional<PlateScene> other = read_plate_scene(plater, plate); other && (!scene || other->color_count() > scene->color_count()))
            scene = std::move(other);
    if (!scene)
        return;
    m_picture_worker.add([self = std::weak_ptr<FleetJobs*>(m_self), folder, set, scene = std::move(*scene),
                          done = std::move(done)](const std::atomic<bool>& cancelled) {
        if (draw_plate_set(folder, scene, set, cancelled))
            post_to_ui(self, [done](FleetJobs&) { done(); });
    });
}

void FleetJobs::draw_project_files(const std::vector<std::string>& files, std::function<void()> done)
{
    const std::string exe = boost::dll::program_location().string();
    for (const std::string& file : files) {
        const fs::path    path   = into_path(from_u8(file));
        const std::string source = file_stamp(path);
        const fs::path    folder = m_pictures.project(file);
        // It may be drawn by the time its turn comes, when he opens it himself.
        const auto is_drawn = [folder, source] { return is_up_to_date(read_plate_set(folder), source); };
        if (source.empty() || is_drawn() || !m_tried_to_draw.insert(file + source).second)
            continue;
        m_picture_worker.add([self = std::weak_ptr<FleetJobs*>(m_self), exe, path, folder, is_drawn, done](const std::atomic<bool>& cancelled) {
            if (!is_drawn() && Fleet::run_project_drawing(exe, path.string(), folder.string(), cancelled))
                post_to_ui(self, [done](FleetJobs&) { done(); });
        });
    }
}

// A job from the queue brings its layers along in the folder, one that was just sliced has them in `layers`.
static void copy_print(const fs::path& from, const fs::path& to, const Fleet::LayerMap& layers)
{
    if (copy_plate_set(from, to) && !layers.empty() && !layers.save((to / LAYERS_FILE).string()))
        BOOST_LOG_TRIVIAL(warning) << "Fleet: the layers of a print couldn't be saved";
}

void FleetJobs::keep_picture(const Job& job)
{
    const fs::path from = job.drawn != nullptr ? job.drawn->path() / PICTURES_NAME : m_pictures.queued(job.queued);
    const fs::path to   = m_pictures.printer(job.printer);
    if (job.drawn == nullptr && job.queued.empty())
        return;
    m_picture_worker.add([drawn = job.drawn, from, to, layers = job.output.layers](const std::atomic<bool>&) { copy_print(from, to, layers); });
}

void FleetJobs::draw_look(Job& job)
{
    if (job.scene == nullptr || job.drawn == nullptr)
        return;
    std::map<int, std::uint32_t> colors; // by filament, 0xRRGGBB
    std::string                  key;
    for (const Fleet::SlotAssignment& assignment : job.match.assignments)
        if (const std::string color = Fleet::normalize_color(assignment.slot.color); !color.empty()) {
            colors[assignment.filament.index] = std::uint32_t(std::strtoul(color.c_str() + 1, nullptr, 16));
            key += std::to_string(assignment.filament.index) + "-" + color.substr(1) + "_";
        }
    if (colors.empty() || key == job.look_colors)
        return;
    job.look_colors = key;
    job.look.clear(); // an old one would show the colours he just changed
    const fs::path folder = job.drawn->path() / ("look_" + std::to_string(job.serial) + "_" + key);
    m_picture_worker.add([self = std::weak_ptr<FleetJobs*>(m_self), serial = job.serial, scene = job.scene, drawn = job.drawn, colors, key,
                          folder](const std::atomic<bool>& cancelled) {
        if (!read_plate_set(folder)) {
            PlateScene look = close_up(*scene);
            for (PlatePart& part : look.parts)
                if (const auto color = colors.find(part.filament); color != colors.end())
                    part.color = color->second;
            if (!draw_plate_set(folder, look, {}, cancelled, PlatePictureSet::STAGES))
                return;
        }
        post_to_ui(self, [serial, key, folder](FleetJobs& jobs) {
            if (Job* job = jobs.find(serial); job != nullptr && job->look_colors == key && job->stage == Stage::Review) {
                job->look = folder.string();
                jobs.report(*job);
            }
        });
    });
}

void FleetJobs::count_spools()
{
    std::string error;
    if (!m_shelf.use(m_print_log->take_uncounted(), error))
        BOOST_LOG_TRIVIAL(error) << "Fleet: what a print took wasn't taken off its spools: " << error;
}

void FleetJobs::log_start(const Job& job)
{
    let_go(job.printer); // another print runs now
    PrintRun run;
    run.id = boost::uuids::to_string(boost::uuids::random_generator()());
    // Nobody knows which spool it comes from when the printer doesn't say what is loaded.
    if (job.match.assignments.empty())
        for (const Fleet::ProjectFilament& filament : job.output.filaments)
            run.filaments.push_back({filament.material, filament.color, filament.grams, {}});
    for (const Fleet::SlotAssignment& assignment : job.match.assignments) {
        const Fleet::Spool* spool = m_shelf.in_slot(job.printer, assignment.slot.unit, assignment.slot.index);
        run.filaments.push_back({assignment.filament.material, assignment.slot.color.empty() ? assignment.filament.color : assignment.slot.color,
                                 assignment.filament.grams, spool != nullptr ? spool->id : std::string()});
    }
    run.notes   = job.notes;
    run.seconds = job.output.seconds;
    const fs::path pictures = !job.look.empty() ? fs::path(job.look) :
                              job.drawn != nullptr ? job.drawn->path() / PICTURES_NAME : m_pictures.queued(job.queued);
    m_picture_worker.add([drawn = job.drawn, from = pictures / plate_stage_file(PlatePictureSet::STAGES), to = m_pictures.run(run.id)](const std::atomic<bool>&) {
        boost::system::error_code ec;
        fs::create_directories(to.parent_path(), ec);
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        if (ec)
            BOOST_LOG_TRIVIAL(info) << "Fleet: a print has no picture in the history: " << ec.message();
    });
    run.project = job.project_file;
    run.title   = job.title;
    run.printer = job.printer;
    if (const std::optional<Fleet::PrinterRecord> record = find_record(job.printer))
        run.printer_name = record->name;
    run.grams   = job.output.grams;
    run.started = std::time(nullptr);
    m_print_log->start(std::move(run));
    count_spools(); // the one before may only be over because this one started
}

void FleetJobs::start_waiting()
{
    // Whatever has to wait for memory gets its turn when a running slice is done.
    while (Fleet::may_start_slice(m_slices.size(), free_memory())) {
        Job* next = nullptr;
        for (auto& [printer, job] : m_jobs)
            if (job.stage == Stage::Waiting && (next == nullptr || job.serial < next->serial))
                next = &job;
        if (next == nullptr)
            return;
        slice(*next);
    }
}

void FleetJobs::slice(Job& job)
{
    const std::string exe = boost::dll::program_location().string();

    // The folders go along: after a cancel the child still has files open in them for a moment.
    auto work = [self = std::weak_ptr<FleetJobs*>(m_self), exe, serial = job.serial, request = job.request, cancelled = job.cancelled,
                 folder = job.folder, project = job.project]() mutable {
        Fleet::SliceOutput output;
        try {
            ProgressThrottle progress([&self, serial](double value) {
                post_to_ui(self, [serial, value](FleetJobs& jobs) { jobs.on_progress(serial, Stage::Slicing, value); });
            });
            output = Fleet::run_slice(exe, request, std::ref(progress), *cancelled);
        } catch (const std::exception& ex) {
            output.ok    = false;
            output.error = std::string("Slicing failed: ") + ex.what();
        }
        // Let go here, so a slow delete doesn't happen on the UI thread.
        folder.reset();
        project.reset();
        post_to_ui(self, [serial, output = std::move(output)](FleetJobs& jobs) { jobs.on_sliced(serial, output); });
    };

    Slice running;
    running.serial    = job.serial;
    running.cancelled = job.cancelled;
    try {
        running.thread = std::thread(std::move(work));
    } catch (const std::exception& ex) {
        end(job, Stage::Failed, std::string("Slicing couldn't be started: ") + ex.what());
        return;
    }
    m_slices.push_back(std::move(running));
    job.stage = Stage::Slicing;
    report(job);
}

void FleetJobs::on_progress(uint64_t serial, Stage stage, double progress)
{
    Job* job = find(serial);
    if (job == nullptr)
        return;
    job->stage    = stage;
    job->progress = progress;
    report(*job);
}

void FleetJobs::on_sliced(uint64_t serial, const Fleet::SliceOutput& output)
{
    const auto finished = std::find_if(m_slices.begin(), m_slices.end(), [serial](const Slice& slice) { return slice.serial == serial; });
    if (finished != m_slices.end()) {
        finished->thread.join(); // it has nothing left to do but return
        m_slices.erase(finished);
    }
    if (Job* job = find(serial)) {
        // Nothing needs the project any more, only the G-code.
        job->project.reset();
        job->output = output;
        if (output.ok) {
            std::vector<int> used;
            for (const Fleet::ProjectFilament& filament : output.filaments)
                used.push_back(filament.index);
            job->notes = Fleet::read_slice_notes(job->request, used);
        }
        if (!output.ok)
            end(*job, Stage::Failed, output.error);
        else {
            job->progress = 1.;
            job->stage    = Stage::Review;
            match(*job, m_service.status(job->printer));
            report(*job);
        }
    }
    start_waiting();
}

void FleetJobs::match(Job& job, const Fleet::PrinterStatus& status)
{
    job.slots       = status.slots;
    job.slots_known = status.slots_known;
    job.bed_seen    = status.bed_type;
    job.match       = pair_again(job.output.filaments, job.slots, job.match, job.picked_by_hand, m_colors);
    // A printer that doesn't say what is loaded can't be checked by us, so somebody has to look.
    if (job.slots.empty() || !job.slots_known)
        job.match.uncertain = true;
    draw_look(job);
}

void FleetJobs::printer_changed(const std::string& printer)
{
    Job* job = find(printer);
    if (job == nullptr || job->stage != Stage::Review)
        return;
    const Fleet::PrinterStatus status = m_service.status(printer);
    // A printer that dropped off the network or is still reading its slots didn't lose its spools.
    if (status.state == Fleet::PrinterState::Offline || !status.slots_known)
        return;
    if (job->slots_known && is_same_loadout(job->slots, status.slots)) {
        if (job->bed_seen != status.bed_type) {
            job->bed_seen = status.bed_type;
            report(*job);
        }
        return;
    }
    const Fleet::MatchResult before     = job->match;
    const bool               first_list = !job->slots_known;
    match(*job, status);
    if (!first_list && !is_same_pairing(before, job->match))
        complain(printer, SLOTS_CHANGED);
    report(*job);
}

void FleetJobs::assign(const std::string& printer, int filament, int unit, int index)
{
    Job* job = find(printer);
    if (job == nullptr || job->stage != Stage::Review)
        return;
    const auto slot = std::find_if(job->slots.begin(), job->slots.end(),
                                   [&](const Fleet::FilamentSlot& s) { return s.unit == unit && s.index == index; });
    const auto used = std::find_if(job->output.filaments.begin(), job->output.filaments.end(),
                                   [&](const Fleet::ProjectFilament& f) { return f.index == filament; });
    if (slot == job->slots.end() || used == job->output.filaments.end() || !slot->loaded) {
        complain(printer, "That slot is empty now.");
        report(*job);
        return;
    }
    if (!Fleet::can_feed(*slot, *used)) {
        complain(printer, "Slot " + slot->label + " feeds the other head, this colour was sliced for the " + Fleet::head_name(used->head) +
                              " one. Slice again to use it.");
        // Only for this job. In m_colors one wrong click would pair the two on every printer.
        if (job->sliced_plate) {
            std::vector<Fleet::HeadWish>& wishes = m_head_wishes[printer];
            wishes.erase(std::remove_if(wishes.begin(), wishes.end(), [filament](const Fleet::HeadWish& wish) { return wish.filament == filament; }),
                         wishes.end());
            wishes.push_back({job->sliced_plate->project, filament, used->color, unit, index});
        }
        report(*job);
        return;
    }

    auto& assignments = job->match.assignments;
    auto& unmatched   = job->match.unmatched;
    const auto is_this = [filament](const Fleet::ProjectFilament& f) { return f.index == filament; };
    unmatched.erase(std::remove_if(unmatched.begin(), unmatched.end(), is_this), unmatched.end());
    const auto existing = std::find_if(assignments.begin(), assignments.end(),
                                       [&](const Fleet::SlotAssignment& a) { return is_this(a.filament); });
    // Two colours on one slot are his call, the page points it out.
    if (existing != assignments.end())
        existing->slot = *slot;
    else
        assignments.push_back({*used, *slot});
    job->picked_by_hand.insert(filament);
    // He just looked at it. Only a different material and the colours nothing loaded comes near stay worth a second look.
    std::vector<int>& guessed = job->match.guessed;
    guessed.erase(std::remove(guessed.begin(), guessed.end(), filament), guessed.end());
    job->match.loose     = guessed;
    job->match.uncertain = !guessed.empty() || has_other_material(assignments);
    draw_look(*job);
    report(*job);
}

void FleetJobs::send(const std::vector<std::string>& printers, bool start, bool level_bed)
{
    for (const std::string& printer : printers) {
        Job* job = find(printer);
        if (job == nullptr || job->stage != Stage::Review || must_ask_first(*job))
            continue;
        std::string error;
        if (!upload(*job, start, level_bed, error)) {
            // The page only lets go of its "sending" state when it gets an error.
            complain(printer, error);
            if (Job* still = find(printer))
                report(*still);
        }
    }
}

bool FleetJobs::upload(Job& job, bool start, bool level_bed, std::string& error)
{
    const std::optional<Fleet::PrinterRecord> record = find_record(job.printer);
    if (record && record->printer_preset != job.printer_preset) {
        error = PRESET_CHANGED;
        return false;
    }
    if (start) {
        const Fleet::PrinterStatus status  = m_service.status(job.printer);
        const StartProblem         problem = start_problem(status, job.slots, job.slots_known);
        if (problem != StartProblem::None) {
            if (problem == StartProblem::SpoolsChanged)
                match(job, status);
            error = describe(problem);
            return false;
        }
        if (!job.match.complete() && !job.slots.empty()) {
            error = "Not every filament has a slot yet. The material it was sliced for isn't loaded.";
            return false;
        }
    } else if (const StartProblem problem = store_problem(m_service.status(job.printer)); problem != StartProblem::None) {
        error = describe(problem);
        return false;
    }

    Fleet::SendRequest request;
    request.remote_name            = job.title;
    request.plate                  = job.request.plate;
    request.start                  = start;
    request.level_bed              = level_bed;
    request.project_filament_count = job.project_filament_count;
    request.used_filament_count    = int(job.output.filaments.size());
    request.assignments            = job.match.assignments;

    // Editing or removing the printer throws away what still waits in its queue. Without a word
    // from that task the job would say "sending" for good.
    const auto                  answered = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<void> last_word(nullptr, [self = std::weak_ptr<FleetJobs*>(m_self), serial = job.serial, answered](void*) {
        if (!answered->load())
            post_to_ui(self, [serial](FleetJobs& jobs) {
                jobs.on_sent(serial, Fleet::Result::failure("The printer was disconnected before the job went out."), StartProblem::None);
            });
    });

    auto work = [self = std::weak_ptr<FleetJobs*>(m_self), serial = job.serial, cancelled = job.cancelled, folder = job.folder, answered,
                 last_word, gcode = job.output.gcode_path, gcode_3mf = job.output.gcode_3mf_path, slots = job.slots,
                 slots_known = job.slots_known, request](Fleet::PrinterLink& link) mutable {
        Fleet::Result result;
        StartProblem  problem = StartProblem::None;
        try {
            const bool as_3mf = link.wants_3mf();
            request.file_path = as_3mf ? gcode_3mf : gcode;
            // The last status can be a while old. Somebody may have pressed print on the machine since,
            // or swapped a spool.
            problem = request.start ? start_problem(link.poll(), slots, slots_known) : store_problem(link.poll());
            if (problem != StartProblem::None)
                result = Fleet::Result::failure(describe(problem));
            else if (request.file_path.empty())
                // The queue keeps the one file this printer took when the job was queued.
                result = Fleet::Result::failure("This printer takes another kind of file now. Slice the job again.");
            else {
                request.remote_name += as_3mf ? ".gcode.3mf" : ".gcode";
                ProgressThrottle progress([&self, serial, start = request.start](double value) {
                    const Stage stage = start && value >= 1. ? Stage::Starting : Stage::Uploading;
                    post_to_ui(self, [serial, stage, value](FleetJobs& jobs) { jobs.on_progress(serial, stage, value); });
                });
                result = link.send(request, std::ref(progress), *cancelled);
            }
        } catch (const std::exception& ex) {
            result = Fleet::Result::failure(std::string("Sending failed: ") + ex.what());
        }
        answered->store(true);
        post_to_ui(self, [serial, result, problem](FleetJobs& jobs) { jobs.on_sent(serial, result, problem); });
    };
    if (!m_service.post(job.printer, std::move(work))) {
        answered->store(true);
        error = "It isn't connected any more.";
        return false;
    }
    remember_colors(job);
    m_head_wishes.erase(job.printer);
    m_maybe_started.erase(job.printer); // the printer was free, so that one never began
    job.stage    = Stage::Uploading;
    job.progress = 0;
    job.start    = start;
    job.error.clear();
    report(job);
    return true;
}

void FleetJobs::take_from_queue(const std::string& printer, const std::string& queued)
{
    std::string error;
    int         left = 0;
    const std::vector<QueuedJob> waiting = m_queue.jobs(printer);
    const auto                   job     = std::find_if(waiting.begin(), waiting.end(), [&queued](const QueuedJob& q) { return q.id == queued; });
    const bool                   listed  = job != waiting.end();
    if (!m_queue.take_copy(queued, left, error, listed))
        complain(printer, "It took the job, but the job is still in the queue. " + error);
    else if (listed)
        m_taken.insert_or_assign(printer, Taken{*job, FirstLayerWatch(job->title, job->seconds)});
    else if (left == 0)
        delete_queued_pictures(queued);
    report_queue(printer);
}

void FleetJobs::follow_taken(const std::string& printer, const Fleet::PrinterStatus& status)
{
    const auto found = m_taken.find(printer);
    if (found == m_taken.end())
        return;
    const FirstLayerWatch::Found what = found->second.watch.observe(status, std::time(nullptr));
    if (what == FirstLayerWatch::Found::Gone)
        let_go(printer);
    if (what != FirstLayerWatch::Found::Stopped)
        return;
    const QueuedJob job = std::move(found->second.job);
    m_taken.erase(found);
    std::string error;
    if (m_queue.give_back(job, error))
        complain(printer, job.title + " stopped before its first layer, so it is back in the queue.");
    else
        complain(printer, job.title + " stopped before its first layer and couldn't go back in the queue. " + error);
    report_queue(printer);
}

void FleetJobs::let_go(const std::string& printer)
{
    const auto found = m_taken.find(printer);
    if (found == m_taken.end())
        return;
    const QueuedJob job = std::move(found->second.job);
    m_taken.erase(found);
    const std::vector<QueuedJob> waiting = m_queue.jobs(printer);
    if (std::any_of(waiting.begin(), waiting.end(), [&job](const QueuedJob& other) { return other.id == job.id; }))
        return; // more copies of it still wait
    m_queue.drop_file(job);
    delete_queued_pictures(job.id);
}

void FleetJobs::delete_queued_pictures(const std::string& queued)
{
    m_picture_worker.add([folder = m_pictures.queued(queued)](const std::atomic<bool>&) { fs::remove_all(folder); });
}

void FleetJobs::on_running(const std::string& printer, const std::string& job_name)
{
    const auto found = m_maybe_started.find(printer);
    if (found == m_maybe_started.end())
        return;
    const bool too_late = std::chrono::steady_clock::now() > found->second.until;
    if (!too_late && !is_same_job(job_name, found->second.job.title))
        return;
    const Job job = std::move(found->second.job);
    m_maybe_started.erase(found);
    if (too_late)
        return;
    BOOST_LOG_TRIVIAL(info) << "Fleet: " << job.title << " did start, only later than expected";
    keep_picture(job);
    log_start(job);
    const std::vector<QueuedJob> waiting = m_queue.jobs(printer);
    if (std::any_of(waiting.begin(), waiting.end(), [&job](const QueuedJob& queued) { return queued.id == job.queued; }))
        take_from_queue(printer, job.queued);
}

void FleetJobs::on_sent(uint64_t serial, const Fleet::Result& result, StartProblem problem)
{
    Job* job = find(serial);
    if (job == nullptr)
        return;
    const std::string printer = job->printer, queued = job->queued;
    if (result.ok) {
        if (job->start) {
            keep_picture(*job);
            log_start(*job);
        }
        // Even after a cancel: the printer took the job before it noticed.
        end(*job, Stage::Done);
        if (!queued.empty())
            take_from_queue(printer, queued);
    } else if (job->cancelled->load() && !result.start_sent)
        end(*job, Stage::Cancelled);
    else if (problem != StartProblem::None) {
        if (!queued.empty() && problem != StartProblem::SpoolsChanged)
            end(*job, Stage::Cancelled); // it's still in the queue, for when the printer is free
        else {
            job->stage = Stage::Review;
            job->start = false;
            report(*job);
        }
        complain(printer, result.error);
    } else {
        if (result.start_sent)
            m_maybe_started[printer] = {*job, std::chrono::steady_clock::now() + MAY_STILL_START};
        // Also a cancel that came too late to stop the start. He has to read that it may still print.
        end(*job, Stage::Failed, result.error);
    }
    m_service.poll_soon(printer);
}

void FleetJobs::cancel(const std::string& printer)
{
    Job* job = find(printer);
    if (job == nullptr) {
        report_no_job(printer, Stage::Cancelled);
        return;
    }
    // The printer may already be starting it. on_sent() knows how that went.
    if (is_sending(printer))
        job->cancelled->store(true);
    else
        end(*job, Stage::Cancelled);
}

void FleetJobs::remember_colors(const Job& job)
{
    // A queued job was remembered when he queued it, and all its slots count as picked by hand.
    if (!job.queued.empty())
        return;
    remember_choices(job.match, job.picked_by_hand, m_colors);
    std::string error;
    if (!m_colors.save(m_colors_path, error))
        BOOST_LOG_TRIVIAL(warning) << "Fleet: the colours he chose weren't saved: " << error;
}

bool FleetJobs::put_in_queue(Job& job, bool level_bed, int copies, std::string& error)
{
    const std::shared_ptr<Fleet::PrinterLink> link = m_service.link(job.printer);
    if (link == nullptr) {
        error = "It isn't connected any more.";
        return false;
    }
    QueuedJob queued;
    queued.printer                = job.printer;
    queued.printer_preset         = job.printer_preset;
    queued.title                  = job.title;
    queued.project                = job.project_file;
    queued.plate                  = job.request.plate;
    queued.is_3mf                 = link->wants_3mf();
    queued.level_bed              = level_bed;
    queued.project_filament_count = job.project_filament_count;
    queued.seconds                = job.output.seconds;
    queued.grams                  = job.output.grams;
    queued.waste_grams            = job.output.waste_grams;
    queued.filament_changes       = job.output.filament_changes;
    queued.filaments              = job.output.filaments;
    queued.assignments            = job.match.assignments;
    queued.blind                  = job.slots.empty();
    queued.copies                 = std::clamp(copies, 1, FleetQueue::MAX_COPIES);
    queued.bed_type               = job.bed_type;
    queued.notes                  = job.notes;
    const std::string gcode       = queued.is_3mf ? job.output.gcode_3mf_path : job.output.gcode_path;
    if (!m_queue.add(std::move(queued), gcode, error))
        return false;
    remember_colors(job);
    m_head_wishes.erase(job.printer);
    if (const std::vector<QueuedJob> waiting = m_queue.jobs(job.printer); job.drawn != nullptr && !waiting.empty())
        m_picture_worker.add([drawn = job.drawn, to = m_pictures.queued(waiting.back().id), layers = job.output.layers](const std::atomic<bool>&) {
            copy_print(drawn->path() / PICTURES_NAME, to, layers);
        });
    return true;
}

void FleetJobs::add_to_queue(const std::vector<std::string>& printers, bool level_bed, const std::map<std::string, int>& copies)
{
    for (const std::string& printer : printers) {
        Job* job = find(printer);
        if (job == nullptr || job->stage != Stage::Review || !job->queued.empty() || must_ask_first(*job))
            continue;
        std::string error;
        const auto wanted = copies.find(printer);
        if (put_in_queue(*job, level_bed, wanted != copies.end() ? wanted->second : 1, error))
            end(*job, Stage::Queued);
        else {
            report(*job);
            complain(printer, error);
        }
        report_queue(printer);
    }
}

std::string FleetJobs::look_folder(const std::string& printer) const
{
    const auto it = m_jobs.find(printer);
    return it == m_jobs.end() ? std::string() : it->second.look;
}

bool FleetJobs::handle(const std::string& type, const json& message)
{
    const std::string printer = text_field(message, "printer");
    if (type == "job.check")
        check(int_field(message, "plate", 1));
    else if (type == "job.prepare")
        prepare(list_field(message, "printers"), int_field(message, "plate", 1));
    else if (type == "job.assign")
        assign(printer, int_field(message, "filament", -1), int_field(message, "unit", -1), int_field(message, "index", -1));
    else if (type == "job.send")
        // Without a clear yes it only uploads.
        send(list_field(message, "printers"), bool_field(message, "start", false), bool_field(message, "level_bed", true));
    else if (type == "job.cancel")
        cancel(printer);
    else if (type == "queue.add") {
        std::map<std::string, int> copies;
        if (const auto wanted = message.find("copies"); wanted != message.end() && wanted->is_object())
            for (const auto& [id, count] : wanted->items())
                if (count.is_number_integer())
                    copies[id] = count.get<int>();
        add_to_queue(list_field(message, "printers"), bool_field(message, "level_bed", true), copies);
    } else if (type == "queue.start")
        start_queued(printer, text_field(message, "job"));
    else if (type == "queue.move")
        move_queued(printer, text_field(message, "job"), int_field(message, "to", 0));
    else if (type == "queue.remove")
        remove_queued(printer, text_field(message, "job"));
    else
        return false;
    return true;
}

json FleetJobs::queue_json(const Fleet::PrinterRecord& record) const
{
    json list = json::array();
    for (const QueuedJob& job : m_queue.jobs(record.id))
        list.push_back(json{{"id", job.id},
                            {"title", job.title},
                            {"seconds", job.seconds},
                            {"grams", job.grams},
                            {"copies", job.copies},
                            {"problem", m_queue.problem_with(job, record.printer_preset)}});
    return list;
}

void FleetJobs::set_up_queued(Job& job, const QueuedJob& queued)
{
    job.serial                  = ++m_last_serial;
    job.printer                 = queued.printer;
    job.printer_preset          = queued.printer_preset;
    job.title                   = queued.title;
    job.project_file            = queued.project;
    job.queued                  = queued.id;
    job.progress                = 1.;
    job.stage                   = Stage::Review;
    job.project_filament_count  = queued.project_filament_count;
    job.request.plate           = queued.plate;
    job.output.ok               = true;
    job.output.filaments        = queued.filaments;
    job.output.seconds          = queued.seconds;
    job.output.grams            = queued.grams;
    job.output.waste_grams      = queued.waste_grams;
    job.output.filament_changes = queued.filament_changes;
    job.bed_type                = queued.bed_type;
    job.notes                   = queued.notes;
    (queued.is_3mf ? job.output.gcode_3mf_path : job.output.gcode_path) = m_queue.path_of(queued);
    // He agreed to all of these, so a spool that matches a little better by now doesn't take over.
    job.match.assignments = queued.assignments;
    for (const Fleet::SlotAssignment& assignment : queued.assignments)
        job.picked_by_hand.insert(assignment.filament.index);
}

void FleetJobs::start_queued(const std::string& printer, const std::string& id)
{
    const std::optional<Fleet::PrinterRecord> record = find_record(printer);
    if (!record) {
        complain(printer, "This printer is no longer in the list.");
        return;
    }
    if (Job* other = find(printer); other != nullptr && other->stage != Stage::Failed) {
        report(*other);
        complain(printer, "It already has a job open. Send that one, put it in the queue or cancel it first.");
        return;
    }
    const std::vector<QueuedJob> waiting = m_queue.jobs(printer);
    if (waiting.empty() || waiting.front().id != id) {
        report_queue(printer);
        complain(printer, "Its queue changed, so nothing was started. Check which job is next.");
        return;
    }
    const QueuedJob&           next    = waiting.front();
    const Fleet::PrinterStatus status  = m_service.status(printer);
    std::string                problem = m_queue.problem_with(next, record->printer_preset);
    if (problem.empty())
        // Only whether it is free and has read its slots. What is in them is compared below.
        problem = describe(start_problem(status, status.slots, !next.blind || status.slots_known));
    if (!problem.empty()) {
        report_queue(printer);
        complain(printer, problem);
        return;
    }

    m_jobs.erase(printer);
    Job& job = m_jobs[printer];
    set_up_queued(job, next);
    match(job, status);
    if (!is_still_agreed({next.assignments, {}, false}, next.blind, job.match, job.slots)) {
        report(job);
        complain(printer, "Other filament is loaded than when you queued this job. Check the colours, then start it.");
        return;
    }
    if (!Fleet::low_spools(job.match.assignments, [&](const Fleet::FilamentSlot& slot) { return grams_left(printer, slot); }).empty()) {
        report(job);
        complain(printer, "A spool may be too short for this one. Have a look, then start it.");
        return;
    }
    if (is_other_bed(job.bed_type, job.bed_seen)) {
        report(job);
        complain(printer, "The wrong build plate may be on it. Have a look, then start it.");
        return;
    }
    std::string error;
    if (!upload(job, true, next.level_bed, error)) {
        end(job, Stage::Cancelled);
        complain(printer, error);
    }
}

void FleetJobs::move_queued(const std::string& printer, const std::string& id, int to)
{
    std::string error;
    if (!m_queue.move(id, to, error))
        complain(printer, error);
    report_queue(printer);
}

void FleetJobs::remove_queued(const std::string& printer, const std::string& id)
{
    if (Job* job = find(printer); job != nullptr && job->queued == id) {
        if (is_sending(printer)) {
            complain(printer, "That job is being sent right now. Cancel the sending first.");
            return;
        }
        end(*job, Stage::Cancelled);
    }
    std::string error;
    if (m_queue.remove(id, error)) {
        // He doesn't want it any more, so a copy that is starting right now doesn't come back either.
        if (const auto taken = m_taken.find(printer); taken != m_taken.end() && taken->second.job.id == id)
            m_taken.erase(taken);
        delete_queued_pictures(id);
    } else
        complain(printer, error);
    report_queue(printer);
}

void FleetJobs::forget(const std::string& printer)
{
    std::string error;
    if (!m_queue.clear(printer, error))
        complain(printer, error);
    let_go(printer);
    m_head_wishes.erase(printer);
}

bool FleetJobs::is_sending(const std::string& printer) const
{
    const auto it = m_jobs.find(printer);
    return it != m_jobs.end() && (it->second.stage == Stage::Uploading || it->second.stage == Stage::Starting);
}

std::vector<std::pair<std::string, std::string>> FleetJobs::running() const
{
    std::vector<std::pair<std::string, std::string>> found;
    for (const Fleet::PrinterRecord& record : m_service.printers()) {
        const auto it = m_jobs.find(record.id);
        if (it == m_jobs.end())
            continue;
        switch (it->second.stage) {
        case Stage::Waiting: found.emplace_back(record.name, "waiting to be sliced"); break;
        case Stage::Slicing: found.emplace_back(record.name, "slicing"); break;
        case Stage::Uploading: found.emplace_back(record.name, "sending the file"); break;
        case Stage::Starting: found.emplace_back(record.name, "starting the print"); break;
        case Stage::Review:
        case Stage::Done:
        case Stage::Failed:
        case Stage::Cancelled:
        case Stage::Queued: break;
        }
    }
    return found;
}

}} // namespace Slic3r::GUI
