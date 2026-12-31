#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "slic3r/Fleet/FleetService.hpp"
#include "slic3r/Fleet/FleetTypes.hpp"
#include "slic3r/Fleet/PrinterLink.hpp"
#include "test_utils.hpp"

using namespace Slic3r::Fleet;
using namespace std::chrono_literals;

namespace {

// Only reached when something is broken. Long enough for a busy build machine.
constexpr std::chrono::seconds GIVE_UP = 20s;

// What a test can see and steer of one fake printer. Outlives the link that reports to it.
struct FakePrinter
{
    std::atomic<PrinterState> state{PrinterState::Idle};
    std::atomic<bool>         throws{false};
    std::atomic<bool>         ignores_stop{false}; // like a request that can only run into its timeout
    std::atomic<int>          polls{0};
    std::atomic<int>          controls{0};
    std::atomic<int>          adjusts{0};
    std::atomic<double>       speed{100};
    std::atomic<int>          calls_running{0};
    std::atomic<bool>         overlapped{false};
    std::atomic<int>          links_alive{0};

    void block() { set_blocked(true); }
    void release() { set_blocked(false); }

    bool wait_until_blocked()
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, GIVE_UP, [this] { return waiting; });
    }

    void set_job(const std::string& name)
    {
        std::lock_guard<std::mutex> lock(mutex);
        job = name;
    }

    std::string job_name()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return job;
    }

    void hold(const std::atomic<bool>& stopped)
    {
        std::unique_lock<std::mutex> lock(mutex);
        waiting = blocked;
        changed.notify_all();
        changed.wait(lock, [&] { return !blocked || (stopped && !ignores_stop); });
        waiting = false;
    }

    void wake()
    {
        { std::lock_guard<std::mutex> lock(mutex); }
        changed.notify_all();
    }

private:
    void set_blocked(bool value)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            blocked = value;
        }
        changed.notify_all();
    }

    std::mutex              mutex;
    std::condition_variable changed;
    bool                    blocked = false;
    bool                    waiting = false;
    std::string             job;
};

class FakeLink : public PrinterLink
{
public:
    explicit FakeLink(std::shared_ptr<FakePrinter> printer) : m_printer(std::move(printer)) { ++m_printer->links_alive; }
    ~FakeLink() override { --m_printer->links_alive; }

    PrinterStatus poll() override
    {
        const Call call(*m_printer);
        ++m_printer->polls;
        m_printer->hold(m_stopped);
        if (m_printer->throws)
            throw std::runtime_error("unexpected reply");
        PrinterStatus status;
        status.state    = m_printer->state;
        status.job_name = m_printer->job_name();
        status.settings = {{SettingKind::Speed, 0, m_printer->speed, 10, 200, {}}};
        return status;
    }
    Result adjust(SettingKind, int, double value) override
    {
        const Call call(*m_printer);
        ++m_printer->adjusts;
        m_printer->speed = value;
        return Result::success();
    }
    Result set_spool(const SpoolEdit& edit) override
    {
        const Call call(*m_printer);
        return Result::failure(edit.type + " " + edit.color);
    }
    bool   wants_3mf() const override { return false; }
    Result control(JobAction) override
    {
        const Call call(*m_printer);
        ++m_printer->controls;
        std::this_thread::sleep_for(5ms);
        return Result::success();
    }
    Result send(const SendRequest&, const Progress&, const std::atomic<bool>&) override { return Result::success(); }
    void   stop() override
    {
        m_stopped = true;
        m_printer->wake();
    }

private:
    // Notices two calls on the same printer at once.
    struct Call
    {
        explicit Call(FakePrinter& printer) : printer(printer)
        {
            if (++printer.calls_running > 1)
                printer.overlapped = true;
        }
        ~Call() { --printer.calls_running; }
        FakePrinter& printer;
    };

    std::shared_ptr<FakePrinter> m_printer;
    std::atomic<bool>            m_stopped{false};
};

// A service whose printers are fakes, found by the host in their record.
struct FakeFleet
{
    FakeFleet()
    {
        service = std::make_unique<FleetService>(path(), [this](const PrinterRecord& record) -> std::unique_ptr<PrinterLink> {
            return std::make_unique<FakeLink>(printer(record.host));
        });
    }

    std::string path() const { return (dir.path() / "fleet.json").string(); }

    std::shared_ptr<FakePrinter> printer(const std::string& host)
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::shared_ptr<FakePrinter>& found = fakes[host];
        if (!found)
            found = std::make_shared<FakePrinter>();
        return found;
    }

    std::string add(const std::string& host)
    {
        PrinterRecord record;
        record.kind = LinkKind::Creality;
        record.name = "Printer " + host;
        record.host = host;
        std::string error;
        return service->add(record, error);
    }

    ScopedTemporaryDir                                  dir;
    std::mutex                                          mutex;
    std::map<std::string, std::shared_ptr<FakePrinter>> fakes;
    std::unique_ptr<FleetService>                       service; // last, so its threads end before the fakes go
};

bool wait_for(const std::function<bool()>& condition)
{
    const auto deadline = std::chrono::steady_clock::now() + GIVE_UP;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

// A deadlock can't be unwound, so one ends the test run with a message instead of hanging it.
void run_or_die(const char* what, const std::function<void()>& call)
{
    auto done = std::async(std::launch::async, call);
    if (done.wait_for(GIVE_UP) != std::future_status::ready) {
        std::cerr << "Deadlock: " << what << " did not return" << std::endl;
        std::_Exit(EXIT_FAILURE);
    }
    done.get();
}

} // namespace

TEST_CASE("A printer is polled as soon as it is added", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const std::string id = fleet.add("a");
    REQUIRE_FALSE(id.empty());
    CHECK(wait_for([&] { return fleet.service->status(id).state == PrinterState::Idle; }));
    CHECK(fleet.service->link(id) != nullptr);
    CHECK(fleet.service->printers().size() == 1);
    CHECK(fleet.service->status("unknown").state == PrinterState::Offline);
    CHECK(fleet.service->link("unknown") == nullptr);
}

TEST_CASE("Saved printers connect again on start", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const std::string id = fleet.add("a");
    REQUIRE(wait_for([&] { return fleet.printer("a")->polls > 0; }));

    FleetService second(fleet.path(), [](const PrinterRecord&) { return std::make_unique<FakeLink>(std::make_shared<FakePrinter>()); });
    std::string  error;
    REQUIRE(second.start(error));
    CHECK(wait_for([&] { return second.status(id).state == PrinterState::Idle; }));
}

TEST_CASE("A slow printer doesn't hold up the others", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    fleet.printer("slow")->block();
    fleet.add("slow");
    REQUIRE(fleet.printer("slow")->wait_until_blocked());
    const std::string quick = fleet.add("quick");
    CHECK(wait_for([&] { return fleet.service->status(quick).state == PrinterState::Idle; }));
}

TEST_CASE("A status listener can call back into the service", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    std::atomic<int> calls{0};
    std::atomic<int> seen_printers{0};
    fleet.service->set_status_listener([&](const std::string& id, const PrinterStatus&) {
        fleet.service->status(id);
        fleet.service->link(id);
        fleet.service->poll_soon("unknown");
        seen_printers = static_cast<int>(fleet.service->printers().size());
        ++calls;
    });
    run_or_die("adding a printer with a listener set", [&] { fleet.add("a"); });
    CHECK(wait_for([&] { return calls > 0; }));
    CHECK(seen_printers.load() == 1);
    run_or_die("clearing the listener", [&] { fleet.service->set_status_listener(nullptr); });
}

TEST_CASE("A cleared listener is neither running nor called again", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    std::atomic<bool> entered{false}, left{false};
    std::atomic<int>  calls{0};
    fleet.service->set_status_listener([&](const std::string&, const PrinterStatus&) {
        ++calls;
        entered = true;
        std::this_thread::sleep_for(50ms);
        left = true;
    });
    const std::string id = fleet.add("a");
    REQUIRE(wait_for([&] { return entered.load(); }));
    run_or_die("clearing the listener", [&] { fleet.service->set_status_listener(nullptr); });
    CHECK(left.load());

    const int calls_before = calls;
    const int polls_before = fleet.printer("a")->polls;
    fleet.service->poll_soon(id);
    REQUIRE(wait_for([&] { return fleet.printer("a")->polls > polls_before; }));
    run_or_die("closing the service", [&] { fleet.service.reset(); });
    CHECK(calls.load() == calls_before);
}

TEST_CASE("The notifier still hears about printers after the page is closed", "[Fleet][FleetService]")
{
    std::atomic<int> for_page{0}, for_notifier{0};
    FakeFleet        fleet;
    fleet.service->set_status_listener([&](const std::string&, const PrinterStatus&) { ++for_page; });
    fleet.service->set_status_listener([&](const std::string&, const PrinterStatus&) { ++for_notifier; }, FleetService::Listener::Notifier);
    const std::string id = fleet.add("a");
    REQUIRE(wait_for([&] { return for_page > 0 && for_notifier > 0; }));

    run_or_die("clearing the page's listener", [&] { fleet.service->set_status_listener(nullptr); });
    const int page_before = for_page, notifier_before = for_notifier;
    fleet.service->poll_soon(id);
    CHECK(wait_for([&] { return for_notifier > notifier_before; }));
    CHECK(for_page.load() == page_before);
}

TEST_CASE("Closing the app doesn't wait for a poll that is stuck", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    for (const char* host : {"a", "b"}) {
        fleet.printer(host)->block();
        fleet.add(host);
        REQUIRE(fleet.printer(host)->wait_until_blocked());
    }
    run_or_die("closing the service", [&] { fleet.service.reset(); });
    CHECK(fleet.printer("a")->links_alive.load() == 0);
    CHECK(fleet.printer("b")->links_alive.load() == 0);
}

TEST_CASE("Removing a printer returns while its poll is still running", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const auto printer    = fleet.printer("a");
    printer->ignores_stop = true;
    printer->block();
    const std::string id = fleet.add("a");
    REQUIRE(printer->wait_until_blocked());

    std::string error;
    bool        removed = false;
    run_or_die("removing the printer", [&] { removed = fleet.service->remove(id, error); });
    CHECK(removed);
    CHECK(fleet.service->printers().empty());
    CHECK(fleet.service->link(id) == nullptr);
    CHECK_FALSE(fleet.service->post(id, [](PrinterLink&) {}));
    CHECK_FALSE(fleet.service->remove(id, error));

    // The connection frees itself, without waiting for the next change to the list.
    printer->release();
    CHECK(wait_for([&] { return printer->links_alive.load() == 0; }));
}

TEST_CASE("Removing a printer during a task drops the tasks behind it", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const std::string id = fleet.add("a");
    std::atomic<bool> started{false}, let_go{false}, finished{false}, second_ran{false};
    REQUIRE(fleet.service->post(id, [&](PrinterLink&) {
        started = true;
        while (!let_go)
            std::this_thread::sleep_for(1ms);
        finished = true;
    }));
    REQUIRE(fleet.service->post(id, [&](PrinterLink&) { second_ran = true; }));
    REQUIRE(wait_for([&] { return started.load(); }));

    std::string error;
    run_or_die("removing the printer", [&] { fleet.service->remove(id, error); });
    CHECK(fleet.service->printers().empty());
    let_go = true;
    run_or_die("closing the service", [&] { fleet.service.reset(); });
    CHECK(finished.load());
    CHECK_FALSE(second_ran.load());
}

TEST_CASE("A task can remove its own printer", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const std::string id = fleet.add("a");
    std::atomic<bool> removed{false};
    REQUIRE(fleet.service->post(id, [&](PrinterLink&) {
        std::string error;
        removed = fleet.service->remove(id, error);
    }));
    CHECK(wait_for([&] { return removed.load(); }));
    CHECK(wait_for([&] { return fleet.printer("a")->links_alive.load() == 0; }));
    run_or_die("closing the service", [&] { fleet.service.reset(); });
}

TEST_CASE("Tasks run in order and never during a poll", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const std::string id = fleet.add("a");
    std::mutex        mutex;
    std::vector<int>  order;
    constexpr int     COUNT = 10;
    for (int i = 0; i < COUNT; ++i) {
        REQUIRE(fleet.service->post(id, [&, i](PrinterLink& link) {
            link.control(JobAction::Pause);
            std::lock_guard<std::mutex> lock(mutex);
            order.push_back(i);
        }));
        fleet.service->poll_soon(id);
    }
    REQUIRE(wait_for([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return order.size() == std::size_t(COUNT);
    }));
    run_or_die("closing the service", [&] { fleet.service.reset(); });
    CHECK(std::is_sorted(order.begin(), order.end()));
    CHECK_FALSE(fleet.printer("a")->overlapped.load());
}

TEST_CASE("A control goes to the printer right away", "[Fleet][FleetService]")
{
    std::atomic<bool> answered{false}, worked{false};
    FakeFleet         fleet;
    const std::string id = fleet.add("a");
    const auto        done = [&](const Result& result) {
        worked   = result.ok;
        answered = true;
    };
    REQUIRE(fleet.service->control(id, JobAction::Pause, done));
    REQUIRE(wait_for([&] { return answered.load(); }));
    CHECK(worked.load());
    CHECK(fleet.printer("a")->controls.load() == 1);
    CHECK_FALSE(fleet.service->control("unknown", JobAction::Pause, done));
}

TEST_CASE("A cancel that had to wait doesn't hit the next print", "[Fleet][FleetService]")
{
    std::atomic<bool> let_go{false}, answered{false}, worked{false};
    FakeFleet         fleet;
    const auto        printer = fleet.printer("a");
    printer->set_job("first.gcode");
    const std::string id = fleet.add("a");
    REQUIRE(wait_for([&] { return fleet.service->status(id).job_name == "first.gcode"; }));

    // Stands in for an upload.
    REQUIRE(fleet.service->post(id, [&](PrinterLink&) {
        while (!let_go)
            std::this_thread::sleep_for(1ms);
    }));
    REQUIRE(fleet.service->control(id, JobAction::Cancel, [&](const Result& result) {
        worked   = result.ok;
        answered = true;
    }));
    printer->set_job("second.gcode");
    std::this_thread::sleep_for(2100ms); // longer than a control counts as fresh
    let_go = true;
    REQUIRE(wait_for([&] { return answered.load(); }));
    CHECK_FALSE(worked.load());
    CHECK(printer->controls.load() == 0);
}

TEST_CASE("A control is dropped when it is too late for its print", "[Fleet][FleetService]")
{
    CHECK(control_problem(1s, "a.gcode", "a.gcode").empty());
    CHECK(control_problem(15s, "a.gcode", "a.gcode").empty());
    CHECK(control_problem(15s, "", "a.gcode").empty());
    CHECK(control_problem(15s, "a.gcode", "").empty());
    CHECK_FALSE(control_problem(15s, "a.gcode", "b.gcode").empty());
    CHECK_FALSE(control_problem(5min, "a.gcode", "a.gcode").empty());
}

TEST_CASE("A stuck printer stops accepting tasks at some point", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    fleet.printer("a")->block();
    const std::string id = fleet.add("a");
    REQUIRE(fleet.printer("a")->wait_until_blocked());
    int accepted = 0;
    while (accepted < 1000 && fleet.service->post(id, [](PrinterLink&) {}))
        ++accepted;
    CHECK(accepted > 0);
    CHECK(accepted < 1000);
}

TEST_CASE("A link or task that throws doesn't end the connection", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const auto printer   = fleet.printer("a");
    printer->throws      = true;
    const std::string id = fleet.add("a");
    REQUIRE(wait_for([&] { return printer->polls > 0; }));
    CHECK(fleet.service->status(id).state == PrinterState::Offline);

    printer->throws = false;
    REQUIRE(fleet.service->post(id, [](PrinterLink&) { throw std::runtime_error("bad task"); }));
    CHECK(wait_for([&] { return fleet.service->status(id).state == PrinterState::Idle; }));
}

TEST_CASE("Printers that are off or refuse the code are asked less often", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    fleet.service->set_watched(true);
    fleet.printer("off")->state     = PrinterState::Offline;
    fleet.printer("refused")->state = PrinterState::NeedsAuth;
    fleet.add("off");
    fleet.add("refused");
    fleet.add("on");
    // About two seconds. The first retry of the others comes later than that.
    REQUIRE(wait_for([&] { return fleet.printer("on")->polls >= 2; }));
    CHECK(fleet.printer("off")->polls.load() == 1);
    CHECK(fleet.printer("refused")->polls.load() == 1);
}

TEST_CASE("Printers stay watched while one of the pages still looks", "[Fleet][FleetService]")
{
    using Listener = FleetService::Listener;
    FakeFleet fleet;
    fleet.service->set_watched(true, Listener::Home);
    const auto printer = fleet.printer("a");
    fleet.add("a");
    // Home to Fleet: the new page starts before the old one is gone.
    fleet.service->set_watched(true, Listener::Page);
    fleet.service->set_watched(false, Listener::Home);
    const int polls = printer->polls;
    CHECK(wait_for([&] { return printer->polls >= polls + 2; }));
}

TEST_CASE("Renaming a printer keeps its connection and a new address replaces it", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const std::string id   = fleet.add("a");
    const auto*       link = fleet.service->link(id).get();

    PrinterRecord record = fleet.service->printers().front();
    record.name          = "Renamed";
    std::string error;
    REQUIRE(fleet.service->update(record, error));
    CHECK(fleet.service->link(id).get() == link);
    CHECK(fleet.service->printers().front().name == "Renamed");

    record.host = "b";
    REQUIRE(fleet.service->update(record, error));
    CHECK(wait_for([&] { return fleet.printer("b")->polls > 0; }));
    CHECK(wait_for([&] { return fleet.printer("a")->links_alive.load() == 0; }));
}

TEST_CASE("Forgetting a saved code connects again without it", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const std::string id = fleet.add("a");
    std::string       error;

    PrinterRecord record = fleet.service->printers().front();
    record.access_code   = "api key";
    REQUIRE(fleet.service->update(record, error));
    const std::weak_ptr<PrinterLink> with_code = fleet.service->link(id);

    record.access_code.clear();
    REQUIRE(fleet.service->update(record, error));
    CHECK(fleet.service->printers().front().access_code == "api key");

    REQUIRE(fleet.service->update(record, error, true));
    CHECK(fleet.service->printers().front().access_code.empty());
    CHECK(wait_for([&] { return with_code.expired(); }));
}

TEST_CASE("A replaced connection ends before the new one talks to the printer", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const auto printer    = fleet.printer("a");
    printer->ignores_stop = true;
    printer->block();
    const std::string id = fleet.add("a");
    REQUIRE(printer->wait_until_blocked());

    PrinterRecord record = fleet.service->printers().front();
    record.access_code   = "new code";
    std::string error;
    bool        updated = false;
    run_or_die("updating the printer", [&] { updated = fleet.service->update(record, error); });
    CHECK(updated);
    std::this_thread::sleep_for(50ms); // time for the new one to get it wrong
    CHECK(printer->polls.load() == 1);

    printer->release();
    CHECK(wait_for([&] { return fleet.service->status(id).state == PrinterState::Idle; }));
    CHECK_FALSE(printer->overlapped.load());
}

TEST_CASE("A change that can't be saved is undone", "[Fleet][FleetService]")
{
    const ScopedTemporaryDir dir;
    const auto               blocker = dir.path() / "not a folder";
    std::ofstream(blocker.string()) << "x";
    FleetService service((blocker / "fleet.json").string(),
                         [](const PrinterRecord&) { return std::make_unique<FakeLink>(std::make_shared<FakePrinter>()); });
    PrinterRecord record;
    record.host = "a";
    std::string error;
    CHECK(service.add(record, error).empty());
    CHECK_FALSE(error.empty());
    CHECK(service.printers().empty());
}

TEST_CASE("A printer needs an address that isn't in the list yet", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    std::string error;
    CHECK(fleet.service->add(PrinterRecord(), error).empty());
    CHECK_FALSE(error.empty());

    CHECK_FALSE(fleet.add("a").empty());
    CHECK(fleet.add(" a ").empty());
    CHECK(fleet.service->printers().size() == 1);
}

TEST_CASE("A printer whose link can't be made is listed with a message", "[Fleet][FleetService]")
{
    const ScopedTemporaryDir dir;
    FleetService  service((dir.path() / "fleet.json").string(), [](const PrinterRecord&) -> std::unique_ptr<PrinterLink> { return nullptr; });
    PrinterRecord record;
    record.host = "a";
    std::string       error;
    const std::string id = service.add(record, error);
    REQUIRE_FALSE(id.empty());
    CHECK_FALSE(service.status(id).message.empty());
    CHECK_FALSE(service.post(id, [](PrinterLink&) {}));
    CHECK(service.remove(id, error));
}

TEST_CASE("A speed he picked comes back after a colour change", "[Fleet][FleetService]")
{
    FakeFleet fleet;
    const auto printer = fleet.printer("a");
    printer->state     = PrinterState::Printing;
    printer->set_job("cover");
    const std::string id = fleet.add("a");
    REQUIRE(wait_for([&] { return fleet.service->status(id).state == PrinterState::Printing; }));

    std::atomic<bool> answered{false};
    REQUIRE(fleet.service->adjust(id, SettingKind::Speed, 0, 60, [&](const Result& result) { answered = result.ok; }));
    REQUIRE(wait_for([&] { return answered.load(); }));
    CHECK(printer->speed == 60);

    printer->speed = 100; // M220 S100 in the file
    fleet.service->poll_soon(id);
    CHECK(wait_for([&] { return printer->speed == 60; }));

    printer->speed = 80; // he turned the knob on the printer
    const int before = printer->adjusts, polls = printer->polls;
    fleet.service->poll_soon(id);
    REQUIRE(wait_for([&] { return printer->polls > polls; }));
    fleet.service->poll_soon(id);
    REQUIRE(wait_for([&] { return printer->polls > polls + 1; }));
    CHECK(printer->speed == 80);
    CHECK(printer->adjusts == before);
    CHECK_FALSE(printer->overlapped);
}

TEST_CASE("A slot change reaches its printer and the answer comes back", "[Fleet][FleetService][SpoolEdit]")
{
    FakeFleet         fleet;
    const std::string id = fleet.add("a");
    std::mutex        mutex;
    std::string       said;
    REQUIRE(fleet.service->set_spool(id, {1, 0, "Generic PLA", "#FF0000"}, [&](const Result& result) {
        std::lock_guard<std::mutex> lock(mutex);
        said = result.error;
    }));
    CHECK(wait_for([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return said == "Generic PLA #FF0000";
    }));
    CHECK_FALSE(fleet.service->set_spool("nobody", {}, [](const Result&) {}));
}
