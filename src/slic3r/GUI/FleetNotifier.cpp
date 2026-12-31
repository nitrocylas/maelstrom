#include "FleetNotifier.hpp"

#include "DevicePanel.hpp"
#include "FleetPanel.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "libslic3r/AppConfig.hpp"
#include "slic3r/Fleet/FleetService.hpp"

#include <mutex>

#include <boost/log/trivial.hpp>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <wx/notifmsg.h>
#endif

namespace Slic3r { namespace GUI {

namespace {

constexpr const char* ENABLED_KEY = "fleet_notifications";

// Lives on the printers' threads, so their every status doesn't have to go through the UI thread.
struct AlertWatch
{
    std::mutex        mutex;
    FleetAlertTracker tracker;
    Fleet::PrintWatch prints;
};

#ifdef _WIN32

constexpr UINT TRAY_ICON_ID = 1;

// Who gets the tray icon's messages. Windows sends them to the main window, wx only takes a plain function there.
std::weak_ptr<FleetNotifier*> s_tray_owner;

UINT tray_message()
{
    static const UINT s_message = ::RegisterWindowMessageW(L"MaelstromFleetNotice");
    return s_message;
}

NOTIFYICONDATAW tray_icon(HWND window)
{
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd   = window;
    data.uID    = TRAY_ICON_ID;
    return data;
}

#endif

} // namespace

FleetNotifier::FleetNotifier(Fleet::FleetService& service, AppConfig& app_config)
    : m_service(service), m_app_config(app_config), m_self(std::make_shared<FleetNotifier*>(this))
{
#ifdef _WIN32
    s_tray_owner = m_self;
    static const bool s_registered =
        wxWindow::MSWRegisterMessageHandler(int(tray_message()), [](wxWindow*, WXUINT, WXWPARAM, WXLPARAM event) {
            if (const std::shared_ptr<FleetNotifier*> owner = s_tray_owner.lock())
                (*owner)->on_tray_message(long(event));
            return true;
        });
    if (!s_registered)
        BOOST_LOG_TRIVIAL(warning) << "Fleet: clicks on a notification won't open the Fleet tab";
#endif

    auto watch = std::make_shared<AlertWatch>();
    m_service.set_status_listener(
        [self = std::weak_ptr<FleetNotifier*>(m_self), watch](const std::string& id, const Fleet::PrinterStatus& status) {
            FleetAlert alert = FleetAlert::None;
            {
                std::lock_guard<std::mutex> lock(watch->mutex);
                alert                             = watch->tracker.next(id, status);
                const Fleet::PrintTrouble trouble = watch->prints.next(id, status, Fleet::PrintWatch::Clock::now());
                if (alert == FleetAlert::None)
                    alert = alert_for(trouble);
            }
            if (alert == FleetAlert::None)
                return;
            wxGetApp().CallAfter([self, id, alert, status]() {
                if (const std::shared_ptr<FleetNotifier*> notifier = self.lock())
                    (*notifier)->tell(id, alert, status);
            });
        },
        Fleet::FleetService::Listener::Notifier);
}

FleetNotifier::~FleetNotifier()
{
    m_self.reset();
    m_service.set_status_listener(nullptr, Fleet::FleetService::Listener::Notifier);
    hide(); // Windows would leave the icon in the tray until the mouse passes over it
}

bool FleetNotifier::is_enabled() const { return m_app_config.get(ENABLED_KEY).empty() || m_app_config.get_bool(ENABLED_KEY); }

void FleetNotifier::set_enabled(bool enabled)
{
    m_app_config.set_bool(ENABLED_KEY, enabled);
    m_app_config.save();
    if (!enabled)
        hide();
}

void FleetNotifier::tell(const std::string& printer, FleetAlert alert, const Fleet::PrinterStatus& status)
{
    std::string name;
    for (const Fleet::PrinterRecord& record : m_service.printers())
        if (record.id == printer)
            name = record.name;
    if (name.empty())
        return; // removed in the meantime
    const FleetAlertText text       = describe_alert(alert, name, status);
    const bool           is_warning = alert != FleetAlert::Finished;
    if (m_phone)
        m_phone(printer, text.title, text.body, is_warning);

    MainFrame* window = wxGetApp().mainframe;
    if (!is_enabled() || window == nullptr)
        return;
    // He is looking at it. It may even be the pause he just pressed.
    const FleetPanel*  fleet  = FleetPanel::if_built();
    const DevicePanel* device = DevicePanel::if_built();
    if (!is_told_anyway(alert) && window->IsActive() && ((fleet != nullptr && fleet->is_on_screen()) || (device != nullptr && device->is_showing(printer))))
        return;

    BOOST_LOG_TRIVIAL(info) << "Fleet: notice: " << text.title << ". " << text.body;
    m_trouble_at = is_warning ? printer : std::string();
    show(from_u8(text.title), from_u8(text.body), is_warning);
}

void FleetNotifier::tell_spaghetti(const std::string& printer, bool is_sure)
{
    tell(printer, is_sure ? FleetAlert::Spaghetti : FleetAlert::MaybeSpaghetti, m_service.status(printer));
}

// A finished print wants the next one, and that starts in Fleet.
void FleetNotifier::open_page() const
{
    MainFrame* window = wxGetApp().mainframe;
    if (m_trouble_at.empty())
        window->request_select_tab(TAB_ID_FLEET);
    else
        window->open_device(m_trouble_at);
}

#ifdef _WIN32

// Straight to Windows and not through wxNotificationMessage: that one always plays a sound, and its
// hidden tray window keeps the app running after the main window was closed.
void FleetNotifier::show(const wxString& title, const wxString& body, bool is_warning)
{
    MainFrame* window = wxGetApp().mainframe;
    const HWND handle = HWND(window->GetHWND());
    if (m_window != handle)
        hide(); // a language switch made a new main window

    const wxIcon    icon = window->GetIcon();
    NOTIFYICONDATAW data = tray_icon(handle);
    data.uFlags           = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = tray_message();
    data.hIcon            = icon.IsOk() ? HICON(icon.GetHICON()) : ::LoadIconW(nullptr, MAKEINTRESOURCEW(32512)); // IDI_APPLICATION
    ::wcsncpy_s(data.szTip, title.wc_str(), _TRUNCATE);
    if (!::Shell_NotifyIconW(m_window == nullptr ? NIM_ADD : NIM_MODIFY, &data)) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: Windows refused the notification icon";
        return;
    }
    if (m_window == nullptr) {
        // Clicks on the notification are only reported from this version on.
        data.uVersion = NOTIFYICON_VERSION;
        ::Shell_NotifyIconW(NIM_SETVERSION, &data);
        m_window = handle;
    }

    data             = tray_icon(handle);
    data.uFlags      = NIF_INFO;
    data.dwInfoFlags = (is_warning ? NIIF_WARNING : NIIF_INFO) | NIIF_NOSOUND;
    ::wcsncpy_s(data.szInfoTitle, title.wc_str(), _TRUNCATE);
    ::wcsncpy_s(data.szInfo, body.wc_str(), _TRUNCATE);
    if (!::Shell_NotifyIconW(NIM_MODIFY, &data))
        BOOST_LOG_TRIVIAL(warning) << "Fleet: Windows refused the notification";
}

void FleetNotifier::hide()
{
    if (m_window == nullptr)
        return;
    NOTIFYICONDATAW data = tray_icon(HWND(m_window));
    ::Shell_NotifyIconW(NIM_DELETE, &data);
    m_window = nullptr;
}

// The icon stays when the notification times out. Taking it away would also take the notification
// out of the Windows list, where he looks for it after being away.
void FleetNotifier::on_tray_message(long event)
{
    if (event != NIN_BALLOONUSERCLICK && event != WM_LBUTTONUP)
        return;
    hide();
    MainFrame* window = wxGetApp().mainframe;
    if (window == nullptr)
        return;
    if (window->IsIconized())
        window->Iconize(false);
    ::SetForegroundWindow(HWND(window->GetHWND()));
    open_page();
}

#else

void FleetNotifier::show(const wxString& title, const wxString& body, bool is_warning)
{
    wxNotificationMessage(title, body, wxGetApp().mainframe, is_warning ? wxICON_WARNING : wxICON_INFORMATION).Show();
}

void FleetNotifier::hide() {}

#endif

}} // namespace Slic3r::GUI
