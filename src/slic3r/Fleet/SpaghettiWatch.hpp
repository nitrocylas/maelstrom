#pragma once

// Looks at the camera of every printer that is printing, one picture every ten seconds, and speaks up when the
// print turns into spaghetti. Only looks and tells: what happens then is up to whoever listens.

#include "FleetTypes.hpp"
#include "SpaghettiDetector.hpp"
#include "SpaghettiJudge.hpp"
#include "StillCamera.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace Slic3r::Fleet {

class FleetService;

struct WatchSettings
{
    bool   enabled     = true;
    double sensitivity = 1; // higher warns sooner
    bool   pause       = false; // pause the print by itself when it is clearly failing
};

struct SpaghettiSighting
{
    std::string         printer;
    std::string         job_name;
    SpaghettiVerdict    verdict = SpaghettiVerdict::Suspicious;
    bool                wants_pause = false;
    Picture             picture;
    std::vector<Strand> strands;
};

class SpaghettiWatch
{
public:
    using Clock = std::chrono::steady_clock;

    struct Printer
    {
        std::string   id;
        PrinterStatus status;
    };

    // Where everything comes from, so the tests can make it up.
    struct Sources
    {
        std::function<std::vector<Printer>()>                              printers;
        std::function<std::unique_ptr<StillCamera>(const std::string& id)> camera;
        // Empty when the detector can't be loaded.
        std::function<std::unique_ptr<StrandFinder>()>                     detector;
    };
    static Sources real_sources(FleetService& service, std::string model_folder);

    // `on_sighting` is called from the watch's own thread.
    using SightingFn = std::function<void(const SpaghettiSighting&)>;
    // Gets a picture a minute of every print, from the same thread, see PrintAlbum. `is_surely_new` with the first
    // one of a print that was seen starting.
    using PictureFn = std::function<void(const std::string& printer, const std::string& job_name, bool is_surely_new, const Picture& picture)>;
    SpaghettiWatch(Sources sources, SightingFn on_sighting, PictureFn on_picture = {});
    ~SpaghettiWatch();

    void start();
    void stop();

    void set_settings(const std::string& printer, const WatchSettings& settings);
    // It isn't spaghetti, or he wants to let it run. Holds for the rest of this print.
    void ignore(const std::string& printer);

    // A picture of right now from a page that shows this camera. The Creator's serves one viewer at a time, so
    // while these keep coming the watch leaves the camera alone. Any thread.
    void lend(const std::string& printer, std::string jpeg, Clock::time_point now);

    enum class State { Off, Waiting, Watching, NoPicture };
    State state(const std::string& printer) const; // what the pages show

    void look(Clock::time_point now); // one round, the thread does this by itself

private:
    struct Watched
    {
        std::string                  job_name;
        double                       progress = 0;
        std::unique_ptr<StillCamera> camera;
        SpaghettiVerdict             told     = SpaghettiVerdict::Fine;
        int                          failures = 0;
        Clock::time_point            next_look{};
        Clock::time_point            next_photo{};
        bool                         is_surely_new = false;
    };

    struct Lent
    {
        std::string       jpeg; // empty once it was looked at
        Clock::time_point at;
    };

    void run();
    void look_at(const Printer& printer, const WatchSettings& settings, Clock::time_point now);
    void set_state(const std::string& printer, State state);
    // Nothing when no page has the camera.
    std::optional<std::string> take_lent(const std::string& printer, Clock::time_point now);

    const Sources    m_sources;
    const SightingFn m_on_sighting;
    const PictureFn  m_on_picture;

    // Only touched by look().
    std::map<std::string, Watched>        m_watched; // printers with a print
    std::map<std::string, SpaghettiJudge> m_judges;  // outlive the prints
    std::unique_ptr<StrandFinder>         m_detector;
    bool                                  m_detector_failed = false;

    mutable std::mutex                   m_mutex;
    std::condition_variable              m_wake;
    std::map<std::string, WatchSettings> m_settings;
    std::map<std::string, State>         m_states;
    std::set<std::string>                m_ignored;
    std::map<std::string, Lent>          m_lent;
    std::atomic<bool>                    m_stopping{false};
    std::thread                          m_thread;
};

} // namespace Slic3r::Fleet
