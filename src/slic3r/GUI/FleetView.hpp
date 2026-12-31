#ifndef slic3r_FleetView_hpp_
#define slic3r_FleetView_hpp_

#include "slic3r/Fleet/FleetService.hpp"
#include "slic3r/Fleet/FleetTypes.hpp"
#include "slic3r/Fleet/PrinterLink.hpp"

#include <nlohmann/json_fwd.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include <wx/panel.h>
#include <wx/timer.h>

class wxActivateEvent;
class wxCommandEvent;
class wxIconizeEvent;
class wxWebView;
class wxWebViewEvent;

namespace Slic3r { namespace GUI {

// "none", "mjpeg", "webrtc" or "frames".
std::string camera_key(const Fleet::FleetService& service, const std::string& id);

// A tab with a web page that shows the printers and runs them: the Fleet tab has all of them, the Device tab one.
// This is the app's end of what both pages say, listed in docs/HLSD/fleet.md. A web view with live cameras is what
// makes a slicer eat gigabytes when it is left open, so it only exists while somebody can see it: cameras stop right
// away when the tab or the window is hidden, and the whole view goes a little later. The printers and jobs
// themselves live in the app.
class FleetView : public wxPanel
{
public:
    ~FleetView() override;

    bool Show(bool show = true) override;
    // Before the app lets go of the printers. A tab that overrides it calls it from its own destructor too.
    virtual void shutdown();
    bool is_on_screen() const { return m_shown && !m_iconized; }

protected:
    // `page` is below resources/. Each tab listens in its own place, so one closing doesn't silence the other.
    FleetView(wxWindow* parent, const char* page, Fleet::FleetService::Listener listener);

    // The page has asked for its state.
    virtual void on_page_ready() = 0;
    virtual void on_page_closed() {}
    // He is back on the tab and the page is still there.
    virtual void on_page_back() {}
    // False for a message this tab doesn't know either.
    virtual bool handle(const std::string& type, const nlohmann::json& message) = 0;
    // For what a page shows besides the status itself.
    virtual void add_to_status(nlohmann::json& /*message*/, const std::string& /*id*/) {}
    virtual void on_status_sent(const std::string& /*id*/) {}

    // For a tab that puts something else in the place of its page for a while.
    void show_page(bool show);
    void post(const nlohmann::json& message); // dropped when there is no page
    bool is_page_ready() const { return m_page_ready; }
    void send_status(const std::string& id);
    void send_error(const std::string& message);

    void open_camera(const std::string& id);
    void close_camera(const std::string& id);
    void lend_still(const std::string& id, const std::string& base64);
    bool is_camera_open(const std::string& id) const { return m_cameras.count(id) > 0; }

    // From any thread. Dropped if the panel is gone by the time the UI thread gets to it.
    static void post_to_ui(const std::weak_ptr<FleetView*>& self, std::function<void(FleetView&)> fn);
    std::weak_ptr<FleetView*> weak_self() const { return m_self; }

private:
    class BackgroundQueue;
    struct FrameMailbox;
    struct StatusMailbox;

    struct OpenCamera
    {
        std::shared_ptr<Fleet::PrinterLink> link;
        std::shared_ptr<FrameMailbox>       frames; // only for CameraKind::Frames
        // Ends a live view that is still being set up.
        std::shared_ptr<std::atomic<bool>>  closed = std::make_shared<std::atomic<bool>>(false);
    };

    void update_visibility();
    void open_page();
    void close_page();

    void on_web_message(wxWebViewEvent& event);
    void on_navigating(wxWebViewEvent& event);
    void on_new_window(wxWebViewEvent& event);
    void on_theme_changed(wxCommandEvent& event);
    void on_iconize(wxIconizeEvent& event);
    void on_activate(wxActivateEvent& event);
    void hide_notification();

    void receive(const nlohmann::json& message);
    void send_visibility();
    void control_printer(const std::string& id, const std::string& action);
    void handle_watch(const std::string& type, const std::string& id, const nlohmann::json& message);
    void switch_light(const std::string& id, bool on);
    void confirm_plate_clear(const std::string& id);
    void adjust_printer(const std::string& id, const nlohmann::json& message);
    void set_spool(const std::string& id, const nlohmann::json& message);

    void answer_camera(const std::string& id, const std::string& offer);
    void close_all_cameras();
    bool queue_camera_errand(std::function<void()> errand);

    const std::string                   m_page;
    const Fleet::FleetService::Listener m_listener;
    wxWebView*                          m_browser    = nullptr;
    bool                                m_opening    = false;
    bool                                m_page_ready = false; // the page has asked for its state
    bool                                m_shown      = false;
    bool                                m_iconized   = false;
    bool                                m_covered    = false; // see show_page()
    bool                                m_shut_down  = false;
    wxTimer                             m_close_timer;
    std::map<std::string, OpenCamera>   m_cameras; // by printer id
    std::unique_ptr<BackgroundQueue>    m_camera_queue;
    std::shared_ptr<FleetView*>         m_self;
};

}} // namespace Slic3r::GUI

#endif // slic3r_FleetView_hpp_
