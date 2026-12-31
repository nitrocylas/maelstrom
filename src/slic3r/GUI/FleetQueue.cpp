#include "FleetQueue.hpp"

#include "PlatePictureStore.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <exception>
#include <ios>
#include <iterator>
#include <set>
#include <stdexcept>
#include <system_error>
#include <utility>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr int            FILE_VERSION       = 1;
constexpr std::uintmax_t MAX_FILE_BYTES     = 4 * 1024 * 1024; // a few kilobytes per job, so anything near this isn't ours
constexpr std::size_t    ID_LENGTH          = 36;
constexpr double         ORPHAN_AGE_SECONDS = 24 * 60 * 60; // a younger one may be on its way into another window's queue
constexpr double         SETTLED_SECONDS    = 30; // free for this long, it isn't just between two steps of its start
constexpr const char*    LIST_NAME          = "queue.json";
constexpr const char*    DAMAGED_SUFFIX     = ".damaged";
constexpr const char*    GCODE_ENDING       = ".gcode";
constexpr const char*    GCODE_3MF_ENDING   = ".gcode.3mf";
constexpr const char*    GONE               = "That job is no longer in the queue.";

// The id becomes a file name that gets deleted one day, so one that was edited in the file must
// not lead anywhere else.
bool is_job_id(const std::string& id)
{
    return id.size() == ID_LENGTH && std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isxdigit(c) != 0 || c == '-'; });
}

bool is_job_file(const std::string& name)
{
    if (name.size() <= ID_LENGTH || !is_job_id(name.substr(0, ID_LENGTH)))
        return false;
    const std::string ending = name.substr(ID_LENGTH);
    return ending == GCODE_ENDING || ending == GCODE_3MF_ENDING;
}

std::string file_name(const QueuedJob& job) { return job.id + (job.is_3mf ? GCODE_3MF_ENDING : GCODE_ENDING); }

json to_file_json(const Fleet::ProjectFilament& filament)
{
    return json{{"index", filament.index}, {"material", filament.material}, {"color", filament.color}, {"grams", filament.grams},
                {"head", filament.head}};
}

// These throw on anything unexpected, read() turns that into one message.
Fleet::ProjectFilament filament_from_json(const json& entry)
{
    Fleet::ProjectFilament filament;
    filament.index    = entry.at("index").get<int>();
    filament.material = entry.at("material").get<std::string>();
    filament.color    = entry.at("color").get<std::string>();
    filament.grams    = entry.value("grams", 0.);
    filament.head     = entry.value("head", -1);
    return filament;
}

Fleet::FilamentSlot slot_from_json(const json& entry)
{
    Fleet::FilamentSlot slot;
    slot.unit              = entry.at("unit").get<int>();
    slot.index             = entry.at("index").get<int>();
    slot.label             = entry.value("label", std::string());
    slot.loaded            = entry.at("loaded").get<bool>();
    slot.external          = entry.value("external", false);
    slot.material          = entry.at("material").get<std::string>();
    slot.name              = entry.value("name", std::string());
    slot.color             = entry.at("color").get<std::string>();
    slot.remaining_percent = entry.value("remaining_percent", -1);
    slot.head              = entry.value("head", -1);
    return slot;
}

json to_file_json(const QueuedJob& job)
{
    json filaments = json::array(), assignments = json::array();
    for (const Fleet::ProjectFilament& filament : job.filaments)
        filaments.push_back(to_file_json(filament));
    for (const Fleet::SlotAssignment& assignment : job.assignments)
        assignments.push_back(json{{"filament", to_file_json(assignment.filament)}, {"slot", Fleet::to_json(assignment.slot)}});

    json entry;
    entry["id"]                     = job.id;
    entry["printer"]                = job.printer;
    entry["printer_preset"]         = job.printer_preset;
    entry["title"]                  = job.title;
    entry["project"]                = job.project;
    entry["plate"]                  = job.plate;
    entry["is_3mf"]                 = job.is_3mf;
    entry["level_bed"]              = job.level_bed;
    entry["project_filament_count"] = job.project_filament_count;
    entry["seconds"]                = job.seconds;
    entry["grams"]                  = job.grams;
    entry["waste_grams"]            = job.waste_grams;
    entry["filament_changes"]       = job.filament_changes;
    entry["filaments"]              = std::move(filaments);
    entry["assignments"]            = std::move(assignments);
    entry["blind"]                  = job.blind;
    entry["copies"]                 = job.copies;
    entry["bed_type"]               = job.bed_type;
    entry["notes"]                  = job.notes;
    return entry;
}

QueuedJob job_from_json(const json& entry)
{
    QueuedJob job;
    job.id = entry.at("id").get<std::string>();
    if (!is_job_id(job.id))
        throw std::runtime_error("a job has a bad id");
    job.printer                = entry.at("printer").get<std::string>();
    job.printer_preset         = entry.at("printer_preset").get<std::string>();
    job.title                  = entry.at("title").get<std::string>();
    job.project                = entry.value("project", std::string());
    job.plate                  = entry.at("plate").get<int>();
    job.is_3mf                 = entry.at("is_3mf").get<bool>();
    job.level_bed              = entry.value("level_bed", true);
    job.project_filament_count = entry.at("project_filament_count").get<int>();
    job.seconds                = entry.value("seconds", 0);
    job.grams                  = entry.value("grams", 0.);
    job.waste_grams            = entry.value("waste_grams", -1.);
    job.filament_changes       = entry.value("filament_changes", -1);
    for (const json& filament : entry.at("filaments"))
        job.filaments.push_back(filament_from_json(filament));
    for (const json& assignment : entry.at("assignments"))
        job.assignments.push_back({filament_from_json(assignment.at("filament")), slot_from_json(assignment.at("slot"))});
    job.blind  = entry.at("blind").get<bool>();
    job.copies = std::clamp(entry.value("copies", 1), 1, FleetQueue::MAX_COPIES);
    job.bed_type = entry.value("bed_type", std::string());
    job.notes    = entry.value("notes", Fleet::SliceNotes());
    return job;
}

bool move_file(const std::string& from, const std::string& to)
{
    boost::system::error_code ec;
    fs::rename(from, to, ec);
    if (!ec)
        return true;
    // The temp folder can be on another drive.
    fs::copy_file(from, to, ec);
    boost::system::error_code ignored; // what stays behind is cleaned up later
    if (ec) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: a sliced file couldn't be moved: " << ec.message();
        fs::remove(to, ignored);
        return false;
    }
    fs::remove(from, ignored);
    return true;
}

} // namespace

FirstLayerWatch::Found FirstLayerWatch::observe(const Fleet::PrinterStatus& status, std::time_t now)
{
    using Fleet::PrinterState;
    if (status.state == PrinterState::Offline || status.state == PrinterState::NeedsAuth || status.state == PrinterState::Busy)
        return Found::Waiting;
    if (Fleet::can_start_job(status.state)) {
        if (!m_waited)
            return Found::Waiting; // still from before the start
        // Out of sight for longer, it may have printed the whole thing in the meantime.
        const bool too_soon_to_be_done = std::difftime(now, *m_waited) < m_seconds / 2.;
        const bool broke_off           = status.state == PrinterState::Idle || status.last_print_failed;
        if (!broke_off || !too_soon_to_be_done)
            return Found::Gone;
        if (!m_free)
            m_free = now;
        return std::difftime(now, *m_free) >= SETTLED_SECONDS ? Found::Stopped : Found::Waiting;
    }
    m_free.reset();
    if (!is_same_job(status.job_name, m_title))
        return m_waited ? Found::Gone : Found::Waiting;
    // While it prepares, these can be left over from the print before.
    if (status.state != PrinterState::Preparing && (status.layer > 0 || status.progress > 0))
        return Found::Gone;
    m_waited = now;
    return Found::Waiting;
}

FleetQueue::FleetQueue(std::string folder) : m_folder(std::move(folder)), m_path((fs::path(m_folder) / LIST_NAME).string()) {}

bool FleetQueue::load(std::string& error)
{
    if (!read(error))
        return false;
    delete_orphans();
    return true;
}

bool FleetQueue::read(std::string& error)
{
    boost::system::error_code ec;
    const fs::file_type       type = fs::status(m_path, ec).type();
    if (type == fs::file_not_found) {
        m_jobs.clear();
        return true;
    }

    std::string text;
    {
        boost::nowide::ifstream file(m_path.c_str(), std::ios::binary);
        if (!file) {
            // Most likely another program has it open for a moment, so it isn't called damaged.
            error = "The queue couldn't be read. Close other programs that use this file, then try again: " + m_path;
            return false;
        }
        if (fs::file_size(m_path, ec) <= MAX_FILE_BYTES && !ec)
            text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    try {
        const json root = json::parse(text);
        if (root.at("version").get<int>() > FILE_VERSION)
            throw std::runtime_error("written by a newer version");
        std::vector<QueuedJob> jobs;
        for (const json& entry : root.at("jobs"))
            jobs.push_back(job_from_json(entry));
        m_jobs = std::move(jobs);
        return true;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: " << m_path << ": " << ex.what();
    }

    // The jobs can be sliced again, so this doesn't have to block the queue until somebody repairs it.
    m_jobs.clear();
    const std::string aside = m_path + DAMAGED_SUFFIX;
    if (const std::error_code failed = rename_file(m_path, aside)) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: " << m_path << " couldn't be put aside: " << failed.message();
        error = "The queue is damaged. Delete this file, then try again: " + m_path;
    } else
        error = "The queue was damaged and starts empty now. Slice the jobs that were in it again. The old list is in " + aside;
    return false;
}

bool FleetQueue::save(std::string& error) const
{
    json root;
    root["version"] = FILE_VERSION;
    root["jobs"]    = json::array();
    for (const QueuedJob& job : m_jobs)
        root["jobs"].push_back(to_file_json(job));

    const std::error_code failed = write_file_atomically(m_path, root.dump(2, ' ', false, json::error_handler_t::replace), true);
    if (!failed)
        return true;
    BOOST_LOG_TRIVIAL(error) << "Fleet: cannot write " << m_path << ": " << failed.message();
    error = "The queue couldn't be saved. Check that the disk isn't full and this file isn't read-only: " + m_path;
    return false;
}

bool FleetQueue::replace_jobs(std::vector<QueuedJob> jobs, std::string& error)
{
    m_jobs.swap(jobs);
    if (save(error))
        return true;
    m_jobs.swap(jobs);
    return false;
}

std::vector<QueuedJob> FleetQueue::jobs(const std::string& printer) const
{
    std::vector<QueuedJob> found;
    std::copy_if(m_jobs.begin(), m_jobs.end(), std::back_inserter(found), [&printer](const QueuedJob& job) { return job.printer == printer; });
    return found;
}

bool FleetQueue::add(QueuedJob job, const std::string& gcode_path, std::string& error)
{
    if (!read(error))
        return false;
    if (jobs(job.printer).size() >= MAX_JOBS) {
        error = "Its queue is full. Print or remove one of the " + std::to_string(MAX_JOBS) + " jobs first.";
        return false;
    }

    boost::system::error_code ec;
    fs::create_directories(m_folder, ec); // if this fails, so does the move below
    job.id                 = boost::uuids::to_string(boost::uuids::random_generator()());
    const std::string kept = path_of(job);
    if (!move_file(gcode_path, kept)) {
        error = "The sliced file couldn't be put in the queue. Check that the disk isn't full: " + m_folder;
        return false;
    }

    std::vector<QueuedJob> longer = m_jobs;
    longer.push_back(std::move(job));
    if (replace_jobs(std::move(longer), error))
        return true;
    if (!move_file(kept, gcode_path))
        error += " Slice it again.";
    return false;
}

bool FleetQueue::move(const std::string& id, int to, std::string& error)
{
    if (!read(error))
        return false;
    const auto found = std::find_if(m_jobs.begin(), m_jobs.end(), [&id](const QueuedJob& job) { return job.id == id; });
    if (found == m_jobs.end()) {
        error = GONE;
        return false;
    }
    const QueuedJob        job  = *found;
    std::vector<QueuedJob> mine = jobs(job.printer);
    mine.erase(std::find_if(mine.begin(), mine.end(), [&id](const QueuedJob& other) { return other.id == id; }));
    mine.insert(mine.begin() + std::clamp(to, 0, int(mine.size())), job);

    std::vector<QueuedJob> sorted = m_jobs;
    auto                   next   = mine.begin();
    for (QueuedJob& place : sorted)
        if (place.printer == job.printer)
            place = *next++;
    return replace_jobs(std::move(sorted), error);
}

bool FleetQueue::remove(const std::string& id, std::string& error)
{
    if (!read(error))
        return false;
    const auto found = std::find_if(m_jobs.begin(), m_jobs.end(), [&id](const QueuedJob& job) { return job.id == id; });
    if (found == m_jobs.end())
        return true;
    const QueuedJob        job  = *found;
    std::vector<QueuedJob> rest = m_jobs;
    rest.erase(rest.begin() + (found - m_jobs.begin()));
    // The list first. A file nobody knows is cleaned up one day, a job without its file is no use.
    if (!replace_jobs(std::move(rest), error))
        return false;
    delete_file(job);
    return true;
}

bool FleetQueue::take_copy(const std::string& id, int& left, std::string& error, bool keep_file)
{
    left = 0;
    if (!read(error))
        return false;
    const auto found = std::find_if(m_jobs.begin(), m_jobs.end(), [&id](const QueuedJob& job) { return job.id == id; });
    const bool is_last = found == m_jobs.end() || found->copies <= 1;
    if (is_last && (found == m_jobs.end() || !keep_file))
        return remove(id, error);
    std::vector<QueuedJob> jobs = m_jobs;
    if (is_last) {
        jobs.erase(jobs.begin() + (found - m_jobs.begin()));
        return replace_jobs(std::move(jobs), error);
    }
    left = --jobs[std::size_t(found - m_jobs.begin())].copies;
    return replace_jobs(std::move(jobs), error);
}

bool FleetQueue::give_back(QueuedJob job, std::string& error)
{
    if (!read(error))
        return false;
    std::vector<QueuedJob> jobs  = m_jobs;
    const auto             found = std::find_if(jobs.begin(), jobs.end(), [&job](const QueuedJob& other) { return other.id == job.id; });
    if (found != jobs.end())
        found->copies = std::min(found->copies + 1, MAX_COPIES);
    else {
        boost::system::error_code ec;
        if (!fs::is_regular_file(path_of(job), ec)) {
            error = "Its sliced file is gone. Slice it again.";
            return false;
        }
        job.copies = 1;
        jobs.insert(jobs.begin(), std::move(job));
    }
    return replace_jobs(std::move(jobs), error);
}

void FleetQueue::drop_file(const QueuedJob& job)
{
    std::string error;
    if (!read(error)) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: a sent file stays for now: " << error;
        return;
    }
    if (std::none_of(m_jobs.begin(), m_jobs.end(), [&job](const QueuedJob& other) { return other.id == job.id; }))
        delete_file(job);
}

bool FleetQueue::clear(const std::string& printer, std::string& error)
{
    if (!read(error))
        return false;
    const std::vector<QueuedJob> dropped = jobs(printer);
    if (dropped.empty())
        return true;
    std::vector<QueuedJob> rest;
    std::copy_if(m_jobs.begin(), m_jobs.end(), std::back_inserter(rest), [&printer](const QueuedJob& job) { return job.printer != printer; });
    if (!replace_jobs(std::move(rest), error))
        return false;
    for (const QueuedJob& job : dropped)
        delete_file(job);
    return true;
}

std::string FleetQueue::path_of(const QueuedJob& job) const { return (fs::path(m_folder) / file_name(job)).string(); }

std::string FleetQueue::problem_with(const QueuedJob& job, const std::string& printer_preset) const
{
    boost::system::error_code ec;
    if (!fs::is_regular_file(path_of(job), ec))
        return "Its sliced file is gone. Remove it and slice it again.";
    if (job.printer_preset != printer_preset)
        return "It was sliced for another printer preset. Remove it and slice it again.";
    return {};
}

void FleetQueue::delete_file(const QueuedJob& job) const
{
    boost::system::error_code ec;
    fs::remove(path_of(job), ec);
    if (ec)
        BOOST_LOG_TRIVIAL(warning) << "Fleet: a queued file couldn't be deleted: " << ec.message();
}

void FleetQueue::delete_orphans() const
{
    std::set<std::string> known;
    for (const QueuedJob& job : m_jobs)
        known.insert(file_name(job));

    boost::system::error_code ec;
    std::vector<fs::path>     orphans;
    for (fs::directory_iterator it(m_folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (!is_job_file(name) || known.count(name) > 0)
            continue;
        boost::system::error_code unknown_age;
        const std::time_t         written = fs::last_write_time(it->path(), unknown_age);
        if (!unknown_age && std::difftime(std::time(nullptr), written) > ORPHAN_AGE_SECONDS)
            orphans.push_back(it->path());
    }
    for (const fs::path& orphan : orphans) {
        fs::remove(orphan, ec);
        if (ec)
            BOOST_LOG_TRIVIAL(warning) << "Fleet: an old queued file couldn't be deleted: " << ec.message();
    }
}

}} // namespace Slic3r::GUI
