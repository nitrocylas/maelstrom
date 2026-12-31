#ifndef slic3r_GUI_ModelsPanel_hpp_
#define slic3r_GUI_ModelsPanel_hpp_

#include "Lazy.hpp"
#include "ModelFavourites.hpp"

#include <boost/filesystem/path.hpp>

#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/panel.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/weakref.h>
#include <wx/webview.h>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

class Button;
class wxStaticText;

#ifdef _WIN32
struct ICoreWebView2DownloadStartingEventArgs;
#endif

namespace Slic3r { namespace GUI {

// The Models tab: MakerWorld, Creality Cloud, Printables and Thingiverse in one web view, and one list of
// favourites from all of them.
//
// The sites get a plain browser. Their view has no window.wx or window.orca, so a page has no way to call
// the app. The app only ever asks a page a question, when the user clicks Save or Import. Signing in happens
// on the site's own page and the cookies stay in the browser profile, nothing here looks at either.
//
// Web views are by far the most expensive thing on this tab, so they are destroyed when they have been out
// of sight for a while and come back at the same address.
class ModelsPanel : public wxPanel, public LazyInstance<ModelsPanel>
{
public:
    explicit ModelsPanel(wxWindow* parent);
    ~ModelsPanel() override;

    bool Show(bool show = true) override;
    void msw_rescale();
    void on_sys_color_changed();
    // A favourite's own page. Nothing happens when the link isn't on one of the sites.
    void open_model(const std::string& link);

private:
    struct Download;

    void build_bar();
    void apply_colors();
    void on_iconize(wxIconizeEvent& event);

    // An empty place is the favourites, otherwise it is a site id.
    void select_place(const std::string& place, const std::string& url = {});
    void show_place();
    void update_bar();
    void release_hidden_views();

    void ensure_favourites_view();
    void on_favourites_message(wxWebViewEvent& event);
    void push_favourites();
    bool save_favourites();

    void ensure_site_view();
    void release_site_view();
    void load_in_site_view(const std::string& url);
    std::string site_view_url() const;
    void on_site_navigating(wxWebViewEvent& event);
    void on_site_page_changed(wxWebViewEvent& event);
    void on_site_new_window(wxWebViewEvent& event);
    void on_sign_in_window(wxWebViewEvent& event);
    void close_sign_in_window();
    void go_back();
    void go_forward();
    void refresh();

    // Runs site-reader.js in the page. `done` gets the JSON it returned, or nothing. Untrusted either way.
    void read_site_page(const std::string& mode, std::function<void(const std::string&)> done);
    void save_this_model();
    void import_this_page();

    void open_slicer_link(const std::string& link);
    void watch_native_events(wxWebView* view);
#ifdef _WIN32
    void start_download(ICoreWebView2DownloadStartingEventArgs* args);
#endif
    void on_download_progress(int id);
    void on_download_state(int id);
    void cancel_downloads();
    void open_finished_models();

    void show_notice(const wxString& text);
    void show_download_notice(); // hides the line when nothing is downloading

    wxPanel*      m_bar{ nullptr };
    wxPanel*      m_site_tools{ nullptr };
    wxPanel*      m_notice{ nullptr };
    wxStaticText* m_address{ nullptr };
    wxStaticText* m_notice_text{ nullptr };
    Button*       m_back{ nullptr };
    Button*       m_forward{ nullptr };
    Button*       m_refresh{ nullptr };
    Button*       m_import{ nullptr };
    Button*       m_save{ nullptr };
    Button*       m_cancel_download{ nullptr };
    std::map<std::string, Button*> m_place_buttons;

    wxWebView*          m_favourites_view{ nullptr };
    wxWebView*          m_site_view{ nullptr };
    wxWeakRef<wxDialog> m_sign_in_window;

    std::string m_place;
    std::string m_site_in_view;                     // which site the site view was last sent to
    bool        m_switching_site{ false };          // the view may still report the site before
    std::map<std::string, std::string> m_addresses; // where the user left each site
    bool        m_visible{ false };
    bool        m_minimised{ false };
    bool        m_reading_page{ false };

    ModelFavourites m_favourites;
    std::string     m_favourites_error;

    std::vector<std::unique_ptr<Download>> m_downloads;
    int                                    m_next_download_id{ 0 };
    SlicerLink                             m_expected_file; // what an "open in slicer" link said the file is called
    std::deque<boost::filesystem::path>    m_finished_models;
    bool                                   m_opening_models{ false };

    wxTimer m_release_timer;
    wxTimer m_notice_timer;
    // Browser callbacks can outlive the panel, a language switch rebuilds the whole window.
    std::shared_ptr<bool> m_alive{ std::make_shared<bool>(true) };
#ifndef _WIN32
    std::function<void(const std::string&)> m_read_done;
#endif
};

}} // namespace Slic3r::GUI

#endif
