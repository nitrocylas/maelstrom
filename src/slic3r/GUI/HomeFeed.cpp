#include "HomeFeed.hpp"

#include "BedPictures.hpp"
#include "FleetJobs.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "ModelFavourites.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Fleet/FleetService.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <utility>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr size_t MAX_FAVOURITES = 6;

} // namespace

HomeFeed::HomeFeed(Post post) : m_post(std::move(post)), m_self(std::make_shared<HomeFeed*>(this)) {}

HomeFeed::~HomeFeed()
{
    m_self.reset();
    listen(false);
}

void HomeFeed::page_ready()
{
    m_ready = true;
    m_last_printers.clear();
    send_printers();
    send_projects();
    send_favourites();
    draw_missing_pictures();
}

void HomeFeed::set_visible(bool visible)
{
    if (m_visible == visible)
        return;
    m_visible = visible;
    listen(visible);
    if (visible) {
        send_printers();
        send_projects();
        send_favourites();
        draw_missing_pictures();
    }
}

void HomeFeed::listen(bool on)
{
    Fleet::FleetService* service = wxGetApp().fleet_service();
    if (service == nullptr)
        return;
    service->set_watched(on, Fleet::FleetService::Listener::Home);
    if (!on) {
        service->set_status_listener(nullptr, Fleet::FleetService::Listener::Home);
        return;
    }
    // On the printers' threads. However many of them report, one look at all of them is waiting at most.
    service->set_status_listener(
        [self = std::weak_ptr<HomeFeed*>(m_self), waiting = std::make_shared<std::atomic<bool>>(false)](const std::string&, const Fleet::PrinterStatus&) {
            if (waiting->exchange(true))
                return;
            wxGetApp().CallAfter([self, waiting] {
                waiting->store(false);
                if (const std::shared_ptr<HomeFeed*> feed = self.lock())
                    (*feed)->send_printers();
            });
        },
        Fleet::FleetService::Listener::Home);
}

void HomeFeed::send_printers()
{
    const Fleet::FleetService* service = wxGetApp().fleet_service();
    const FleetJobs*           jobs    = wxGetApp().fleet_jobs();
    if (!m_ready || !m_visible || service == nullptr || jobs == nullptr)
        return;

    json printers = json::array();
    for (const Fleet::PrinterRecord& record : service->printers()) {
        const Fleet::PrinterStatus status = service->status(record.id);
        printers.push_back(json{{"id", record.id},
                                {"name", record.name},
                                {"state", Fleet::to_key(status.state)},
                                {"message", status.message},
                                {"job", status.job_name},
                                {"progress", status.progress},
                                {"seconds_left", status.seconds_left},
                                {"last_print_failed", status.last_print_failed},
                                {"loaded", std::count_if(status.slots.begin(), status.slots.end(), [](const Fleet::FilamentSlot& slot) { return slot.loaded; })},
                                {"queue", jobs->queue_json(record)},
                                {"picture", printer_picture_json(jobs->pictures(), record, status, PictureSize::Small)},
                                {"bed", printer_bed_json(record)}});
    }
    std::string message = json{{"command", "home_printers"}, {"printers", std::move(printers)}}.dump(-1, ' ', false, json::error_handler_t::replace);
    if (message == m_last_printers)
        return;
    m_last_printers = std::move(message);
    m_post(m_last_printers);
}

void HomeFeed::send_projects()
{
    const FleetJobs* jobs = wxGetApp().fleet_jobs();
    if (!m_ready || !m_visible || jobs == nullptr)
        return;
    json projects = json::array();
    for (const std::string& file : recent_project_files()) {
        const fs::path            path = into_path(from_u8(file));
        boost::system::error_code ec;
        const std::time_t         changed = fs::last_write_time(path, ec);
        json                      picture = plate_picture_json(jobs->pictures().project(file), 1., PictureSize::Small);
        // Not opened since there are pictures. Whatever the file brought along is better than nothing.
        const std::string inside = picture.is_null() ? wxGetApp().mainframe->recent_thumbnail(from_u8(file)) : std::string();
        projects.push_back(json{{"path", file}, {"name", into_u8(from_path(path.stem()))}, {"time", ec ? 0 : std::int64_t(changed)},
                                {"missing", bool(ec)}, {"picture", std::move(picture)}, {"thumbnail", inside}});
    }
    m_post(json{{"command", "home_projects"}, {"projects", std::move(projects)}}.dump(-1, ' ', false, json::error_handler_t::replace));
}

// A project he saved somewhere else, or hasn't opened since Home shows pictures.
void HomeFeed::draw_missing_pictures()
{
    FleetJobs* jobs = wxGetApp().fleet_jobs();
    if (!m_ready || !m_visible || jobs == nullptr)
        return;
    jobs->draw_project_files(recent_project_files(), [self = std::weak_ptr<HomeFeed*>(m_self)] {
        if (const std::shared_ptr<HomeFeed*> feed = self.lock()) {
            (*feed)->send_printers();
            (*feed)->send_projects();
        }
    });
}

void HomeFeed::send_favourites()
{
    if (!m_ready || !m_visible)
        return;
    // The Models tab writes this file, and it may not even be open.
    ModelFavourites favourites((fs::path(data_dir()) / FAVOURITES_FILE).string());
    std::string     error;
    if (!favourites.load(error)) {
        BOOST_LOG_TRIVIAL(warning) << "Home: the favourites couldn't be read: " << error;
        return;
    }
    std::vector<ModelFavourite> items = favourites.items();
    std::stable_sort(items.begin(), items.end(), [](const ModelFavourite& a, const ModelFavourite& b) { return a.added > b.added; });
    json list = json::array();
    for (size_t i = 0; i < std::min(items.size(), MAX_FAVOURITES); ++i) {
        const ModelSite* site = find_model_site(items[i].site);
        list.push_back(json{{"title", items[i].title}, {"site", site != nullptr ? site->name : std::string()}, {"thumb", items[i].thumb}, {"link", items[i].link}});
    }
    m_post(json{{"command", "home_favourites"}, {"favourites", std::move(list)}}.dump(-1, ' ', false, json::error_handler_t::replace));
}

}} // namespace Slic3r::GUI
