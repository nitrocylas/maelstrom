#include "FleetService.hpp"

#include "SpeedHold.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/trim.hpp>
#include <boost/log/trivial.hpp>

#include "libslic3r/Thread.hpp"
#include "libslic3r/format.hpp"
#include "slic3r/GUI/I18N.hpp"

namespace Slic3r::Fleet {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

constexpr std::chrono::seconds WATCHED_INTERVAL         = 2s;
constexpr std::chrono::seconds BACKGROUND_INTERVAL      = 30s;
// Colour changes can come twice a minute, half a minute at the wrong speed would be most of the print.
constexpr std::chrono::seconds HOLDING_SPEED_INTERVAL   = 4s;
// The code stays wrong until the user changes it, and some printers lock out a client that keeps trying.
constexpr std::chrono::seconds NEEDS_AUTH_INTERVAL      = 60s;
constexpr std::chrono::seconds OFFLINE_FIRST_RETRY      = 5s;
constexpr std::chrono::seconds OFFLINE_WATCHED_LIMIT    = 60s;
constexpr std::chrono::seconds OFFLINE_BACKGROUND_LIMIT = 300s;

// Nobody queues this many on purpose. It stops a stuck printer from collecting work forever.
constexpr std::size_t MAX_QUEUED_TASKS = 32;

// CONTROL_TIMEOUT_MS in resources/web/fleet/js/rows.js. After that the page has told him that
// nothing happened and given the button back.
constexpr std::chrono::seconds CONTROL_LIMIT = 20s;
// About one poll. Within that time it can't have become another print.
constexpr std::chrono::seconds CONTROL_IS_FRESH = 2s;

std::chrono::seconds poll_interval(PrinterState state, int failures, bool watched)
{
    if (state == PrinterState::NeedsAuth)
        return NEEDS_AUTH_INTERVAL;
    if (state == PrinterState::Offline) {
        const std::chrono::seconds limit = watched ? OFFLINE_WATCHED_LIMIT : OFFLINE_BACKGROUND_LIMIT;
        std::chrono::seconds       wait  = watched ? OFFLINE_FIRST_RETRY : BACKGROUND_INTERVAL;
        for (int i = 1; i < failures && wait < limit; ++i)
            wait *= 2;
        return std::min(wait, limit);
    }
    return watched ? WATCHED_INTERVAL : BACKGROUND_INTERVAL;
}

PrinterStatus offline_status(std::string message)
{
    PrinterStatus status;
    status.message = std::move(message);
    return status;
}

// Set on the worker threads, which must not wait for a worker: it could be themselves.
thread_local bool t_is_worker = false;

void trim_input(PrinterRecord& record)
{
    for (std::string* field : {&record.name, &record.host, &record.serial, &record.access_code})
        boost::algorithm::trim(*field);
    if (record.name.empty())
        record.name = record.host;
}

// Empty when the record is fine to save.
std::string problem_with(const PrinterRecord& record, const std::vector<PrinterRecord>& fleet)
{
    if (record.host.empty())
        return _u8L("Enter the printer's IP address or host name.");
    // One print server can run several printers, so a shared address is only wrong for the others.
    if (record.kind == LinkKind::SendOnly)
        return {};
    for (const PrinterRecord& other : fleet)
        if (other.id != record.id && other.kind == record.kind && other.host == record.host)
            return Slic3r::format(_u8L("A printer with this address is already in the list: %1%"), other.name);
    return {};
}

bool needs_new_link(const PrinterRecord& before, const PrinterRecord& after)
{
    return before.kind != after.kind || before.host != after.host || before.serial != after.serial ||
           before.access_code != after.access_code || before.host_type != after.host_type || before.printer_preset != after.printer_preset;
}

} // namespace

// One printer's thread and everything it touches. The thread never looks at the service, only
// at this, so a removed printer can finish a slow request on its own while the UI moves on.
//
// Lock order is the service's mutex, then a worker's. Links, tasks and the listener are always
// called with neither held.
struct FleetService::Worker
{
    using Map = std::map<std::string, std::shared_ptr<Worker>>;

    std::string   id;
    PrinterRecord record;
    Corrector     corrector;
    std::thread   thread;
    SpeedHold     speed; // only the thread itself uses it

    std::mutex                   mutex; // guards everything below
    std::condition_variable      changed;
    std::shared_ptr<PrinterLink> link;
    std::shared_ptr<Worker>      predecessor; // the same printer's old connection, which has to be gone first
    std::deque<Task>             tasks;
    Listeners                    listeners;
    PrinterStatus                status;
    Clock::time_point            next_poll = Clock::now();
    int                          failures  = 0;
    bool                         watched   = false;
    bool                         poll_now  = true;
    bool                         notifying = false;
    bool                         stopping  = false;
    bool                         finished  = false;

    void run();
    void wait_for_predecessor();
    void poll_once(PrinterLink& printer);
    void keep_speed(PrinterLink& printer, const PrinterStatus& fresh);
    void run_task(PrinterLink& printer, const Task& task);
    void publish(const PrinterStatus& fresh);
    void retire();
    void set_listener(const StatusFn& fn, Listener who);
    void finish();

    static std::shared_ptr<Worker>              park(Map& workers, const std::string& id);
    static std::vector<std::shared_ptr<Worker>> take_finished(Map& workers);
    static void                                 join(const std::vector<std::shared_ptr<Worker>>& workers);
};

void FleetService::Worker::run()
{
    t_is_worker = true;
    set_current_thread_name("fleet_printer");
    wait_for_predecessor();

    std::shared_ptr<PrinterLink> printer;
    {
        std::lock_guard<std::mutex> lock(mutex);
        printer = link;
    }

    for (;;) {
        Task task;
        {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait_until(lock, next_poll, [this] { return stopping || poll_now || !tasks.empty(); });
            if (stopping)
                break;
            if (!tasks.empty()) {
                task = std::move(tasks.front());
                tasks.pop_front();
            }
            // Cleared before polling, so a poll_soon() that comes in meanwhile still counts. After a
            // task it's set: the printer has most likely just changed state.
            poll_now = static_cast<bool>(task);
        }
        if (task)
            run_task(*printer, task);
        else
            poll_once(*printer);
    }

    printer.reset();
    finish();
}

void FleetService::Worker::wait_for_predecessor()
{
    std::shared_ptr<Worker> old;
    {
        std::lock_guard<std::mutex> lock(mutex);
        old = std::move(predecessor);
        predecessor.reset();
    }
    if (!old)
        return;
    // Some printers only talk to one client at a time. This ends: the old one has been told to stop.
    std::unique_lock<std::mutex> lock(old->mutex);
    old->changed.wait(lock, [&old] { return old->finished; });
}

void FleetService::Worker::poll_once(PrinterLink& printer)
{
    PrinterStatus fresh;
    try {
        fresh = printer.poll();
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: polling " << id << " failed: " << ex.what();
        fresh = offline_status(_u8L("Lost contact with the printer. Trying again."));
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: polling " << id << " failed";
        fresh = offline_status(_u8L("Lost contact with the printer. Trying again."));
    }
    if (corrector)
        corrector(record, fresh);
    publish(fresh);
    keep_speed(printer, fresh);
    {
        std::lock_guard<std::mutex> lock(mutex);
        failures                  = fresh.state == PrinterState::Offline ? failures + 1 : 0;
        std::chrono::seconds wait = poll_interval(fresh.state, failures, watched);
        if (speed.is_holding() && is_job_active(fresh.state))
            wait = std::min(wait, HOLDING_SPEED_INTERVAL);
        next_poll = Clock::now() + wait;
    }
}

void FleetService::Worker::keep_speed(PrinterLink& printer, const PrinterStatus& fresh)
{
    const std::optional<double> wanted = speed.put_back(fresh);
    if (!wanted)
        return;
    const Result result = [&] {
        try {
            return printer.adjust(SettingKind::Speed, 0, *wanted);
        } catch (const std::exception& ex) {
            return Result::failure(ex.what());
        }
    }();
    if (result.ok)
        speed.choose(fresh.job_name, *wanted); // it works, so start counting attempts from zero
    else
        BOOST_LOG_TRIVIAL(info) << "Fleet: the speed of " << id << " couldn't be put back yet: " << result.error;
}

void FleetService::Worker::run_task(PrinterLink& printer, const Task& task)
{
    try {
        task(printer);
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: a task for " << id << " failed: " << ex.what();
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: a task for " << id << " failed";
    }
}

void FleetService::Worker::publish(const PrinterStatus& fresh)
{
    Listeners to_notify;
    bool      anybody = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping)
            return;
        status    = fresh;
        to_notify = listeners;
        anybody   = std::any_of(to_notify.begin(), to_notify.end(), [](const StatusFn& fn) { return static_cast<bool>(fn); });
        notifying = anybody;
    }
    if (!anybody)
        return;
    for (StatusFn& notify : to_notify) {
        if (!notify)
            continue;
        try {
            notify(id, fresh);
        } catch (const std::exception& ex) {
            BOOST_LOG_TRIVIAL(error) << "Fleet: the status listener failed: " << ex.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "Fleet: the status listener failed";
        }
        notify = nullptr; // whatever it captured is gone before set_listener() returns
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        notifying = false;
    }
    changed.notify_all();
}

// Asks the thread to end and returns at once. Tasks that haven't started are dropped.
void FleetService::Worker::retire()
{
    std::shared_ptr<PrinterLink> printer;
    std::deque<Task>             dropped; // destroyed outside the lock, they can own anything
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping)
            return;
        stopping = true;
        dropped.swap(tasks);
        printer = link;
    }
    changed.notify_all();
    if (!printer)
        return;
    try {
        printer->stop();
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: stopping " << id << " failed: " << ex.what();
    }
}

// Once this returns the old listener isn't running any more, so the page behind it can be destroyed.
void FleetService::Worker::set_listener(const StatusFn& fn, Listener who)
{
    StatusFn                     old;
    std::unique_lock<std::mutex> lock(mutex);
    StatusFn&                    listener = listeners[static_cast<std::size_t>(who)];
    old.swap(listener);
    listener = fn;
    if (!t_is_worker)
        changed.wait(lock, [this] { return !notifying; });
}

// The last thing the thread does. The connection is freed here and not when the next change to
// the list sweeps this worker up.
void FleetService::Worker::finish()
{
    std::shared_ptr<PrinterLink> printer;
    {
        std::lock_guard<std::mutex> lock(mutex);
        printer = std::move(link);
        link.reset();
    }
    printer.reset();
    {
        std::lock_guard<std::mutex> lock(mutex);
        finished = true;
    }
    changed.notify_all();
}

// Frees the id but keeps the worker in the map, so that the destructor still joins it.
std::shared_ptr<FleetService::Worker> FleetService::Worker::park(Map& workers, const std::string& id)
{
    static std::atomic<unsigned> serial{0};

    auto node = workers.extract(id);
    if (node.empty())
        return nullptr;
    std::shared_ptr<Worker> parked = node.mapped();
    node.key()                     = id + "#" + std::to_string(serial++);
    workers.insert(std::move(node));
    return parked;
}

std::vector<std::shared_ptr<FleetService::Worker>> FleetService::Worker::take_finished(Map& workers)
{
    std::vector<std::shared_ptr<Worker>> done;
    for (auto it = workers.begin(); it != workers.end();) {
        bool over = false;
        {
            std::lock_guard<std::mutex> lock(it->second->mutex);
            over = it->second->stopping && it->second->finished;
        }
        if (over) {
            done.push_back(std::move(it->second));
            it = workers.erase(it);
        } else {
            ++it;
        }
    }
    return done;
}

void FleetService::Worker::join(const std::vector<std::shared_ptr<Worker>>& workers)
{
    for (const std::shared_ptr<Worker>& worker : workers)
        if (worker->thread.joinable())
            worker->thread.join();
}

FleetService::FleetService(std::string store_path, LinkFactory factory) : m_factory(std::move(factory)), m_store(std::move(store_path)) {}

FleetService::~FleetService()
{
    std::vector<std::shared_ptr<Worker>> workers;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& entry : m_workers)
            workers.push_back(entry.second);
    }
    // All of them first, so the wait is as long as the slowest printer and not the sum.
    for (const std::shared_ptr<Worker>& worker : workers)
        worker->retire();
    // Without the mutex: a listener that is still running may be asking for a status.
    Worker::join(workers);
}

bool FleetService::start(std::string& error)
{
    std::vector<PrinterRecord> records;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_workers.empty())
            return true;
        if (!m_store.load(error))
            return false;
        records = m_store.printers();
    }
    for (const PrinterRecord& record : records)
        launch(record);
    return true;
}

// Don't call this while holding a lock the listener needs: it waits for a call that is already running.
void FleetService::set_status_listener(StatusFn fn, Listener who)
{
    std::vector<std::shared_ptr<Worker>> workers;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_listeners[static_cast<std::size_t>(who)] = fn;
        for (const auto& entry : m_workers)
            workers.push_back(entry.second);
    }
    for (const std::shared_ptr<Worker>& worker : workers)
        worker->set_listener(fn, who);
}

std::vector<PrinterRecord> FleetService::printers() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_store.printers();
}

PrinterStatus FleetService::status(const std::string& id) const
{
    const std::shared_ptr<Worker> found = worker(id);
    if (!found)
        return {};
    std::lock_guard<std::mutex> lock(found->mutex);
    return found->status;
}

std::shared_ptr<PrinterLink> FleetService::link(const std::string& id) const
{
    const std::shared_ptr<Worker> found = worker(id);
    if (!found)
        return nullptr;
    std::lock_guard<std::mutex> lock(found->mutex);
    return found->link;
}

std::string FleetService::add(PrinterRecord record, std::string& error)
{
    trim_input(record);
    record.id.clear();
    PrinterRecord saved;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        error = problem_with(record, m_store.printers());
        if (!error.empty())
            return {};
        const FleetStore  before = m_store;
        const std::string id     = m_store.add(std::move(record));
        if (!m_store.save(error)) {
            m_store = before;
            return {};
        }
        saved = *m_store.find(id);
    }
    launch(saved);
    return saved.id;
}

bool FleetService::update(const PrinterRecord& record, std::string& error, bool clear_code)
{
    PrinterRecord wanted = record;
    trim_input(wanted);
    PrinterRecord saved;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const PrinterRecord* current = m_store.find(wanted.id);
        if (current == nullptr) {
            error = _u8L("This printer is no longer in the list.");
            return false;
        }
        error = problem_with(wanted, m_store.printers());
        if (!error.empty())
            return false;
        const PrinterRecord old    = *current;
        const FleetStore    before = m_store;
        m_store.update(wanted, clear_code);
        if (!m_store.save(error)) {
            m_store = before;
            return false;
        }
        saved = *m_store.find(wanted.id);
        // A new name shouldn't drop the connection, or an upload that is running on it.
        if (!needs_new_link(old, saved))
            return true;
    }
    launch(saved);
    return true;
}

bool FleetService::remove(const std::string& id, std::string& error)
{
    std::shared_ptr<Worker>              removed;
    std::vector<std::shared_ptr<Worker>> finished;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const FleetStore before = m_store;
        if (!m_store.remove(id)) {
            error = _u8L("This printer is no longer in the list.");
            return false;
        }
        if (!m_store.save(error)) {
            m_store = before;
            return false;
        }
        finished = Worker::take_finished(m_workers);
        removed  = Worker::park(m_workers, id);
    }
    Worker::join(finished);
    // Not joined here: this can be the UI thread, or the very task that asks for the removal.
    if (removed)
        removed->retire();
    return true;
}

void FleetService::set_watched(bool watched, Listener who)
{
    std::vector<std::shared_ptr<Worker>> workers;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        // Going from one page to the other, the new one may speak up before the old one lets go.
        m_watchers[std::size_t(who)] = watched;
        watched                      = std::find(m_watchers.begin(), m_watchers.end(), true) != m_watchers.end();
        if (m_watched == watched)
            return;
        m_watched = watched;
        for (const auto& entry : m_workers)
            workers.push_back(entry.second);
    }
    for (const std::shared_ptr<Worker>& worker : workers) {
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            worker->watched = watched;
            if (watched) {
                // What is on screen may be minutes old by now.
                worker->poll_now = true;
                worker->failures = 0;
            }
        }
        worker->changed.notify_all();
    }
}

void FleetService::poll_soon(const std::string& id)
{
    const std::shared_ptr<Worker> found = worker(id);
    if (!found)
        return;
    {
        std::lock_guard<std::mutex> lock(found->mutex);
        found->poll_now = true;
    }
    found->changed.notify_all();
}

// False when the task won't run. One that was accepted is still dropped, without being called,
// if the printer is removed or the app closes before its turn.
bool FleetService::post(const std::string& id, Task task)
{
    const std::shared_ptr<Worker> found = worker(id);
    if (!found || !task)
        return false;
    {
        std::lock_guard<std::mutex> lock(found->mutex);
        if (found->stopping || !found->link || found->tasks.size() >= MAX_QUEUED_TASKS)
            return false;
        found->tasks.push_back(std::move(task));
    }
    found->changed.notify_all();
    return true;
}

std::string control_problem(std::chrono::steady_clock::duration waited, const std::string& meant_for, const std::string& running)
{
    if (waited > CONTROL_LIMIT)
        return _u8L("The printer was busy for too long, so nothing was sent to it. Check it and try again.");
    // Some printers don't name their print. Then the time limit has to do.
    if (!meant_for.empty() && !running.empty() && meant_for != running)
        return _u8L("Another print is running on it by now, so nothing was sent to it.");
    return {};
}

bool FleetService::control(const std::string& id, JobAction action, ResultFn done)
{
    return post(id, [action, done = std::move(done), pressed = Clock::now(), meant_for = status(id).job_name](PrinterLink& link) {
        const Clock::duration waited  = Clock::now() - pressed;
        const std::string     running = waited > CONTROL_IS_FRESH ? link.poll().job_name : meant_for;
        const std::string     problem = control_problem(waited, meant_for, running);
        done(problem.empty() ? link.control(action) : Result::failure(problem));
    });
}

bool FleetService::adjust(const std::string& id, SettingKind kind, int index, double value, ResultFn done)
{
    const std::shared_ptr<Worker> found = worker(id);
    if (!found)
        return false;
    // A plain pointer, only the worker itself runs its tasks. Owning it from its own queue would keep it alive.
    return post(id, [worker = found.get(), kind, index, value, job = status(id).job_name, done = std::move(done)](PrinterLink& link) {
        const Result result = link.adjust(kind, index, value);
        if (result.ok && kind == SettingKind::Speed)
            worker->speed.choose(job, value);
        done(result);
    });
}

bool FleetService::set_spool(const std::string& id, SpoolEdit edit, ResultFn done)
{
    return post(id, [edit = std::move(edit), done = std::move(done)](PrinterLink& link) { done(link.set_spool(edit)); });
}

std::shared_ptr<FleetService::Worker> FleetService::worker(const std::string& id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_workers.find(id);
    return it == m_workers.end() ? nullptr : it->second;
}

// Replaces the printer's connection if it has one. Call without the mutex, links are built here.
void FleetService::launch(const PrinterRecord& record)
{
    std::shared_ptr<Worker>              old;
    std::vector<std::shared_ptr<Worker>> finished;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        finished = Worker::take_finished(m_workers);
        old      = Worker::park(m_workers, record.id);
    }
    Worker::join(finished);
    if (old)
        old->retire();

    const std::shared_ptr<Worker> fresh = std::make_shared<Worker>();
    fresh->id                           = record.id;
    fresh->record                       = record;
    fresh->corrector                    = m_corrector;
    fresh->predecessor                  = std::move(old);
    fresh->status                       = offline_status(_u8L("Connecting to the printer."));
    try {
        fresh->link = m_factory(record);
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: cannot create the link for " << record.id << ": " << ex.what();
    }

    std::shared_ptr<Worker> rival;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        // Removed or changed again while the link was being made. Whoever changed it launches their own.
        const PrinterRecord* current = m_store.find(record.id);
        if (current == nullptr || needs_new_link(*current, record))
            return;
        fresh->listeners = m_listeners;
        fresh->watched   = m_watched;
        if (fresh->link) {
            try {
                fresh->thread = std::thread([fresh] { fresh->run(); });
            } catch (const std::system_error& ex) {
                BOOST_LOG_TRIVIAL(error) << "Fleet: cannot start a thread for " << record.id << ": " << ex.what();
                fresh->link.reset();
            }
        }
        if (!fresh->link) {
            fresh->predecessor.reset();
            fresh->status   = offline_status(_u8L("This printer could not be set up. Check its settings, or remove it and add it again."));
            fresh->finished = true;
        }
        rival                = Worker::park(m_workers, record.id);
        m_workers[record.id] = fresh;
    }
    if (rival)
        rival->retire();
}

} // namespace Slic3r::Fleet
