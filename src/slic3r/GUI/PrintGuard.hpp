#ifndef slic3r_PrintGuard_hpp_
#define slic3r_PrintGuard_hpp_

#include "slic3r/Fleet/PrintAlbum.hpp"
#include "slic3r/Fleet/SpaghettiWatch.hpp"

#include <nlohmann/json_fwd.hpp>

#include <ctime>
#include <map>
#include <memory>
#include <string>

namespace Slic3r {

class AppConfig;

namespace GUI {

class FleetNotifier;

// Keeps an eye on the prints through the cameras and does something about it: tells him, keeps the picture for the
// pages and pauses the print if he allowed that. It never cancels anything. Owned by the app. UI thread only.
class PrintGuard
{
public:
    PrintGuard(Fleet::FleetService& service, AppConfig& app_config, FleetNotifier& notifier);
    ~PrintGuard();

    PrintGuard(const PrintGuard&)            = delete;
    PrintGuard& operator=(const PrintGuard&) = delete;

    // The `watch` part of a printer's status and the `watch.picture` message, see docs/HLSD/fleet.md.
    nlohmann::json status_json(const std::string& printer);
    nlohmann::json picture_json(const std::string& printer) const;

    void ignore(const std::string& printer);
    // A picture from the page that has this camera open, see SpaghettiWatch::lend.
    void lend(const std::string& printer, std::string jpeg);
    void change(const std::string& printer, bool enabled, const std::string& sensitivity, bool pause);

    // The pictures of the last print, for showing the watch what it missed: `watch.album`, `watch.photo` and, with
    // the error or without one, `watch.marked`.
    nlohmann::json album_json(const std::string& printer) const;
    nlohmann::json photo_json(const std::string& printer, std::time_t taken) const;
    nlohmann::json mark(const std::string& printer, std::time_t first_bad);

private:
    struct Alert
    {
        int                        key = 0; // a new one for every warning, so the page knows its picture is old
        std::string                job_name;
        Fleet::SpaghettiVerdict    verdict = Fleet::SpaghettiVerdict::Suspicious;
        bool                       paused  = false;
        std::string                jpeg;
        std::vector<Fleet::Strand> strands;
    };

    void receive(Fleet::SpaghettiSighting sighting);
    void pause(const std::string& printer, const std::string& job_name);

    Fleet::FleetService&         m_service;
    AppConfig&                   m_app_config;
    FleetNotifier&               m_notifier;
    std::map<std::string, Alert> m_alerts; // by printer, until the print is over or he says it's fine
    int                          m_last_key = 0;
    Fleet::PrintAlbum            m_album;
    std::shared_ptr<PrintGuard*> m_self;
    Fleet::SpaghettiWatch        m_watch; // last, its thread uses the rest
};

// How the settings are kept in the app's config, one word per choice: "on normal pause". Anything else there
// means the default.
Fleet::WatchSettings read_watch_settings(const std::string& text);
std::string          write_watch_settings(const Fleet::WatchSettings& settings);
double               sensitivity_from_key(const std::string& key);
const char*          sensitivity_key(double sensitivity);

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_PrintGuard_hpp_
