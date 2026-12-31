#include "PrintHistory.hpp"

#include "PlatePictureStore.hpp"
#include "libslic3r/FlushToDisk.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <system_error>
#include <thread>
#include <utility>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr std::size_t MOST_RUNS = 500;
constexpr std::size_t MOST_WITH_NOTES = 150; // the file is written again at every step of a print, so it has to stay small
// Not every printer ends on exactly 100 %.
constexpr double      AS_GOOD_AS_DONE = 0.98;
// A printer that got a job keeps talking about the last one until it has warmed up and levelled the bed.
constexpr std::time_t MAY_TAKE_TO_START = 15 * 60;
constexpr double      WORTH_SAVING      = 0.05; // so the file isn't written at every percent
// A backup or a virus scanner only has the file open for a moment.
constexpr int         READ_TRIES        = 3;
constexpr auto        READ_AGAIN_AFTER  = std::chrono::milliseconds(150);
constexpr int         MOST_DAMAGED      = 50;

// Empty when it can't be moved. An older damaged file stays, that one may be the better copy.
std::string move_aside(const std::string& path)
{
    std::string target = path + ".damaged";
    boost::system::error_code ignored;
    for (int number = 2; boost::filesystem::exists(target, ignored); ++number) {
        if (number > MOST_DAMAGED)
            return {};
        target = path + ".damaged." + std::to_string(number);
    }
    return rename_file(path, target) ? std::string() : target;
}

bool is_on(Fleet::PrinterState state)
{
    return state == Fleet::PrinterState::Preparing || state == Fleet::PrinterState::Printing || state == Fleet::PrinterState::Paused;
}

// Windows takes either slash and doesn't care about the case.
std::string file_key(const std::string& file) { return boost::to_lower_copy(boost::replace_all_copy(file, "\\", "/")); }

RunEnd end_from(const std::string& key)
{
    return key == "done" ? RunEnd::Done : key == "stopped" ? RunEnd::Stopped : RunEnd::Printing;
}

} // namespace

const char* to_key(RunEnd end)
{
    switch (end) {
    case RunEnd::Done: return "done";
    case RunEnd::Stopped: return "stopped";
    case RunEnd::Printing: break;
    }
    return "printing";
}

PrintRun* PrintHistory::running_on(const std::string& printer)
{
    const auto run = std::find_if(m_runs.rbegin(), m_runs.rend(),
                                  [&printer](const PrintRun& r) { return r.end == RunEnd::Printing && r.printer == printer; });
    return run == m_runs.rend() ? nullptr : &*run;
}

void PrintHistory::finish(PrintRun& run, RunEnd end, std::time_t now)
{
    run.end   = end;
    run.ended = now;
    if (end == RunEnd::Done)
        run.progress = 1;
}

void PrintHistory::start(PrintRun run)
{
    // It took another job, so whatever it did before is over.
    if (PrintRun* before = running_on(run.printer))
        finish(*before, before->progress >= AS_GOOD_AS_DONE ? RunEnd::Done : RunEnd::Stopped, run.started);
    if (run.id.empty())
        run.id = boost::uuids::to_string(boost::uuids::random_generator()());
    m_runs.push_back(std::move(run));
    if (m_runs.size() > MOST_WITH_NOTES)
        m_runs[m_runs.size() - MOST_WITH_NOTES - 1].notes.clear();
    if (m_runs.size() > MOST_RUNS)
        m_runs.erase(m_runs.begin(), m_runs.end() - MOST_RUNS);
}

bool PrintHistory::observe(const std::string& printer, const Fleet::PrinterStatus& status, std::time_t now)
{
    PrintRun* run = running_on(printer);
    if (run == nullptr)
        return false;
    const Fleet::PrinterState state = status.state;
    if (state == Fleet::PrinterState::Offline || state == Fleet::PrinterState::NeedsAuth || state == Fleet::PrinterState::Busy)
        return false; // says nothing about the print

    const bool same = is_same_job(status.job_name, run->title);
    if (is_on(state) && same) {
        const bool worth_saving = !run->seen || status.progress >= run->progress + WORTH_SAVING;
        run->seen               = true;
        if (worth_saving || status.progress >= AS_GOOD_AS_DONE)
            run->progress = std::max(run->progress, status.progress);
        return worth_saving;
    }
    if (!run->seen && now - run->started < MAY_TAKE_TO_START)
        return false;
    const bool done = !status.last_print_failed && ((same && state == Fleet::PrinterState::Finished) || run->progress >= AS_GOOD_AS_DONE);
    finish(*run, done ? RunEnd::Done : RunEnd::Stopped, now);
    return true;
}

std::vector<PrintRun> PrintHistory::of_project(const std::string& project, std::size_t most) const
{
    std::vector<PrintRun> runs;
    if (project.empty())
        return runs;
    const std::string key = file_key(project);
    for (auto run = m_runs.rbegin(); run != m_runs.rend() && runs.size() < most; ++run)
        if (file_key(run->project) == key)
            runs.push_back(*run);
    return runs;
}

std::vector<PrintRun> PrintHistory::latest(std::size_t most) const
{
    return std::vector<PrintRun>(m_runs.rbegin(), m_runs.rbegin() + std::ptrdiff_t(std::min(most, m_runs.size())));
}

std::optional<PrintRun> PrintHistory::find(const std::string& id) const
{
    const auto run = std::find_if(m_runs.begin(), m_runs.end(), [&id](const PrintRun& r) { return r.id == id; });
    return run == m_runs.end() ? std::nullopt : std::optional<PrintRun>(*run);
}

std::optional<PrintRun> PrintHistory::counterpart(const std::string& id) const
{
    const std::optional<PrintRun> run = find(id);
    if (!run || run->notes.empty() || run->end == RunEnd::Printing)
        return std::nullopt;
    std::optional<PrintRun> elsewhere;
    for (auto other = m_runs.rbegin(); other != m_runs.rend(); ++other) {
        if (other->title != run->title || other->notes.empty() || other->end == RunEnd::Printing || other->worked() == run->worked())
            continue;
        if (other->printer == run->printer)
            return *other;
        if (!elsewhere)
            elsewhere = *other;
    }
    return elsewhere;
}

bool PrintHistory::judge(const std::string& id, bool bad, const std::string& remark)
{
    for (PrintRun& run : m_runs)
        if (run.id == id) {
            run.bad    = bad;
            run.remark = remark;
            return true;
        }
    return false;
}

std::vector<Fleet::SpoolUse> PrintHistory::take_uncounted()
{
    std::vector<Fleet::SpoolUse> used;
    for (PrintRun& run : m_runs) {
        if (run.counted || run.end == RunEnd::Printing)
            continue;
        run.counted = true;
        for (const RunFilament& filament : run.filaments)
            if (!filament.spool.empty() && filament.grams * run.progress > 0)
                used.push_back({filament.spool, filament.grams * run.progress});
    }
    return used;
}

bool PrintHistory::load(const std::string& path, std::string& error)
{
    m_runs.clear();
    boost::system::error_code ignored;
    if (boost::filesystem::status(path, ignored).type() == boost::filesystem::file_not_found)
        return true;
    try {
        boost::nowide::ifstream file(path.c_str(), std::ios::binary);
        for (const json& entry : json::parse(file)) {
            PrintRun run;
            run.project      = entry.at("project").get<std::string>();
            run.title        = entry.at("title").get<std::string>();
            run.printer      = entry.at("printer").get<std::string>();
            run.printer_name = entry.at("printer_name").get<std::string>();
            run.grams        = entry.value("grams", 0.);
            run.started      = entry.at("started").get<std::time_t>();
            run.ended        = entry.value("ended", std::time_t(0));
            run.progress     = entry.value("progress", 0.);
            run.end          = end_from(entry.at("end").get<std::string>());
            run.seen         = entry.value("seen", false);
            // Prints from before there were spools have no id and nothing to count.
            run.id           = entry.value("id", run.printer + "-" + std::to_string(run.started));
            run.seconds      = entry.value("seconds", 0);
            run.notes        = entry.value("notes", Fleet::SliceNotes());
            run.counted      = entry.value("counted", false);
            run.bad          = entry.value("bad", false);
            run.remark       = entry.value("remark", std::string());
            for (const json& used : entry.value("filaments", json::array()))
                run.filaments.push_back({used.value("material", std::string()), used.value("color", std::string()), used.value("grams", 0.),
                                         used.value("spool", std::string())});
            m_runs.push_back(std::move(run));
        }
        return true;
    } catch (const std::exception& ex) {
        m_runs.clear();
        error = ex.what();
        return false;
    }
}

bool PrintHistory::save(const std::string& path, std::string& error) const
{
    json entries = json::array();
    for (const PrintRun& run : m_runs) {
        json filaments = json::array();
        for (const RunFilament& filament : run.filaments)
            filaments.push_back(json{{"material", filament.material}, {"color", filament.color}, {"grams", filament.grams}, {"spool", filament.spool}});
        entries.push_back(json{{"project", run.project}, {"title", run.title}, {"printer", run.printer}, {"printer_name", run.printer_name},
                               {"grams", run.grams}, {"started", run.started}, {"ended", run.ended}, {"progress", run.progress},
                               {"end", to_key(run.end)}, {"seen", run.seen}, {"id", run.id}, {"seconds", run.seconds},
                               {"filaments", std::move(filaments)}, {"notes", run.notes}, {"counted", run.counted}, {"bad", run.bad}, {"remark", run.remark}});
    }
    // Written next to it first: his PC may lose power in the middle of it.
    const std::string       draft = path + ".new";
    boost::nowide::ofstream file(draft.c_str(), std::ios::binary | std::ios::trunc);
    file << entries.dump(1, ' ', false, json::error_handler_t::replace);
    file.close();
    boost::system::error_code failed;
    const bool                written = file && flush_to_disk(draft);
    if (written)
        boost::filesystem::rename(draft, path, failed);
    if (written && !failed)
        return true;
    error = "can't write " + path + (failed ? ": " + failed.message() : "");
    return false;
}

void PrintHistory::add_older(PrintHistory older)
{
    for (PrintRun& run : older.m_runs)
        if (run.end == RunEnd::Printing && running_on(run.printer) != nullptr)
            finish(run, run.progress >= AS_GOOD_AS_DONE ? RunEnd::Done : RunEnd::Stopped, running_on(run.printer)->started);
    older.m_runs.insert(older.m_runs.end(), std::make_move_iterator(m_runs.begin()), std::make_move_iterator(m_runs.end()));
    m_runs = std::move(older.m_runs);
}

PrintLog::PrintLog(std::string path) : m_path(std::move(path)) { read(READ_TRIES); }

bool PrintLog::read(int tries)
{
    PrintHistory saved;
    std::string  error;
    bool         fine = saved.load(m_path, error);
    for (int attempt = 1; !fine && attempt < tries; ++attempt) {
        std::this_thread::sleep_for(READ_AGAIN_AFTER);
        fine = saved.load(m_path, error);
    }
    if (!fine) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: the print history can't be read: " << error;
        const std::string kept = move_aside(m_path);
        m_error = kept.empty() ? "Your print history couldn't be read. Close other programs that use this file: " + m_path :
                                 "Your print history was damaged and starts empty now. The old file is " + kept;
        if (kept.empty())
            return false;
    }
    m_history.add_older(std::move(saved));
    m_was_read = true;
    return true;
}

std::string PrintLog::take_error()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return std::exchange(m_error, {});
}

void PrintLog::start(PrintRun run)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_history.start(std::move(run));
    save();
}

bool PrintLog::observe(const std::string& printer, const Fleet::PrinterStatus& status)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_history.observe(printer, status, std::time(nullptr)))
        return false;
    save();
    return true;
}

std::vector<PrintRun> PrintLog::of_project(const std::string& project, std::size_t most) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_history.of_project(project, most);
}

std::vector<PrintRun> PrintLog::latest(std::size_t most) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_history.latest(most);
}

std::optional<PrintRun> PrintLog::find(const std::string& id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_history.find(id);
}

std::optional<PrintRun> PrintLog::counterpart(const std::string& id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_history.counterpart(id);
}

bool PrintLog::judge(const std::string& id, bool bad, const std::string& remark)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_history.judge(id, bad, remark))
        return false;
    save();
    return true;
}

std::vector<Fleet::SpoolUse> PrintLog::take_uncounted()
{
    std::lock_guard<std::mutex>  lock(m_mutex);
    std::vector<Fleet::SpoolUse> used = m_history.take_uncounted();
    // Saved before they are taken off the spools: losing power in between then misses one print, it doesn't count it twice.
    if (!used.empty())
        save();
    return used;
}

void PrintLog::save()
{
    if (!m_was_read && !read(1))
        return;
    std::string error;
    if (!m_history.save(m_path, error))
        BOOST_LOG_TRIVIAL(warning) << "Fleet: the print history wasn't saved: " << error;
}

}} // namespace Slic3r::GUI
