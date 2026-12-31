#pragma once

#include "FleetStore.hpp"
#include "PrinterLink.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace Slic3r::Fleet {

// Keeps every printer connected at once, whatever brand it is and whichever preset is
// selected in the slicer. Lives as long as the app, not as long as the Fleet page: a
// language switch rebuilds the whole GUI.
class FleetService
{
public:
    using LinkFactory = std::function<std::unique_ptr<PrinterLink>(const PrinterRecord&)>;
    using StatusFn    = std::function<void(const std::string& id, const PrinterStatus& status)>; // called on a worker thread

    explicit FleetService(std::string store_path, LinkFactory factory = make_link);
    ~FleetService(); // stops and joins every worker

    FleetService(const FleetService&)            = delete;
    FleetService& operator=(const FleetService&) = delete;

    // Has a look at every status before anybody else sees it. Called on the worker threads, set it before start().
    using Corrector = std::function<void(const PrinterRecord& record, PrinterStatus& status)>;
    void correct_with(Corrector corrector) { m_corrector = std::move(corrector); }

    bool start(std::string& error);

    // The pages come and go with their tabs, the notifier stays. Each has its own place, so
    // closing a page doesn't silence the notifications.
    enum class Listener { Page, Notifier, Home, Device, Project, History, Workshop, Prepare, Phone };
    void set_status_listener(StatusFn fn, Listener who = Listener::Page);

    std::vector<PrinterRecord>   printers() const;
    PrinterStatus                status(const std::string& id) const;
    std::shared_ptr<PrinterLink> link(const std::string& id) const;

    std::string add(PrinterRecord record, std::string& error);
    bool        update(const PrinterRecord& record, std::string& error, bool clear_code = false); // see FleetStore::update
    bool        remove(const std::string& id, std::string& error);

    // Polls quickly only while one of the pages is open. In the background it just checks in now and then.
    void        set_watched(bool watched, Listener who = Listener::Page);
    void        poll_soon(const std::string& id);

    // Runs on that printer's worker, between polls. done is called from the worker.
    using Task = std::function<void(PrinterLink&)>;
    bool        post(const std::string& id, Task task);

    // Pause, resume or cancel the print that is running right now. An upload can keep the printer busy
    // for minutes, so a control that comes too late for that print isn't sent any more and fails.
    // done is called from the worker, and not at all if the printer is removed first.
    using ResultFn = std::function<void(const Result&)>;
    bool        control(const std::string& id, JobAction action, ResultFn done);

    // Changes something while it runs, see PrinterLink::adjust. A speed stays for the rest of the print, also when
    // the file puts it back to 100 %.
    bool        adjust(const std::string& id, SettingKind kind, int index, double value, ResultFn done);

    // Tells the printer which filament is in a slot, see PrinterLink::set_spool.
    bool        set_spool(const std::string& id, SpoolEdit edit, ResultFn done);

private:
    struct Worker;

    static constexpr std::size_t LISTENER_COUNT = 9; // one per Listener
    using Listeners = std::array<StatusFn, LISTENER_COUNT>;

    std::shared_ptr<Worker> worker(const std::string& id) const;
    void                    launch(const PrinterRecord& record);

    LinkFactory                                    m_factory;
    Corrector                                      m_corrector;
    mutable std::mutex                             m_mutex;
    FleetStore                                     m_store;
    Listeners                                      m_listeners;
    std::map<std::string, std::shared_ptr<Worker>> m_workers;
    std::array<bool, LISTENER_COUNT>               m_watchers{};
    bool                                           m_watched = false; // by any of them
};

// Why a control that waited this long must not go out any more, empty when it may. The jobs are the
// one it was meant for and the one that runs now.
std::string control_problem(std::chrono::steady_clock::duration waited, const std::string& meant_for, const std::string& running);

} // namespace Slic3r::Fleet
