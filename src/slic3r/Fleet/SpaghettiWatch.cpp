#include "SpaghettiWatch.hpp"

#include "FleetService.hpp"

#include <algorithm>
#include <utility>

#include <boost/log/trivial.hpp>

#include "libslic3r/Thread.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace Slic3r::Fleet {

namespace {

using namespace std::chrono_literals;

// A camera that doesn't answer holds the others up for some seconds each time, so it is asked less and less often.
constexpr std::chrono::seconds MAX_RETRY_WAIT = 300s;
constexpr int                  MAX_DOUBLINGS  = 5;
constexpr std::chrono::seconds PHOTO_INTERVAL = 60s;
constexpr std::chrono::seconds LENT_FOR       = 25s; // pages lend one every 8 s, so after this the page is gone
constexpr int                  TROUBLE_AFTER  = 3; // missed pictures before the page says there are none

bool has_print(PrinterState state)
{
    return state == PrinterState::Preparing || state == PrinterState::Printing || state == PrinterState::Paused;
}

// Off the network or between two states. The print is most likely still there.
bool says_nothing(PrinterState state)
{
    return state == PrinterState::Offline || state == PrinterState::NeedsAuth || state == PrinterState::Busy;
}

} // namespace

SpaghettiWatch::Sources SpaghettiWatch::real_sources(FleetService& service, std::string model_folder)
{
    Sources sources;
    sources.printers = [&service]() {
        std::vector<Printer> printers;
        for (const PrinterRecord& record : service.printers())
            printers.push_back({record.id, service.status(record.id)});
        return printers;
    };
    sources.camera   = [&service](const std::string& id) { return make_still_camera(service.link(id)); };
    sources.detector = [folder = std::move(model_folder)]() -> std::unique_ptr<StrandFinder> {
        std::string error;
        auto        detector = SpaghettiDetector::load(folder, error);
        if (detector == nullptr)
            BOOST_LOG_TRIVIAL(error) << "Fleet: prints aren't watched, the spaghetti detector didn't load: " << error;
        return detector;
    };
    return sources;
}

SpaghettiWatch::SpaghettiWatch(Sources sources, SightingFn on_sighting, PictureFn on_picture)
    : m_sources(std::move(sources)), m_on_sighting(std::move(on_sighting)), m_on_picture(std::move(on_picture))
{}

SpaghettiWatch::~SpaghettiWatch() { stop(); }

void SpaghettiWatch::start()
{
    if (!m_thread.joinable())
        m_thread = std::thread([this]() { run(); });
}

void SpaghettiWatch::stop()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable())
        m_thread.join();
}

void SpaghettiWatch::run()
{
    set_current_thread_name("spaghetti_watch");
#ifdef _WIN32
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_LOWEST); // slicing and games go first
#endif
    while (!m_stopping) {
        const Clock::time_point began = Clock::now();
        try {
            look(began);
        } catch (const std::exception& ex) {
            BOOST_LOG_TRIVIAL(error) << "Fleet: watching the prints failed: " << ex.what();
        }
        std::unique_lock<std::mutex> lock(m_mutex);
        m_wake.wait_until(lock, began + SPAGHETTI_PICTURE_INTERVAL, [this]() { return m_stopping.load(); });
    }
    m_watched.clear(); // hangs up the cameras
    m_detector.reset();
}

void SpaghettiWatch::set_settings(const std::string& printer, const WatchSettings& settings)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_settings[printer] = settings;
}

void SpaghettiWatch::ignore(const std::string& printer)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_ignored.insert(printer);
}

void SpaghettiWatch::lend(const std::string& printer, std::string jpeg, Clock::time_point now)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_lent[printer] = {std::move(jpeg), now};
}

std::optional<std::string> SpaghettiWatch::take_lent(const std::string& printer, Clock::time_point now)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto                  lent = m_lent.find(printer);
    if (lent == m_lent.end())
        return std::nullopt;
    if (now - lent->second.at > LENT_FOR) {
        m_lent.erase(lent);
        return std::nullopt;
    }
    return std::exchange(lent->second.jpeg, {});
}

SpaghettiWatch::State SpaghettiWatch::state(const std::string& printer) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto                  known = m_states.find(printer);
    return known == m_states.end() ? State::Off : known->second;
}

void SpaghettiWatch::set_state(const std::string& printer, State state)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_states[printer] = state;
}

void SpaghettiWatch::look(Clock::time_point now)
{
    std::set<std::string> with_print;
    for (const Printer& printer : m_sources.printers()) {
        if (m_stopping)
            return;
        WatchSettings settings;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            const auto                  known = m_settings.find(printer.id);
            if (known != m_settings.end())
                settings = known->second;
        }
        const bool is_known = m_watched.count(printer.id) > 0;
        const bool printing = has_print(printer.status.state) || (is_known && says_nothing(printer.status.state));
        if (!settings.enabled || !printing) {
            set_state(printer.id, settings.enabled ? State::Waiting : State::Off);
            continue;
        }
        with_print.insert(printer.id);
        if (printer.status.state == PrinterState::Printing)
            look_at(printer, settings, now);
        else if (is_known)
            m_watched[printer.id].camera.reset(); // nothing happens on the bed right now
    }

    for (auto it = m_watched.begin(); it != m_watched.end();) {
        if (with_print.count(it->first) > 0) {
            ++it;
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_ignored.erase(it->first);
        }
        it = m_watched.erase(it);
    }
    if (m_watched.empty())
        m_detector.reset(); // 100 MB that nobody needs now
}

void SpaghettiWatch::look_at(const Printer& printer, const WatchSettings& settings, Clock::time_point now)
{
    const std::string&  id     = printer.id;
    const PrinterStatus& status = printer.status;

    // A progress that goes back is the same file started again.
    Watched& watched = m_watched[id];
    if (watched.next_look == Clock::time_point{} || watched.job_name != status.job_name || status.progress + 0.02 < watched.progress) {
        const bool is_first = watched.next_look == Clock::time_point{};
        watched.job_name    = status.job_name;
        watched.told        = SpaghettiVerdict::Fine;
        watched.next_look   = now;
        watched.next_photo  = now;
        // The first time round the app may have opened in the middle of a print.
        watched.is_surely_new = !is_first;
        m_judges[id].start_print();
        if (!is_first) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_ignored.erase(id);
        }
    }
    watched.progress = status.progress;
    if (m_detector_failed)
        return;
    const std::optional<std::string> lent = take_lent(id, now);
    if (lent)
        watched.next_look = now; // it may be waiting because the page had the camera
    if (now < watched.next_look || (lent && lent->empty()))
        return;

    if (m_detector == nullptr)
        m_detector = m_sources.detector();
    if (m_detector == nullptr) {
        m_detector_failed = true; // the files won't appear while the app runs
        set_state(id, State::NoPicture);
        return;
    }
    if (lent)
        watched.camera.reset();
    else if (watched.camera == nullptr)
        watched.camera = m_sources.camera(id);

    Picture     picture;
    std::string error = "this camera can't be read here";
    const bool  has_picture = lent ? decode_jpeg(*lent, picture) :
                                     watched.camera != nullptr && watched.camera->take(picture, error, m_stopping);
    if (!has_picture) {
        if (m_stopping)
            return;
        ++watched.failures;
        if (watched.failures == TROUBLE_AFTER)
            BOOST_LOG_TRIVIAL(warning) << "Fleet: no camera pictures from " << id << ": " << error;
        // Editing the printer gives it a new link, and a camera made with the old one never works again.
        if (!lent)
            watched.camera.reset();
        if (watched.failures >= TROUBLE_AFTER)
            set_state(id, State::NoPicture);
        const auto wait   = SPAGHETTI_PICTURE_INTERVAL * (1 << std::min(watched.failures - 1, MAX_DOUBLINGS));
        watched.next_look = now + std::min<std::chrono::seconds>(wait, MAX_RETRY_WAIT);
        return;
    }
    watched.failures = 0;
    set_state(id, State::Watching);
    if (m_on_picture && now >= watched.next_photo) {
        m_on_picture(id, status.job_name, std::exchange(watched.is_surely_new, false), picture);
        watched.next_photo = now + PHOTO_INTERVAL;
    }

    std::vector<Strand> strands;
    if (!find_closely(*m_detector, picture, strands, error)) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: a camera picture couldn't be checked: " << error;
        return;
    }
    const SpaghettiVerdict verdict = m_judges[id].next(total_confidence(strands), settings.sensitivity);
    if (verdict <= watched.told)
        return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_ignored.count(id) > 0)
            return;
    }
    // Told when it starts to look bad and once more when there is no doubt left.
    watched.told = verdict;
    SpaghettiSighting sighting;
    sighting.printer     = id;
    sighting.job_name    = status.job_name;
    sighting.verdict     = verdict;
    sighting.wants_pause = settings.pause && verdict == SpaghettiVerdict::Failing;
    sighting.picture     = std::move(picture);
    sighting.strands     = std::move(strands);
    m_on_sighting(sighting);
}

} // namespace Slic3r::Fleet
