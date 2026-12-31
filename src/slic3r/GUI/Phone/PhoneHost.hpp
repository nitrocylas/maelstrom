#pragma once

#include "PhoneAccess.hpp"
#include "PhoneAlerts.hpp"
#include "PhoneCameras.hpp"
#include "PhoneFiles.hpp"
#include "PhoneServer.hpp"
#include "slic3r/Fleet/PrinterLink.hpp"

#include <boost/asio/thread_pool.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Slic3r {
class AppConfig;
namespace Fleet { class FleetService; }
namespace GUI {
class FleetJobs;
class FleetNotifier;
} // namespace GUI
} // namespace Slic3r

namespace Slic3r::GUI::Phone {

// His phone as a second remote for the printers: serves the page the app shows, answers what it asks and passes his taps
// on to the same code the Fleet page uses. The printers' codes and addresses never go to the phone. Owned by the app.
class PhoneHost
{
public:
    static constexpr const char* SETTING       = "phone_access"; // in the app config. Off until he turns it on
    static constexpr const char* TEST_SETTING  = "phone_test_port"; // only in the test copies: another port, and Tailscale is left alone
    static constexpr int         PORT          = 13640;

    PhoneHost(Fleet::FleetService& service, FleetJobs& jobs, FleetNotifier& notifier, AppConfig& app_config, const std::string& data_folder);
    ~PhoneHost();

    PhoneHost(const PhoneHost&)            = delete;
    PhoneHost& operator=(const PhoneHost&) = delete;

    // For the Phone window on the Fleet page.
    nlohmann::json settings_json() const;
    void           set_enabled(bool enabled);
    void           show_code();
    void           hide_code();
    void           forget(const std::string& phone);

private:
    using json = nlohmann::json;

    struct Sharing // written by the worker, read by the UI
    {
        std::mutex  mutex;
        bool        busy = false;
        std::string address;
        std::string error;
    };
    struct Note
    {
        std::int64_t id;
        std::string  text;
    };

    void start();
    void stop();
    bool is_test() const;

    // On the server's thread.
    void handle(PhoneRequest request, PhoneReply reply);
    void pair(const PhoneRequest& request, const PhoneReply& reply);
    void send_page(const std::string& path, const PhoneReply& reply) const;
    void send_news(std::int64_t after, const PhoneReply& reply);
    void on_disk(PhoneReply reply, std::function<json()> work);
    void on_ui(PhoneReply reply, std::function<void(PhoneHost&, const PhoneReply&)> work);

    // On the UI thread.
    json state();
    void keep_watching();
    json project() const;
    void act(const json& message, const PhoneReply& reply);
    void control(const std::string& id, const json& message, const PhoneReply& reply);
    void change_printer(const std::string& type, const std::string& id, const json& message, const PhoneReply& reply);
    void open_file(const std::string& file, const PhoneReply& reply);
    void send_picture(const std::map<std::string, std::string>& which, const PhoneReply& reply) const;
    void hear_job(const json& message);
    void hear_alert(const std::string& printer, const std::string& title, const std::string& body, bool is_warning);
    void note(const std::string& text);

    json news(std::int64_t after) const;

    Fleet::FleetService&        m_service;
    FleetJobs&                  m_jobs;
    FleetNotifier&              m_notifier;
    AppConfig&                  m_app_config;
    PhoneAccess                 m_access;
    PhoneAlerts                 m_alerts;
    PhoneFiles                  m_files;
    std::string                 m_error; // why it isn't on although he wants it
    std::string                 m_code;
    std::map<std::string, json> m_job_news; // the last `job` message by printer, until that job is over
    json                        m_check;    // which printers can take the open plate, as FleetJobs last said
    std::deque<Note>            m_notes;    // what the Fleet page would show at the top
    std::vector<std::string>*   m_complaints = nullptr; // while a tap is worked on, they are its answer
    std::chrono::steady_clock::time_point m_looked; // when a phone last asked for the state
    bool                        m_watching = false;
    std::string                 m_opening;  // the file that is being opened for the phone

    std::mutex              m_waiting_mutex;
    std::vector<PhoneReply> m_waiting; // phones that wait for news

    std::shared_ptr<Sharing>      m_sharing = std::make_shared<Sharing>();
    std::shared_ptr<PhoneHost*>   m_self;
    std::unique_ptr<PhoneCameras> m_cameras;
    std::unique_ptr<PhoneServer>  m_server;
    boost::asio::thread_pool      m_disk{1}; // last: looks through folders and talks to Tailscale, one after another
};

// Why a tap on pause, resume or cancel doesn't count any more, empty when it does. The page he taps on can be some
// seconds old, or minutes when the phone had no signal. `seen` is what it showed.
std::string late_tap_problem(const std::string& seen_job, double seen_progress, const std::string& seen_state,
                             const Fleet::PrinterStatus& now, Fleet::JobAction action);

} // namespace Slic3r::GUI::Phone
