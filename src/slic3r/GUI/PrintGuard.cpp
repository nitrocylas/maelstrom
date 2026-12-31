#include "PrintGuard.hpp"

#include "FleetNotifier.hpp"
#include "GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Fleet/FleetService.hpp"
#include "slic3r/Fleet/PictureJpeg.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>

#include <nlohmann/json.hpp>

#include <wx/base64.h>

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr const char* CONFIG_SECTION = "spaghetti_watch"; // printer id -> read_watch_settings
constexpr const char* ALBUM_FOLDER   = "fleet/watch";
constexpr int         PICTURE_WIDTH  = 960;               // enough to judge it by eye
constexpr int         ALBUM_WIDTH    = 1280;              // the detector learns from these, so as they came

struct Sensitivity
{
    const char* key;
    double      value;
};
// Obico lets its users go from 0.8 to 1.2.
constexpr Sensitivity SENSITIVITIES[] = {{"low", 0.8}, {"normal", 1.0}, {"high", 1.25}};

const char* state_key(Fleet::SpaghettiWatch::State state)
{
    switch (state) {
    case Fleet::SpaghettiWatch::State::Off: return "off";
    case Fleet::SpaghettiWatch::State::Waiting: return "waiting";
    case Fleet::SpaghettiWatch::State::Watching: return "watching";
    case Fleet::SpaghettiWatch::State::NoPicture: return "no_picture";
    }
    return "off";
}

json jpeg_json(const std::string& jpeg) { return wxBase64Encode(jpeg.data(), jpeg.size()).ToStdString(); }

// The pictures are an extra. A full disk mustn't take the app down.
template<class Fn> void with_album(const char* what, Fn fn)
{
    try {
        fn();
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: " << what << " failed: " << ex.what();
    }
}

bool is_over(const Fleet::PrinterStatus& status, const std::string& job_name)
{
    using State = Fleet::PrinterState;
    return status.state == State::Idle || status.state == State::Finished || status.state == State::Error ||
           ((status.state == State::Printing || status.state == State::Paused) && status.job_name != job_name);
}

} // namespace

double sensitivity_from_key(const std::string& key)
{
    for (const Sensitivity& sensitivity : SENSITIVITIES)
        if (key == sensitivity.key)
            return sensitivity.value;
    return 1;
}

const char* sensitivity_key(double value)
{
    for (const Sensitivity& sensitivity : SENSITIVITIES)
        if (value == sensitivity.value)
            return sensitivity.key;
    return "normal";
}

Fleet::WatchSettings read_watch_settings(const std::string& text)
{
    std::istringstream words(text);
    std::string        on, sensitivity, pause;
    words >> on >> sensitivity >> pause;
    Fleet::WatchSettings settings;
    settings.enabled     = on != "off";
    settings.sensitivity = sensitivity_from_key(sensitivity);
    settings.pause       = pause == "pause";
    return settings;
}

std::string write_watch_settings(const Fleet::WatchSettings& settings)
{
    return std::string(settings.enabled ? "on " : "off ") + sensitivity_key(settings.sensitivity) + (settings.pause ? " pause" : " tell");
}

PrintGuard::PrintGuard(Fleet::FleetService& service, AppConfig& app_config, FleetNotifier& notifier)
    : m_service(service)
    , m_app_config(app_config)
    , m_notifier(notifier)
    , m_album(boost::filesystem::path(data_dir()) / ALBUM_FOLDER)
    , m_self(std::make_shared<PrintGuard*>(this))
    , m_watch(Fleet::SpaghettiWatch::real_sources(service, (boost::filesystem::path(resources_dir()) / "spaghetti").string()),
              [self = std::weak_ptr<PrintGuard*>(m_self)](const Fleet::SpaghettiSighting& sighting) {
                  wxGetApp().CallAfter([self, sighting]() {
                      if (const std::shared_ptr<PrintGuard*> guard = self.lock())
                          (*guard)->receive(sighting);
                  });
              },
              [self = std::weak_ptr<PrintGuard*>(m_self)](const std::string& printer, const std::string& job, bool is_new, const Fleet::Picture& picture) {
                  wxGetApp().CallAfter([self, printer, job, is_new, picture]() {
                      const std::shared_ptr<PrintGuard*> guard = self.lock();
                      if (guard == nullptr)
                          return;
                      with_album("keeping a picture of a print", [&]() {
                          const std::time_t now = std::time(nullptr);
                          (*guard)->m_album.begin(printer, job, is_new, now);
                          (*guard)->m_album.add(printer, to_jpeg(picture, ALBUM_WIDTH), now);
                      });
                  });
              })
{
    for (const Fleet::PrinterRecord& record : m_service.printers())
        m_watch.set_settings(record.id, read_watch_settings(m_app_config.get(CONFIG_SECTION, record.id)));
    m_watch.start();
}

PrintGuard::~PrintGuard()
{
    m_self.reset();
    m_watch.stop();
}

void PrintGuard::receive(Fleet::SpaghettiSighting sighting)
{
    // He may have stopped it in the second between the picture and here.
    if (is_over(m_service.status(sighting.printer), sighting.job_name))
        return;
    BOOST_LOG_TRIVIAL(warning) << "Fleet: " << sighting.printer << " looks like spaghetti, "
                               << (sighting.verdict == Fleet::SpaghettiVerdict::Failing ? "surely" : "maybe");
    Alert alert;
    alert.key      = ++m_last_key;
    alert.job_name = sighting.job_name;
    alert.verdict  = sighting.verdict;
    alert.jpeg     = to_jpeg(sighting.picture, PICTURE_WIDTH);
    alert.strands  = std::move(sighting.strands);
    m_alerts[sighting.printer] = std::move(alert);

    if (sighting.wants_pause)
        pause(sighting.printer, sighting.job_name);
    else
        m_notifier.tell_spaghetti(sighting.printer, sighting.verdict == Fleet::SpaghettiVerdict::Failing);
    m_service.poll_soon(sighting.printer); // the pages get it with the next status
}

void PrintGuard::pause(const std::string& printer, const std::string& job_name)
{
    const auto done = [self = std::weak_ptr<PrintGuard*>(m_self), printer, job_name](const Fleet::Result& result) {
        wxGetApp().CallAfter([self, printer, job_name, ok = result.ok, error = result.error]() {
            const std::shared_ptr<PrintGuard*> guard = self.lock();
            if (guard == nullptr)
                return;
            const auto alert = (*guard)->m_alerts.find(printer);
            if (ok && alert != (*guard)->m_alerts.end() && alert->second.job_name == job_name)
                alert->second.paused = true;
            if (ok)
                return; // the printer's own pause is news already
            BOOST_LOG_TRIVIAL(error) << "Fleet: pausing a failing print didn't work: " << error;
            (*guard)->m_notifier.tell_spaghetti(printer, true);
        });
    };
    if (!m_service.control(printer, Fleet::JobAction::Pause, done))
        m_notifier.tell_spaghetti(printer, true);
}

void PrintGuard::ignore(const std::string& printer)
{
    const auto alert = m_alerts.find(printer);
    if (alert != m_alerts.end())
        with_album("keeping a false alarm", [&]() { m_album.keep_as_fine(printer, alert->second.jpeg, std::time(nullptr)); });
    m_alerts.erase(printer);
    m_watch.ignore(printer);
    m_service.poll_soon(printer);
}

void PrintGuard::lend(const std::string& printer, std::string jpeg)
{
    m_watch.lend(printer, std::move(jpeg), Fleet::SpaghettiWatch::Clock::now());
}

void PrintGuard::change(const std::string& printer, bool enabled, const std::string& sensitivity, bool pause)
{
    const Fleet::WatchSettings settings{enabled, sensitivity_from_key(sensitivity), pause};
    m_app_config.set(CONFIG_SECTION, printer, write_watch_settings(settings));
    m_app_config.save();
    m_watch.set_settings(printer, settings);
    if (!enabled)
        m_alerts.erase(printer);
    m_service.poll_soon(printer);
}

json PrintGuard::status_json(const std::string& printer)
{
    const std::shared_ptr<Fleet::PrinterLink> link   = m_service.link(printer);
    const Fleet::CameraKind                   camera = link != nullptr ? link->camera().kind : Fleet::CameraKind::None;
    const Fleet::WatchSettings settings = read_watch_settings(m_app_config.get(CONFIG_SECTION, printer));
    json                       watch{{"possible", camera != Fleet::CameraKind::None},
                                     {"enabled", settings.enabled},
                                     {"sensitivity", sensitivity_key(settings.sensitivity)},
                                     {"pause", settings.pause},
                                     {"state", state_key(m_watch.state(printer))},
                                     {"photos", m_album.pictures(printer).size()},
                                     {"alert", nullptr}};
    const auto found = m_alerts.find(printer);
    if (found == m_alerts.end())
        return watch;
    if (is_over(m_service.status(printer), found->second.job_name)) {
        m_alerts.erase(found);
        return watch;
    }
    watch["alert"] = json{{"key", found->second.key},
                          {"level", found->second.verdict == Fleet::SpaghettiVerdict::Failing ? "failing" : "suspicious"},
                          {"paused", found->second.paused}};
    return watch;
}

json PrintGuard::picture_json(const std::string& printer) const
{
    const auto found = m_alerts.find(printer);
    if (found == m_alerts.end() || found->second.jpeg.empty())
        return nullptr;
    json strands = json::array();
    for (const Fleet::Strand& strand : found->second.strands)
        strands.push_back(json::array({strand.left, strand.top, strand.right, strand.bottom}));
    return json{{"type", "watch.picture"},
                {"id", printer},
                {"key", found->second.key},
                {"jpeg", jpeg_json(found->second.jpeg)},
                {"strands", std::move(strands)}};
}

json PrintGuard::album_json(const std::string& printer) const
{
    json album{{"type", "watch.album"}, {"id", printer}, {"job", ""}, {"marked", -1}, {"taken", json::array()}};
    with_album("reading the pictures of a print", [&]() {
        album["job"]    = m_album.job(printer);
        album["marked"] = m_album.marked(printer);
        album["taken"]  = m_album.pictures(printer);
    });
    return album;
}

json PrintGuard::photo_json(const std::string& printer, std::time_t taken) const
{
    return json{{"type", "watch.photo"}, {"id", printer}, {"taken", taken}, {"jpeg", jpeg_json(m_album.picture(printer, taken))}};
}

json PrintGuard::mark(const std::string& printer, std::time_t first_bad)
{
    std::string error;
    const bool  ok = m_album.mark(printer, first_bad, error);
    return json{{"type", "watch.marked"}, {"id", printer}, {"marked", m_album.marked(printer)}, {"error", ok ? std::string() : error}};
}

}} // namespace Slic3r::GUI
