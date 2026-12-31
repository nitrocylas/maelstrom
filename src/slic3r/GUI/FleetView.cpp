#include "FleetView.hpp"

#include "FleetJobs.hpp"
#include "FleetNotifier.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "PageFields.hpp"
#include "PcCameraAccess.hpp"
#include "PrintGuard.hpp"
#include "Widgets/WebHosting.hpp"
#include "Widgets/WebView.hpp"
#include "Widgets/WebViewHostDialog.hpp"
#include "libslic3r/Utils.hpp"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <utility>

#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>

#include <wx/base64.h>
#include <wx/sizer.h>
#include <wx/toplevel.h>
#include <wx/utils.h>
#include <wx/webview.h>

namespace Slic3r { namespace GUI {

using nlohmann::json;

std::string camera_key(const Fleet::FleetService& service, const std::string& id)
{
    const std::shared_ptr<Fleet::PrinterLink> link = service.link(id);
    return Fleet::to_key(link != nullptr ? link->camera().kind : Fleet::CameraKind::None);
}

namespace {

// Long enough to look something up in Prepare and come back without the page starting over.
constexpr int PAGE_LINGER_MS = 15 * 1000;

// Printers with their own camera protocol send about one picture a second. Much more than
// that would only pile up scripts in the browser process.
constexpr auto   MIN_FRAME_GAP      = std::chrono::milliseconds(100);
constexpr size_t MAX_FRAME_BYTES    = 4 * 1024 * 1024;
constexpr size_t MAX_OFFER_BYTES    = 64 * 1024;
constexpr size_t MAX_CAMERA_ERRANDS = 64;

std::optional<Fleet::JobAction> job_action(const std::string& key)
{
    if (key == "pause")
        return Fleet::JobAction::Pause;
    if (key == "resume")
        return Fleet::JobAction::Resume;
    if (key == "cancel")
        return Fleet::JobAction::Cancel;
    return std::nullopt;
}

bool is_web_address(const wxString& url) { return url.StartsWith("http://") || url.StartsWith("https://"); }

} // namespace

// Talking to a camera can take until its timeout, so it happens here one after another.
// Nothing is thrown away when the panel goes: a "stop" that is still waiting has to arrive.
class FleetView::BackgroundQueue
{
public:
    BackgroundQueue() : m_thread([this]() { run(); }) {}
    ~BackgroundQueue()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_closing = true;
        }
        m_wake.notify_one();
        m_thread.join();
    }

    bool add(std::function<void()> errand)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_errands.size() >= MAX_CAMERA_ERRANDS)
                return false;
            m_errands.push_back(std::move(errand));
        }
        m_wake.notify_one();
        return true;
    }

private:
    void run()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        for (;;) {
            m_wake.wait(lock, [this]() { return m_closing || !m_errands.empty(); });
            if (m_errands.empty())
                return;
            std::function<void()> errand = std::move(m_errands.front());
            m_errands.pop_front();
            lock.unlock();
            try {
                errand();
            } catch (const std::exception& ex) {
                BOOST_LOG_TRIVIAL(error) << "Fleet: camera trouble: " << ex.what();
            }
            errand = nullptr; // it may hold the last reference to a link
            lock.lock();
        }
    }

    std::mutex                        m_mutex;
    std::condition_variable           m_wake;
    std::deque<std::function<void()>> m_errands;
    bool                              m_closing = false;
    std::thread                       m_thread; // last, it uses all of the above
};

// Holds the newest picture only. If the page can't keep up it misses some, they never queue.
struct FleetView::FrameMailbox
{
    std::mutex                            mutex;
    std::string                           jpeg;
    std::chrono::steady_clock::time_point last{};
    bool                                  on_its_way = false;
    bool                                  closed     = false;
};

// Printers report every second or so. However busy the UI thread is, each one waits in here once.
struct FleetView::StatusMailbox
{
    std::mutex            mutex;
    std::set<std::string> printers;
};

FleetView::FleetView(wxWindow* parent, const char* page, Fleet::FleetService::Listener listener)
    : wxPanel(parent, wxID_ANY), m_page(page), m_listener(listener), m_close_timer(this), m_self(std::make_shared<FleetView*>(this))
{
    SetBackgroundColour(wxGetApp().get_window_default_clr());
    SetSizer(new wxBoxSizer(wxVERTICAL));
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { close_page(); }, m_close_timer.GetId());
    // wx drops these bindings by itself when the panel goes before the window does.
    if (wxWindow* window = wxGetTopLevelParent(this)) {
        window->Bind(wxEVT_ICONIZE, &FleetView::on_iconize, this);
        window->Bind(wxEVT_ACTIVATE, &FleetView::on_activate, this);
    }
}

FleetView::~FleetView()
{
    m_self.reset();
    FleetView::shutdown();
}

void FleetView::shutdown()
{
    m_shut_down = true;
    m_close_timer.Stop();
    close_page();
    close_all_cameras(); // before the queue, which is waited for
    m_camera_queue.reset();
}

void FleetView::post_to_ui(const std::weak_ptr<FleetView*>& self, std::function<void(FleetView&)> fn)
{
    wxGetApp().CallAfter([self, fn = std::move(fn)]() {
        if (const std::shared_ptr<FleetView*> panel = self.lock())
            fn(**panel);
    });
}

bool FleetView::Show(bool show)
{
    const bool changed = wxPanel::Show(show);
    m_shown            = show;
    update_visibility();
    return changed;
}

void FleetView::on_iconize(wxIconizeEvent& event)
{
    m_iconized = event.IsIconized();
    update_visibility();
    event.Skip();
}

// He came back from another program, with this page still open.
void FleetView::on_activate(wxActivateEvent& event)
{
    if (event.GetActive() && is_on_screen())
        hide_notification();
    event.Skip();
}

void FleetView::hide_notification()
{
    if (FleetNotifier* notifier = wxGetApp().fleet_notifier())
        notifier->hide();
}

void FleetView::update_visibility()
{
    // Creating a web view runs the event loop, so we can get here while there is only half of one.
    // open_page() has another look when it is done.
    if (m_shut_down || m_opening)
        return;
    const bool visible = is_on_screen();
    if (Fleet::FleetService* service = wxGetApp().fleet_service())
        service->set_watched(visible, m_listener);

    if (!visible) {
        if (m_browser == nullptr)
            return;
        // WebView2 doesn't notice that its window is hidden, so the page has to be told. It ends the
        // streams it opened itself and asks for all of them again when he comes back.
        send_visibility();
        close_all_cameras();
        m_browser->Show(false);
        m_close_timer.StartOnce(PAGE_LINGER_MS);
        return;
    }

    m_close_timer.Stop();
    hide_notification();
    if (m_browser == nullptr) {
        open_page();
        return;
    }
    m_browser->Show(!m_covered);
    Layout();
    send_visibility();
    if (m_page_ready)
        on_page_back();
}

void FleetView::show_page(bool show)
{
    m_covered = !show;
    if (m_browser != nullptr && is_on_screen())
        m_browser->Show(show);
    Layout();
}

void FleetView::open_page()
{
    if (wxGetApp().fleet_service() == nullptr || wxGetApp().fleet_jobs() == nullptr)
        return;
    m_opening = true;
    m_browser = WebView::CreateWebView(this, wxEmptyString);
    m_opening = false;

    m_browser->SetBackgroundColour(GetBackgroundColour());
    // The view itself comes later, before that there is nothing to set it on.
    m_browser->Bind(wxEVT_WEBVIEW_CREATED, [view = m_browser](wxWebViewEvent& event) {
        allow_pc_camera(view);
        event.Skip();
    });
    m_browser->AddUserScript(wxString::FromUTF8(WebViewHostDialog::theme_user_script()));
    m_browser->AddUserScript(wxString::FromUTF8(web_hosting::orca_bridge_script()));
    m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &FleetView::on_web_message, this);
    m_browser->Bind(wxEVT_WEBVIEW_NAVIGATING, &FleetView::on_navigating, this);
    m_browser->Bind(wxEVT_WEBVIEW_NEWWINDOW, &FleetView::on_new_window, this);
    m_browser->Bind(EVT_WEBVIEW_RECREATED, &FleetView::on_theme_changed, this);
    GetSizer()->Add(m_browser, 1, wxEXPAND);
    m_browser->Show(!m_covered);
    Layout();
    WebView::LoadUrl(m_browser, file_url_from_path(boost::filesystem::path(resources_dir()) / m_page));

    // Called on the printers' own threads.
    auto mailbox = std::make_shared<StatusMailbox>();
    wxGetApp().fleet_service()->set_status_listener(
        [self = std::weak_ptr<FleetView*>(m_self), mailbox](const std::string& id, const Fleet::PrinterStatus&) {
            {
                std::lock_guard<std::mutex> lock(mailbox->mutex);
                if (!mailbox->printers.insert(id).second)
                    return;
            }
            post_to_ui(self, [mailbox, id](FleetView& panel) {
                {
                    std::lock_guard<std::mutex> lock(mailbox->mutex);
                    mailbox->printers.erase(id);
                }
                panel.send_status(id);
            });
        },
        m_listener);

    // The tab may have been left again while the view was being made.
    if (!is_on_screen())
        update_visibility();
}

void FleetView::close_page()
{
    if (m_browser == nullptr || m_opening)
        return;
    if (Fleet::FleetService* service = wxGetApp().fleet_service())
        service->set_status_listener(nullptr, m_listener);
    on_page_closed();
    close_all_cameras();
    m_page_ready = false;
    if (wxSizer* sizer = GetSizer())
        sizer->Detach(m_browser);
    m_browser->Destroy();
    m_browser = nullptr;
}

void FleetView::post(const json& message)
{
    if (m_browser == nullptr || !m_page_ready)
        return;
    // A printer can put anything in a file name, also bytes that aren't UTF-8.
    const std::string text = message.dump(-1, ' ', false, json::error_handler_t::replace);
    WebView::RunScript(m_browser, "window.__orcaDispatch({data:" + wxString::FromUTF8(text) + "})");
}

void FleetView::on_web_message(wxWebViewEvent& event)
{
    const json envelope = json::parse(event.GetString().utf8_string(), nullptr, false);
    if (!envelope.is_object() || text_field(envelope, "channel") != "orca" || text_field(envelope, "kind") != "message")
        return;
    const auto message = envelope.find("data");
    if (message == envelope.end() || !message->is_object())
        return;
    try {
        receive(*message);
    } catch (const std::exception& ex) {
        // Only the type, the message itself can hold an access code.
        BOOST_LOG_TRIVIAL(error) << "Fleet: \"" << text_field(*message, "type") << "\" failed: " << ex.what();
        send_error(std::string("That didn't work: ") + ex.what());
    }
}

void FleetView::on_navigating(wxWebViewEvent& event)
{
    // The page stays where it is, its links open in the browser.
    if (is_web_address(event.GetURL()))
        event.Veto();
    else
        event.Skip();
}

void FleetView::on_new_window(wxWebViewEvent& event)
{
    if (is_web_address(event.GetURL()))
        wxLaunchDefaultBrowser(event.GetURL());
}

void FleetView::on_theme_changed(wxCommandEvent&)
{
    // Not skipped on purpose, the page would be reloaded otherwise.
    SetBackgroundColour(wxGetApp().get_window_default_clr());
    m_browser->SetBackgroundColour(GetBackgroundColour());
    Refresh();
    WebView::RunScript(m_browser, wxString::FromUTF8(WebViewHostDialog::theme_apply_script()));
}

void FleetView::receive(const json& message)
{
    if (wxGetApp().fleet_service() == nullptr || wxGetApp().fleet_jobs() == nullptr)
        return;
    const std::string type = text_field(message, "type");
    const std::string id   = text_field(message, "id");

    if (type == "ready") {
        m_page_ready = true;
        // First, so no camera starts if the tab was left while the page was loading.
        send_visibility();
        on_page_ready();
    } else if (type == "printer.control")
        control_printer(id, text_field(message, "action"));
    else if (type == "printer.light")
        switch_light(id, bool_field(message, "value", false));
    else if (type == "printer.plate_clear")
        confirm_plate_clear(id);
    else if (type == "printer.adjust")
        adjust_printer(id, message);
    else if (type == "printer.spool")
        set_spool(id, message);
    else if (type == "camera.open")
        open_camera(id);
    else if (type == "camera.offer")
        answer_camera(id, text_field(message, "sdp"));
    else if (type == "camera.close")
        close_camera(id);
    else if (type == "camera.still")
        lend_still(id, text_field(message, "jpeg"));
    else if (type.rfind("watch.", 0) == 0)
        handle_watch(type, id, message);
    else if (!handle(type, message))
        BOOST_LOG_TRIVIAL(warning) << "Fleet: the page sent an unknown message: " << type;
}

void FleetView::send_status(const std::string& id)
{
    Fleet::FleetService* service = wxGetApp().fleet_service();
    if (service == nullptr || !m_page_ready)
        return;
    json message{{"type", "status"}, {"id", id}, {"status", Fleet::to_json(service->status(id))}, {"camera", camera_key(*service, id)}};
    if (PrintGuard* guard = wxGetApp().print_guard())
        message["watch"] = guard->status_json(id);
    add_to_status(message, id);
    post(message);
    on_status_sent(id);
}

void FleetView::handle_watch(const std::string& type, const std::string& id, const json& message)
{
    PrintGuard* guard = wxGetApp().print_guard();
    if (guard == nullptr)
        return;
    if (type == "watch.ignore")
        guard->ignore(id);
    else if (type == "watch.set")
        guard->change(id, bool_field(message, "enabled", true), text_field(message, "sensitivity"), bool_field(message, "pause", false));
    else if (type == "watch.album")
        post(guard->album_json(id));
    else if (type == "watch.photo")
        post(guard->photo_json(id, int_field(message, "taken", 0)));
    else if (type == "watch.mark")
        post(guard->mark(id, int_field(message, "first", 0)));
    else if (type == "watch.picture") {
        const json picture = guard->picture_json(id);
        if (!picture.is_null())
            post(picture);
    }
}

void FleetView::send_visibility() { post(json{{"type", "visible"}, {"value", is_on_screen()}}); }

void FleetView::send_error(const std::string& message) { post(json{{"type", "error"}, {"message", message}}); }

void FleetView::control_printer(const std::string& id, const std::string& action_key)
{
    const std::optional<Fleet::JobAction> action = job_action(action_key);
    if (!action) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: unknown printer action " << action_key;
        return;
    }
    if (wxGetApp().fleet_jobs()->is_sending(id)) {
        // It would wait behind the upload and then hit whatever is printing by that time.
        send_error("A file is being sent to this printer. Cancel the sending first, or use the printer's screen.");
        return;
    }
    Fleet::FleetService* service = wxGetApp().fleet_service();
    const bool           posted  = service->control(id, *action, [self = std::weak_ptr<FleetView*>(m_self)](const Fleet::Result& result) {
        if (!result.ok)
            post_to_ui(self, [error = result.error](FleetView& panel) { panel.send_error(error); });
    });
    if (posted)
        service->poll_soon(id);
    else
        send_error("That printer isn't connected any more.");
}

void FleetView::switch_light(const std::string& id, bool on)
{
    if (wxGetApp().fleet_jobs()->is_sending(id)) {
        send_error("A file is being sent to this printer. Switch the light once that is done.");
        return;
    }
    // The worker looks at the printer again after every task, so the page hears how it went.
    const bool posted = wxGetApp().fleet_service()->post(id, [self = std::weak_ptr<FleetView*>(m_self), on](Fleet::PrinterLink& link) {
        const Fleet::Result result = link.set_light(on);
        if (!result.ok)
            post_to_ui(self, [error = result.error](FleetView& panel) { panel.send_error(error); });
    });
    if (!posted)
        send_error("That printer isn't connected any more.");
}

void FleetView::confirm_plate_clear(const std::string& id)
{
    if (wxGetApp().fleet_jobs()->is_sending(id)) {
        send_error("A file is being sent to this printer. Confirm the plate once that is done.");
        return;
    }
    // One worker per printer, so a job sent right after this only gets its turn once the plate is confirmed.
    const bool posted = wxGetApp().fleet_service()->post(id, [self = std::weak_ptr<FleetView*>(m_self)](Fleet::PrinterLink& link) {
        const Fleet::Result result = link.confirm_plate_clear();
        if (!result.ok)
            post_to_ui(self, [error = result.error](FleetView& panel) { panel.send_error(error); });
    });
    if (!posted)
        send_error("That printer isn't connected any more.");
}

void FleetView::adjust_printer(const std::string& id, const json& message)
{
    const std::string                       key   = text_field(message, "key");
    const int                               index = int_field(message, "index", 0);
    const std::optional<Fleet::SettingKind> kind  = Fleet::setting_kind_from_key(key);
    const auto                              value = message.find("value");
    if (!kind || value == message.end() || !value->is_number()) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: the page sent a setting that makes no sense: " << key;
        return;
    }
    // The page shows this next to the control it belongs to, not as a notice.
    const auto answer = [id, key, index](const std::string& error) {
        return json{{"type", "adjusted"}, {"id", id}, {"key", key}, {"index", index}, {"error", error}};
    };
    if (wxGetApp().fleet_jobs()->is_sending(id)) {
        // It would wait behind the upload and then hit whatever is printing by that time.
        post(answer("A file is being sent to this printer. Try again once that is done."));
        return;
    }
    const double wanted = value->get<double>();
    const bool   posted = wxGetApp().fleet_service()->adjust(id, *kind, index, wanted, [self = std::weak_ptr<FleetView*>(m_self), answer](const Fleet::Result& result) {
        post_to_ui(self, [reply = answer(result.ok ? std::string() : result.error)](FleetView& panel) { panel.post(reply); });
    });
    if (!posted)
        post(answer("That printer isn't connected any more."));
}

void FleetView::set_spool(const std::string& id, const json& message)
{
    const Fleet::SpoolEdit edit{int_field(message, "unit", 0), int_field(message, "index", 0), text_field(message, "spool"),
                                text_field(message, "color")};
    const auto             answer = [id, unit = edit.unit, index = edit.index](const std::string& error) {
        return json{{"type", "spool"}, {"id", id}, {"unit", unit}, {"index", index}, {"error", error}};
    };
    if (wxGetApp().fleet_jobs()->is_sending(id)) {
        // The job being sent was paired with the slots as they are.
        post(answer("A file is being sent to this printer. Try again once that is done."));
        return;
    }
    const bool posted = wxGetApp().fleet_service()->set_spool(id, edit, [self = std::weak_ptr<FleetView*>(m_self), answer](const Fleet::Result& result) {
        post_to_ui(self, [reply = answer(result.ok ? std::string() : result.error)](FleetView& panel) { panel.post(reply); });
    });
    if (!posted)
        post(answer("That printer isn't connected any more."));
}

bool FleetView::queue_camera_errand(std::function<void()> errand)
{
    if (m_camera_queue == nullptr)
        m_camera_queue = std::make_unique<BackgroundQueue>();
    return m_camera_queue->add(std::move(errand));
}

void FleetView::open_camera(const std::string& id)
{
    close_camera(id);
    const std::shared_ptr<Fleet::PrinterLink> link   = wxGetApp().fleet_service()->link(id);
    const Fleet::CameraInfo                   camera = link != nullptr ? link->camera() : Fleet::CameraInfo{};
    if (camera.kind != Fleet::CameraKind::None)
        m_cameras[id].link = link;
    post(json{{"type", "camera.ready"}, {"id", id}, {"kind", Fleet::to_key(camera.kind)}, {"url", camera.url},
              {"share", wxGetApp().print_guard() != nullptr}});
    if (camera.kind != Fleet::CameraKind::Frames)
        return;

    const auto frames     = std::make_shared<FrameMailbox>();
    m_cameras[id].frames  = frames;
    auto       on_picture = [self = std::weak_ptr<FleetView*>(m_self), id, frames](const std::string& jpeg) {
        {
            std::lock_guard<std::mutex> lock(frames->mutex);
            const auto                  now = std::chrono::steady_clock::now();
            if (frames->closed || jpeg.empty() || jpeg.size() > MAX_FRAME_BYTES || now - frames->last < MIN_FRAME_GAP)
                return;
            frames->last = now;
            frames->jpeg = jpeg;
            if (frames->on_its_way)
                return;
            frames->on_its_way = true;
        }
        post_to_ui(self, [id, frames](FleetView& panel) {
            std::string picture;
            {
                std::lock_guard<std::mutex> lock(frames->mutex);
                frames->on_its_way = false;
                picture.swap(frames->jpeg);
                if (frames->closed)
                    return;
            }
            panel.post(json{{"type", "camera.frame"}, {"id", id}, {"jpeg", wxBase64Encode(picture.data(), picture.size()).ToStdString()}});
        });
    };
    // If this doesn't fit in the queue the page gives up on the picture after a while and says so.
    queue_camera_errand([link, frames, on_picture = std::move(on_picture)]() {
        {
            std::lock_guard<std::mutex> lock(frames->mutex);
            if (frames->closed)
                return;
        }
        link->start_frames(on_picture);
    });
}

void FleetView::answer_camera(const std::string& id, const std::string& offer)
{
    const auto open = m_cameras.find(id);
    if (open == m_cameras.end())
        return;
    const auto refuse = [this, &id](const std::string& why) {
        post(json{{"type", "camera.answer"}, {"id", id}, {"sdp", ""}, {"error", why}});
    };
    if (offer.empty() || offer.size() > MAX_OFFER_BYTES) {
        refuse("The live view couldn't be started.");
        return;
    }
    // Weak, so nothing keeps the link of a printer alive that was removed in the meantime. `closed`
    // gets every waiting offer out of the way at once when the panel goes, it waits for this queue.
    const bool queued = queue_camera_errand([self = std::weak_ptr<FleetView*>(m_self), id, offer, closed = open->second.closed,
                                             weak_link = std::weak_ptr<Fleet::PrinterLink>(open->second.link)]() {
        const std::shared_ptr<Fleet::PrinterLink> link = weak_link.lock();
        if (link == nullptr || closed->load())
            return;
        std::string         answer;
        const Fleet::Result result = link->camera_answer(offer, answer, *closed);
        post_to_ui(self, [id, result, answer, closed](FleetView& panel) {
            // The camera may have been opened again since, with an offer of its own.
            if (!closed->load())
                panel.post(json{{"type", "camera.answer"}, {"id", id}, {"sdp", answer}, {"error", result.error}});
        });
    });
    if (!queued)
        refuse("Too many cameras are waiting. Try again in a moment.");
}

void FleetView::lend_still(const std::string& id, const std::string& base64)
{
    PrintGuard* guard = wxGetApp().print_guard();
    if (guard == nullptr || !is_camera_open(id) || wxBase64DecodedSize(base64.size()) > MAX_FRAME_BYTES)
        return;
    const wxMemoryBuffer jpeg = wxBase64Decode(base64.data(), base64.size());
    if (!jpeg.IsEmpty())
        guard->lend(id, std::string(static_cast<const char*>(jpeg.GetData()), jpeg.GetDataLen()));
}

void FleetView::close_camera(const std::string& id)
{
    const auto it = m_cameras.find(id);
    if (it == m_cameras.end())
        return;
    const OpenCamera camera = it->second;
    m_cameras.erase(it);
    camera.closed->store(true);
    if (camera.frames == nullptr)
        return; // the page talks to the other kinds itself, so it also hangs up itself
    {
        std::lock_guard<std::mutex> lock(camera.frames->mutex);
        camera.frames->closed = true;
        std::string().swap(camera.frames->jpeg);
    }
    if (!queue_camera_errand([link = camera.link]() { link->stop_frames(); }))
        camera.link->stop_frames(); // better a short hitch than a camera that keeps streaming
}

void FleetView::close_all_cameras()
{
    while (!m_cameras.empty())
        close_camera(std::string(m_cameras.begin()->first)); // a copy, the entry goes away
}

}} // namespace Slic3r::GUI
