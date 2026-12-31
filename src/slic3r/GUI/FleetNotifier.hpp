#ifndef slic3r_FleetNotifier_hpp_
#define slic3r_FleetNotifier_hpp_

#include "FleetAlerts.hpp"

#include <functional>
#include <memory>
#include <string>

class wxString;

namespace Slic3r {

class AppConfig;
namespace Fleet { class FleetService; }

namespace GUI {

// Tells him with a Windows notification when a printer finished, failed or paused, whichever tab
// or program he is in. Owned by the app next to the service it listens to. UI thread only.
class FleetNotifier
{
public:
    FleetNotifier(Fleet::FleetService& service, AppConfig& app_config);
    ~FleetNotifier();

    FleetNotifier(const FleetNotifier&)            = delete;
    FleetNotifier& operator=(const FleetNotifier&) = delete;

    bool is_enabled() const;
    void set_enabled(bool enabled); // saved, on unless he switched it off
    void hide();                    // he has seen it

    // His phone gets all of them, also when he switched them off here or has the page open: he may be out.
    using PhoneFn = std::function<void(const std::string& printer, const std::string& title, const std::string& body, bool is_warning)>;
    void set_phone(PhoneFn phone) { m_phone = std::move(phone); }

    // What the camera showed, see PrintGuard.
    void tell_spaghetti(const std::string& printer, bool is_sure);

private:
    void tell(const std::string& printer, FleetAlert alert, const Fleet::PrinterStatus& status);
    void show(const wxString& title, const wxString& body, bool is_warning);
    void open_page() const;

#ifdef _WIN32
    void on_tray_message(long event);
    void* m_window = nullptr; // the HWND our tray icon belongs to, null while there is none
#endif

    PhoneFn                         m_phone;
    std::string                     m_trouble_at; // the printer the last notification warned about, empty for good news
    Fleet::FleetService&            m_service;
    AppConfig&                      m_app_config;
    std::shared_ptr<FleetNotifier*> m_self;
};

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_FleetNotifier_hpp_
