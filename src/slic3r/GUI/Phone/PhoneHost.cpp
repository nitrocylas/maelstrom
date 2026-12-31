#include "PhoneHost.hpp"

#include "PhoneSharing.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Fleet/FleetService.hpp"
#include "slic3r/Fleet/SpoolEdit.hpp"
#include "slic3r/GUI/BedPictures.hpp"
#include "slic3r/GUI/FleetAlerts.hpp"
#include "slic3r/GUI/FleetJobs.hpp"
#include "slic3r/GUI/FleetNotifier.hpp"
#include "slic3r/GUI/FleetPlateCheck.hpp"
#include "slic3r/GUI/FleetPresets.hpp"
#include "slic3r/GUI/FleetView.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/PageFields.hpp"
#include "slic3r/GUI/PlatePictureStore.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/PrintGuard.hpp"
#include "slic3r/GUI/PrintHistory.hpp"
#include "slic3r/GUI/ProjectTabs.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/post.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <stdexcept>

namespace fs = boost::filesystem;

namespace Slic3r::GUI::Phone {

using nlohmann::json;

namespace {

constexpr const char* ACCESS_FILE   = "phones.json";
constexpr const char* PAGE_FOLDER   = "web/phone";
constexpr auto        UI_LIMIT      = std::chrono::seconds(25);
constexpr auto        NEWS_LIMIT    = std::chrono::seconds(50); // shorter than what mobile networks cut off
// The page asks every two seconds. Quiet for this long means the phone is back in his pocket.
constexpr auto        STILL_LOOKING = std::chrono::seconds(12);
constexpr std::size_t MAX_WAITING   = 12;
constexpr std::size_t MAX_NOTES     = 10;

const std::map<std::string, const char*> PAGE_TYPES = {
    {".html", "text/html; charset=utf-8"}, {".css", "text/css; charset=utf-8"}, {".js", "text/javascript; charset=utf-8"}, {".svg", "image/svg+xml"}};

// What it has in common with the Fleet page.
const std::map<std::string, const char*> SHARED_FILES = {
    {"dom.js", "web/fleet/js/dom.js"}, {"format.js", "web/fleet/js/format.js"}, {"maelstrom.css", "web/include/maelstrom.css"}};

// A printer can put anything in a file name, also bytes that aren't UTF-8.
std::string to_text(const json& value) { return value.dump(-1, ' ', false, json::error_handler_t::replace); }

PhoneAnswer answer_json(const json& value) { return {200, "application/json", to_text(value)}; }
PhoneAnswer answer_error(const std::string& error) { return answer_json(json{{"error", error}}); }

bool read_file(const fs::path& path, std::string& bytes)
{
    boost::nowide::ifstream in(path.string(), std::ios::binary);
    if (!in)
        return false;
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// The picture of what this printer works on, as far as it has got. Empty when there is none of this very job.
fs::path printer_picture(const PlatePictureStore& store, const std::string& printer, const Fleet::PrinterStatus& status)
{
    const fs::path                       folder = store.printer(printer);
    const std::optional<PlatePictureSet> set    = status.job_name.empty() ? std::nullopt : read_plate_set(folder);
    if (!set || !is_same_job(status.job_name, set->title))
        return {};
    // The empty bed has no picture. The first one shows what is coming.
    const int stage = std::max(1, plate_stage_at(printed_part(status)));
    return folder / plate_stage_file(stage, set->has_big ? PictureSize::Big : PictureSize::Small);
}

std::optional<Fleet::JobAction> action_from(const std::string& key)
{
    if (key == "pause")
        return Fleet::JobAction::Pause;
    if (key == "resume")
        return Fleet::JobAction::Resume;
    if (key == "cancel")
        return Fleet::JobAction::Cancel;
    return std::nullopt;
}

} // namespace

std::string late_tap_problem(const std::string& seen_job, double seen_progress, const std::string& seen_state,
                             const Fleet::PrinterStatus& now, Fleet::JobAction action)
{
    Fleet::PrinterStatus seen = now; // only what tells one print from another matters
    seen.job_name             = seen_job;
    seen.progress             = seen_progress;
    if (!is_same_print(seen, now))
        return "The printer is on something else by now. Nothing was sent, look again.";
    if (action != Fleet::JobAction::Cancel && seen_state != Fleet::to_key(now.state))
        return "The print was paused or resumed in the meantime. Nothing was sent.";
    return {};
}

PhoneHost::PhoneHost(Fleet::FleetService& service, FleetJobs& jobs, FleetNotifier& notifier, AppConfig& app_config, const std::string& data_folder)
    : m_service(service), m_jobs(jobs), m_notifier(notifier), m_app_config(app_config), m_access((fs::path(data_folder) / ACCESS_FILE).string()),
      m_files(PhoneFiles::usual_folders()), m_self(std::make_shared<PhoneHost*>(this))
{
    if (!m_access.load(m_error))
        BOOST_LOG_TRIVIAL(error) << "Phone: " << m_error;
    m_jobs.set_phone_listener([this](const json& message) { hear_job(message); });
    m_notifier.set_phone([this](const std::string& printer, const std::string& title, const std::string& body, bool is_warning) {
        hear_alert(printer, title, body, is_warning);
    });
    if (m_app_config.get_bool(SETTING))
        start();
}

PhoneHost::~PhoneHost()
{
    m_jobs.set_phone_listener(nullptr);
    m_notifier.set_phone(nullptr);
    stop();
    m_disk.join();
    m_self.reset(); // the server's thread copies it, so not before that has ended
}

bool PhoneHost::is_test() const { return !m_app_config.get(TEST_SETTING).empty(); }

void PhoneHost::start()
{
    if (m_server != nullptr)
        return;
    m_cameras   = std::make_unique<PhoneCameras>(m_service);
    auto server = std::make_unique<PhoneServer>([this](PhoneRequest request, PhoneReply reply) { handle(std::move(request), std::move(reply)); });
    std::string error;
    m_server = std::move(server); // before it runs, its first request may already use it
    const int port = is_test() ? std::atoi(m_app_config.get(TEST_SETTING).c_str()) : PORT;
    if (!m_server->start(port, error)) {
        m_server.reset();
        m_cameras.reset();
        m_error = "The phone connection couldn't start, maybe another Maelstrom is open: " + error;
        BOOST_LOG_TRIVIAL(error) << "Phone: " << m_error;
        return;
    }
    m_error.clear();
    BOOST_LOG_TRIVIAL(info) << "Phone: listening on 127.0.0.1:" << port;
    if (is_test())
        return;
    {
        std::lock_guard<std::mutex> lock(m_sharing->mutex);
        m_sharing->busy = true;
    }
    boost::asio::post(m_disk, [sharing = m_sharing] {
        std::string address, why;
        share_with_own_devices(PORT, address, why);
        if (!why.empty())
            BOOST_LOG_TRIVIAL(warning) << "Phone: " << why;
        std::lock_guard<std::mutex> lock(sharing->mutex);
        sharing->busy    = false;
        sharing->address = address;
        sharing->error   = why;
    });
}

void PhoneHost::stop()
{
    if (m_server != nullptr)
        m_server->stop(); // its thread uses all of these, also m_server
    m_server.reset();
    m_cameras.reset();
    m_watching = false;
    m_service.set_watched(false, Fleet::FleetService::Listener::Phone);
    std::lock_guard<std::mutex> lock(m_waiting_mutex);
    m_waiting.clear();
}

json PhoneHost::settings_json() const
{
    json phones = json::array();
    for (const PairedPhone& phone : m_access.phones())
        phones.push_back(json{{"id", phone.id}, {"name", phone.name}, {"paired", std::int64_t(phone.paired)}});
    std::lock_guard<std::mutex> lock(m_sharing->mutex);
    return json{{"type", "phone"},
                {"on", m_server != nullptr},
                {"busy", m_sharing->busy},
                {"address", m_server != nullptr ? m_sharing->address : std::string()},
                {"error", !m_error.empty() ? m_error : m_server != nullptr ? m_sharing->error : std::string()},
                {"code", m_code},
                {"phones", std::move(phones)}};
}

void PhoneHost::set_enabled(bool enabled)
{
    m_app_config.set_bool(SETTING, enabled);
    m_app_config.save();
    if (enabled) {
        start();
        return;
    }
    hide_code();
    m_error.clear();
    if (m_server == nullptr)
        return;
    stop();
    if (is_test())
        return;
    boost::asio::post(m_disk, [] {
        std::string why;
        if (!stop_sharing(PORT, why))
            BOOST_LOG_TRIVIAL(warning) << "Phone: " << why;
    });
}

void PhoneHost::show_code() { m_code = m_server != nullptr ? m_access.new_code() : std::string(); }

void PhoneHost::hide_code()
{
    m_access.drop_code();
    m_code.clear();
}

void PhoneHost::forget(const std::string& phone)
{
    if (!m_access.forget(phone, m_error))
        BOOST_LOG_TRIVIAL(error) << "Phone: " << m_error;
}

void PhoneHost::on_disk(PhoneReply reply, std::function<json()> work)
{
    boost::asio::post(m_disk, [reply = std::move(reply), work = std::move(work)] {
        try {
            reply(answer_json(work()));
        } catch (const std::exception& ex) {
            reply(answer_error(ex.what()));
        }
    });
}

void PhoneHost::on_ui(PhoneReply reply, std::function<void(PhoneHost&, const PhoneReply&)> work)
{
    // Given up on means not done either: he sees an error and taps again.
    const auto over = std::make_shared<std::atomic<bool>>(false);
    m_server->after(UI_LIMIT, [reply, over] {
        if (!over->exchange(true))
            reply(answer_error("Maelstrom is busy on the PC and didn't get to it. Try again in a moment."));
    });
    wxGetApp().CallAfter([self = std::weak_ptr<PhoneHost*>(m_self), reply = std::move(reply), work = std::move(work), over] {
        const std::shared_ptr<PhoneHost*> host = self.lock();
        if (host == nullptr || over->exchange(true))
            return;
        try {
            work(**host, reply);
        } catch (const std::invalid_argument& ex) {
            reply(answer_error(ex.what())); // ours, already in words he can use
        } catch (const std::exception& ex) {
            BOOST_LOG_TRIVIAL(error) << "Phone: a tap failed: " << ex.what();
            reply(answer_error(std::string("That didn't work: ") + ex.what()));
        }
    });
}

void PhoneHost::handle(PhoneRequest request, PhoneReply reply)
{
    if (!boost::algorithm::starts_with(request.path, "/api/")) {
        send_page(request.path, reply);
        return;
    }
    const bool is_post = request.method == "POST";
    // Another website can't send this kind without the browser asking us first, and we don't answer that.
    if (is_post && !request.is_json) {
        reply({415, "text/plain", "Only JSON"});
        return;
    }
    if (request.path == "/api/pair" && is_post) {
        pair(request, reply);
        return;
    }
    if (!m_access.allows(request.key)) {
        reply({401, "text/plain", "This phone isn't paired."});
        return;
    }

    const auto field = [&request](const char* name) {
        const auto found = request.query.find(name);
        return found == request.query.end() ? std::string() : found->second;
    };
    if (request.path == "/api/state")
        on_ui(reply, [](PhoneHost& host, const PhoneReply& to) { to(answer_json(host.state())); });
    else if (request.path == "/api/news")
        send_news(std::strtoll(field("after").c_str(), nullptr, 10), reply);
    else if (request.path == "/api/camera")
        m_cameras->ask(field("printer"), [reply](std::string jpeg, std::string error) {
            reply(jpeg.empty() ? PhoneAnswer{503, "text/plain", std::move(error)} : PhoneAnswer{200, "image/jpeg", std::move(jpeg)});
        });
    else if (request.path == "/api/picture")
        on_ui(reply, [which = request.query](PhoneHost& host, const PhoneReply& to) { host.send_picture(which, to); });
    else if (request.path == "/api/spools")
        reply(answer_json(Fleet::spool_choices_json()));
    else if (request.path == "/api/files" && !field("find").empty())
        on_disk(reply, [this, words = field("find")] { return m_files.find(words); });
    else if (request.path == "/api/files")
        on_disk(reply, [this, folder = field("folder")] { return m_files.list(folder); });
    else if (request.path == "/api/do" && is_post) {
        json message = json::parse(request.body, nullptr, false);
        if (!message.is_object()) {
            reply({400, "text/plain", "Not a message"});
            return;
        }
        on_ui(reply, [message = std::move(message)](PhoneHost& host, const PhoneReply& to) { host.act(message, to); });
    } else
        reply({404, "text/plain", "Not here"});
}

void PhoneHost::pair(const PhoneRequest& request, const PhoneReply& reply)
{
    const json message = json::parse(request.body, nullptr, false);
    if (!message.is_object()) {
        reply({400, "text/plain", "Not a message"});
        return;
    }
    std::string       error;
    const std::string key = m_access.pair(text_field(message, "code"), text_field(message, "name"), error);
    BOOST_LOG_TRIVIAL(info) << "Phone: pairing " << (key.empty() ? "refused" : "done"); // never the code or the key
    if (key.empty()) {
        reply({403, "application/json", to_text(json{{"error", error}})});
        return;
    }
    wxGetApp().CallAfter([self = std::weak_ptr<PhoneHost*>(m_self)] {
        if (const std::shared_ptr<PhoneHost*> host = self.lock())
            (*host)->m_code.clear();
    });
    reply(answer_json(json{{"key", key}}));
}

// The page holds nothing private, so it comes without a key.
void PhoneHost::send_page(const std::string& path, const PhoneReply& reply) const
{
    const std::string name = path == "/" ? std::string("index.html") : path.substr(1);
    const bool        fine = std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    });
    const auto     type   = PAGE_TYPES.find(fs::path(name).extension().string());
    const auto     shared = SHARED_FILES.find(name);
    const fs::path file   = fs::path(resources_dir()) / (shared != SHARED_FILES.end() ? fs::path(shared->second) : fs::path(PAGE_FOLDER) / name);
    std::string    bytes;
    if (!fine || type == PAGE_TYPES.end() || !read_file(file, bytes))
        reply({404, "text/plain", "Not here"});
    else
        reply({200, type->second, std::move(bytes)});
}

json PhoneHost::news(std::int64_t after) const
{
    json alerts = json::array(), running = json::array();
    for (const PhoneAlert& alert : m_alerts.after(after)) {
        alerts.push_back(json{{"id", alert.id}, {"printer", alert.printer}, {"title", alert.title}, {"body", alert.body}, {"warning", alert.is_warning}});
        after = alert.id;
    }
    for (const Fleet::PrinterRecord& record : m_service.printers()) {
        const Fleet::PrinterStatus status = m_service.status(record.id);
        if (status.state == Fleet::PrinterState::Printing || status.state == Fleet::PrinterState::Preparing || status.state == Fleet::PrinterState::Paused)
            running.push_back(json{{"name", record.name}, {"state", Fleet::to_key(status.state)}, {"progress", status.progress}, {"seconds_left", status.seconds_left}});
    }
    return json{{"now", after > 0 ? after : clock_ms()}, {"alerts", std::move(alerts)}, {"running", std::move(running)}};
}

void PhoneHost::send_news(std::int64_t after, const PhoneReply& reply)
{
    const PhoneReply tell = [this, after, reply](PhoneAnswer) { reply(answer_json(news(after))); };
    if (after <= 0) { // it has just been paired
        tell({});
        return;
    }
    {
        // In the list before looking, or one that comes in between would wait for the next.
        std::lock_guard<std::mutex> lock(m_waiting_mutex);
        if (m_waiting.size() >= MAX_WAITING)
            m_waiting.erase(m_waiting.begin()); // answered long ago, or a phone that lost its connection
        m_waiting.push_back(tell);
    }
    if (!m_alerts.after(after).empty())
        tell({});
    else
        m_server->after(NEWS_LIMIT, [tell] { tell({}); });
}

void PhoneHost::hear_alert(const std::string& printer, const std::string& title, const std::string& body, bool is_warning)
{
    m_alerts.add({0, printer, title, body, is_warning}, clock_ms());
    std::vector<PhoneReply> waiting;
    {
        std::lock_guard<std::mutex> lock(m_waiting_mutex);
        waiting.swap(m_waiting);
    }
    for (const PhoneReply& tell : waiting)
        tell({});
}

void PhoneHost::note(const std::string& text)
{
    if (m_complaints != nullptr) {
        m_complaints->push_back(text);
        return;
    }
    m_notes.push_back({clock_ms(), text});
    if (m_notes.size() > MAX_NOTES)
        m_notes.pop_front();
}

void PhoneHost::hear_job(const json& message)
{
    const std::string type = text_field(message, "type");
    if (type == "error") {
        note(text_field(message, "message"));
        return;
    }
    if (type == "check")
        m_check = message;
    if (type != "job")
        return;
    const std::string printer = text_field(message, "printer"), stage = text_field(message, "stage");
    // The printer itself shows the print from here on.
    if (stage == "done" || stage == "cancelled" || stage == "queued")
        m_job_news.erase(printer);
    else {
        json news = message;
        const auto look = news.find("look"); // addresses of files on this PC
        news["look"]    = look != news.end() && !look->is_null();
        m_job_news[printer] = std::move(news);
    }
}

json PhoneHost::project() const
{
    json about = FleetJobs::project_json();
    if (about.is_null())
        return about;
    about["file"] = into_u8(wxGetApp().plater()->get_project_filename(".3mf"));
    // Another model can't be picked from the phone, so it says beforehand which printers this isn't for.
    const PresetBundle& bundle = *wxGetApp().preset_bundle; // project_json gives nothing without one
    about["made_for"]          = bundle.printers.get_edited_preset().name;
    about["not_for"]           = json::array();
    for (const Fleet::PrinterRecord& record : m_service.printers())
        if (!is_prepared_for(bundle, record))
            about["not_for"].push_back(record.id);
    return about;
}

// Otherwise the printers are only read twice a minute, and a tap on pause would seem to do nothing.
void PhoneHost::keep_watching()
{
    m_looked = std::chrono::steady_clock::now();
    if (m_watching || m_server == nullptr)
        return;
    m_watching = true;
    m_service.set_watched(true, Fleet::FleetService::Listener::Phone);
    m_server->after(STILL_LOOKING, [self = std::weak_ptr<PhoneHost*>(m_self)] {
        wxGetApp().CallAfter([self] {
            const std::shared_ptr<PhoneHost*> host = self.lock();
            if (host == nullptr)
                return;
            (*host)->m_watching = false;
            if (std::chrono::steady_clock::now() - (*host)->m_looked < STILL_LOOKING)
                (*host)->keep_watching();
            else
                (*host)->m_service.set_watched(false, Fleet::FleetService::Listener::Phone);
        });
    });
}

json PhoneHost::state()
{
    keep_watching();
    json printers = json::array(), jobs = json::array(), notes = json::array(), recent = json::array();
    PrintGuard* guard = wxGetApp().print_guard();
    for (const Fleet::PrinterRecord& record : m_service.printers()) {
        if (m_job_news.count(record.id) > 0)
            m_jobs.printer_changed(record.id); // the Fleet page does this, but only while it is open
        const Fleet::PrinterStatus status  = m_service.status(record.id);
        const fs::path             picture = printer_picture(m_jobs.pictures(), record.id, status);
        printers.push_back(json{{"id", record.id},
                                {"name", record.name},
                                {"kind", Fleet::to_key(record.kind)},
                                {"status", Fleet::to_json(status)},
                                {"has_camera", camera_key(m_service, record.id) != Fleet::to_key(Fleet::CameraKind::None)},
                                {"picture", picture.empty() ? std::string() : status.job_name + picture.filename().string()},
                                {"queue", m_jobs.queue_json(record)},
                                {"watch", guard != nullptr ? guard->status_json(record.id) : json()}});
    }
    for (const auto& [printer, job] : m_job_news)
        jobs.push_back(job);
    for (const Note& said : m_notes)
        notes.push_back(json{{"id", said.id}, {"text", said.text}});
    for (const std::string& file : recent_project_files()) {
        const fs::path            path = into_path(from_u8(file));
        boost::system::error_code failed;
        if (is_project_file(path) && fs::exists(path, failed))
            recent.push_back(json{{"name", into_u8(from_path(path.filename()))}, {"folder", into_u8(from_path(path.parent_path().filename()))}, {"path", file}});
    }
    MainFrame* frame = wxGetApp().mainframe;
    return json{{"printers", std::move(printers)},
                {"jobs", std::move(jobs)},
                {"notes", std::move(notes)},
                {"recent", std::move(recent)},
                {"project", project()},
                {"check", m_check},
                {"opening", !m_opening.empty() ? m_opening : frame != nullptr && frame->is_opening_project() ? std::string("a project") : std::string()},
                {"pc_asks", frame != nullptr && !frame->IsEnabled()}};
}

void PhoneHost::act(const json& message, const PhoneReply& reply)
{
    const std::string type = text_field(message, "type"), id = text_field(message, "id");
    if (type == "printer.control") {
        control(id, message, reply);
        return;
    }
    if (type == "printer.light" || type == "printer.adjust" || type == "printer.spool") {
        change_printer(type, id, message, reply);
        return;
    }
    if (type == "file.open") {
        open_file(text_field(message, "path"), reply);
        return;
    }
    if (type == "watch.ignore") {
        if (PrintGuard* guard = wxGetApp().print_guard())
            guard->ignore(id);
        reply(answer_error({}));
        return;
    }
    if (type == "job.dismiss") { // a failed one he has read
        const auto job = m_job_news.find(text_field(message, "printer"));
        if (job != m_job_news.end() && text_field(job->second, "stage") == "failed")
            m_job_news.erase(job);
        reply(answer_error({}));
        return;
    }

    json asked = message;
    // Levelling needs a clear yes from the phone. The Creator is never levelled, its link leaves it off whatever comes.
    asked["level_bed"] = bool_field(message, "level_bed", false);
    std::vector<std::string> complaints;
    m_complaints       = &complaints;
    bool known         = false;
    try {
        known = m_jobs.handle(type, asked);
    } catch (...) {
        m_complaints = nullptr;
        throw;
    }
    m_complaints = nullptr;
    if (!known)
        BOOST_LOG_TRIVIAL(warning) << "Phone: unknown message " << type;
    std::string error = known ? std::string() : std::string("Maelstrom on the PC doesn't know this. Update it.");
    for (const std::string& complaint : complaints)
        error += (error.empty() ? "" : " ") + complaint;
    reply(answer_error(error));
}

void PhoneHost::control(const std::string& id, const json& message, const PhoneReply& reply)
{
    const std::optional<Fleet::JobAction> action = action_from(text_field(message, "action"));
    if (!action) {
        reply(answer_error("Maelstrom doesn't know that button."));
        return;
    }
    if (m_jobs.is_sending(id)) {
        // It would wait behind the upload and then hit whatever is printing by that time.
        reply(answer_error("A file is being sent to this printer. Cancel the sending first."));
        return;
    }
    const auto        progress = message.find("progress");
    const std::string late     = late_tap_problem(text_field(message, "job"), progress != message.end() && progress->is_number() ? progress->get<double>() : 0.,
                                                  text_field(message, "state"), m_service.status(id), *action);
    if (!late.empty()) {
        reply(answer_error(late));
        return;
    }
    BOOST_LOG_TRIVIAL(info) << "Phone: " << text_field(message, "action") << " for " << id;
    if (m_service.control(id, *action, [reply](const Fleet::Result& result) { reply(answer_error(result.ok ? std::string() : result.error)); }))
        m_service.poll_soon(id);
    else
        reply(answer_error("That printer isn't connected any more."));
}

void PhoneHost::change_printer(const std::string& type, const std::string& id, const json& message, const PhoneReply& reply)
{
    if (m_jobs.is_sending(id)) {
        reply(answer_error("A file is being sent to this printer. Try again once that is done."));
        return;
    }
    const auto done   = [reply](const Fleet::Result& result) { reply(answer_error(result.ok ? std::string() : result.error)); };
    bool       posted = false;
    if (type == "printer.light")
        posted = m_service.post(id, [done, on = bool_field(message, "value", false)](Fleet::PrinterLink& link) { done(link.set_light(on)); });
    else if (type == "printer.spool")
        posted = m_service.set_spool(id, {int_field(message, "unit", 0), int_field(message, "index", 0), text_field(message, "spool"), text_field(message, "color")}, done);
    else {
        const std::optional<Fleet::SettingKind> kind  = Fleet::setting_kind_from_key(text_field(message, "key"));
        const auto                              value = message.find("value");
        if (!kind || value == message.end() || !value->is_number()) {
            reply(answer_error("That setting can't be changed."));
            return;
        }
        posted = m_service.adjust(id, *kind, int_field(message, "index", 0), value->get<double>(), done);
    }
    if (!posted)
        reply(answer_error("That printer isn't connected any more."));
}

void PhoneHost::open_file(const std::string& file, const PhoneReply& reply)
{
    const fs::path path  = m_files.checked_file(file, wxGetApp().app_config->get_recent_projects());
    MainFrame*     frame = wxGetApp().mainframe;
    if (frame == nullptr || !m_opening.empty() || frame->is_opening_project()) {
        reply(answer_error("Another project is still being opened. Wait for it, then try again."));
        return;
    }
    if (!frame->IsEnabled()) {
        reply(answer_error("A window in Maelstrom on the PC is waiting for an answer, so nothing can be opened."));
        return;
    }
    m_opening = into_u8(from_path(path.filename()));
    reply(answer_error({})); // the phone follows it in the state, opening can take a while
    wxGetApp().CallAfter([self = std::weak_ptr<PhoneHost*>(m_self), path = from_path(path)] {
        MainFrame* window = wxGetApp().mainframe;
        // The same way as a click on Home: the open project keeps its tab.
        const TabRoom room = window->show_or_make_room(into_u8(path));
        if (room == TabRoom::Shown)
            window->select_tab(TAB_ID_PREPARE);
        else if (room == TabRoom::Made)
            wxGetApp().plater()->load_project(path, "<loadall>"); // this one never asks how to open it
        if (const std::shared_ptr<PhoneHost*> host = self.lock()) {
            (*host)->m_opening.clear();
            if (room == TabRoom::Refused)
                (*host)->note("The file wasn't opened, because the project that is open now couldn't be put away.");
        }
    });
}

void PhoneHost::send_picture(const std::map<std::string, std::string>& which, const PhoneReply& reply) const
{
    const auto field = [&which](const char* name) {
        const auto found = which.find(name);
        return found == which.end() ? std::string() : found->second;
    };
    fs::path file;
    if (const std::string printer = field("printer"); !printer.empty())
        // Its name makes a folder, so it has to be one of ours.
        for (const Fleet::PrinterRecord& record : m_service.printers()) {
            if (record.id == printer)
                file = printer_picture(m_jobs.pictures(), printer, m_service.status(printer));
        }
    else if (const std::string look = m_jobs.look_folder(field("job")); !look.empty())
        file = fs::path(look) / plate_stage_file(PlatePictureSet::STAGES, PictureSize::Big);
    std::string bytes;
    if (file.empty() || !read_file(file, bytes))
        reply({404, "text/plain", "No picture"});
    else
        reply({200, "image/png", std::move(bytes)});
}

} // namespace Slic3r::GUI::Phone
