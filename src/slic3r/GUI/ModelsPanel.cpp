#include "ModelsPanel.hpp"
#include "Theme.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "Plater.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StateColor.hpp"
#include "Widgets/WebHosting.hpp"
#include "Widgets/WebView.hpp"
#include "Widgets/WebViewHostDialog.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>

#include <nlohmann/json.hpp>

#include <wx/arrstr.h>
#include <wx/colour.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/utils.h>

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <exception>
#include <utility>

#ifdef _WIN32
#include <WebView2.h>
#include <combaseapi.h>
#include <wrl/client.h>
#include <wrl/event.h>
#endif

namespace fs = boost::filesystem;
using nlohmann::json;

namespace Slic3r { namespace GUI {

namespace {

constexpr int RELEASE_HIDDEN_MS    = 20 * 1000;
constexpr int RELEASE_MINIMISED_MS = 5 * 60 * 1000; // people minimise the app to fetch a sign-in code
constexpr int NOTICE_MS            = 8 * 1000;

constexpr std::size_t MAX_DOWNLOADS    = 3;
constexpr std::size_t MAX_PAGE_ANSWER  = 1024 * 1024;
constexpr std::size_t MAX_PAGE_MESSAGE = 64 * 1024;
constexpr const char* DOWNLOAD_FOLDER  = "maelstrom-models";
constexpr const char* FAVOURITES_PAGE  = "web/models/index.html";
constexpr const char* SITE_READER      = "web/models/site-reader.js";
constexpr const char* BLANK_PAGE       = "about:blank";

constexpr int SIGN_IN_WIDTH  = 520;
constexpr int SIGN_IN_HEIGHT = 720;

// The same colours as resources/web/models/models.css, so the bar and the page below it are one surface.
struct Colors
{
    wxColour page, raised, text, quiet;
};

Colors current_colors()
{
    if (wxGetApp().dark_mode())
        return { Theme::dark_colour(0x16242B), Theme::dark_colour(0x1B2C34), Theme::dark_colour(0xE8F1F0), Theme::dark_colour(0x9DB3BA) };
    return { wxColour("#F3F6F7"), wxColour("#FEFEFE"), wxColour("#16242B"), wxColour("#53676F") };
}

fs::path downloads_root() { return fs::path(temporary_dir()) / DOWNLOAD_FOLDER; }

#ifdef _WIN32
// WebView2 hands out strings the caller has to free.
template<class Getter> std::string read_text(Getter getter)
{
    LPWSTR raw = nullptr;
    if (FAILED(getter(&raw)) || raw == nullptr)
        return {};
    const std::string text = into_u8(wxString(raw));
    ::CoTaskMemFree(raw);
    return text;
}

ICoreWebView2* native_view(wxWebView* view)
{
    return view == nullptr ? nullptr : static_cast<ICoreWebView2*>(view->GetNativeBackend());
}
#endif

} // namespace

#ifdef _WIN32
struct ModelsPanel::Download
{
    int         id{ 0 };
    std::string file_name;
    fs::path    path;
    int         percent{ -1 };
    bool        cancelled{ false };
    bool        too_big{ false };
    Microsoft::WRL::ComPtr<ICoreWebView2DownloadOperation> operation;
    EventRegistrationToken state_token{};
    EventRegistrationToken bytes_token{};

    void stop_listening()
    {
        operation->remove_StateChanged(state_token);
        operation->remove_BytesReceivedChanged(bytes_token);
    }
};
#else
// Only the Edge backend lets us take over a download. Elsewhere the browser keeps it.
struct ModelsPanel::Download
{};
#endif

ModelsPanel::ModelsPanel(wxWindow* parent)
    : wxPanel(parent, wxID_ANY)
    , m_favourites((fs::path(data_dir()) / FAVOURITES_FILE).string())
    , m_release_timer(this)
    , m_notice_timer(this)
{
    if (!m_favourites.load(m_favourites_error))
        BOOST_LOG_TRIVIAL(error) << "Models: " << m_favourites_error;
    try {
        remove_old_downloads(downloads_root(), std::time(nullptr));
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Models: could not clear old downloads: " << e.what();
    }

    build_bar();
    apply_colors();
    update_bar();

    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { release_hidden_views(); }, m_release_timer.GetId());
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { show_download_notice(); }, m_notice_timer.GetId());

    // A member and not a lambda: wx drops the binding itself when this panel goes before the window does.
    if (wxWindow* frame = wxGetTopLevelParent(this))
        frame->Bind(wxEVT_ICONIZE, &ModelsPanel::on_iconize, this);
}

ModelsPanel::~ModelsPanel()
{
    m_alive.reset();
    close_sign_in_window();
#ifdef _WIN32
    for (const auto& download : m_downloads) {
        download->stop_listening();
        download->operation->Cancel();
    }
#endif
}

void ModelsPanel::build_bar()
{
    auto* column = new wxBoxSizer(wxVERTICAL);

    m_bar     = new wxPanel(this);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    const auto add_place = [this, row](const std::string& place, const wxString& label) {
        auto* button = new Button(m_bar, label);
        button->SetPaddingSize(FromDIP(wxSize(12, 6)));
        button->SetCornerRadius(FromDIP(6));
        button->SetBorderWidth(0);
        button->Bind(wxEVT_BUTTON, [this, place](wxCommandEvent&) { select_place(place); });
        m_place_buttons[place] = button;
        row->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
    };
    row->AddSpacer(FromDIP(12));
    add_place(std::string(), _L("Favourites"));
    for (const ModelSite& site : model_sites())
        add_place(site.id, from_u8(site.name));

    m_site_tools = new wxPanel(m_bar);
    auto* tools  = new wxBoxSizer(wxHORIZONTAL);
    const auto add_icon = [this, tools](const wxString& icon, const wxString& tip, void (ModelsPanel::*action)()) {
        auto* button = new Button(m_site_tools, wxEmptyString, icon, 0, 16);
        button->SetStyle(ButtonStyle::Regular, ButtonType::Icon);
        button->SetToolTip(tip);
        button->Bind(wxEVT_BUTTON, [this, action](wxCommandEvent&) { (this->*action)(); });
        tools->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(4));
        return button;
    };
    m_back    = add_icon("mall_control_back", _L("Back"), &ModelsPanel::go_back);
    m_forward = add_icon("mall_control_forward", _L("Forward"), &ModelsPanel::go_forward);
    m_refresh = add_icon("mall_control_refresh", _L("Refresh"), &ModelsPanel::refresh);

    // Shows whose page this is, which matters when it asks for a password.
    m_address = new wxStaticText(m_site_tools, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize,
                                 wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
    m_address->SetFont(::Label::Body_12);
    m_address->SetMinSize(wxSize(FromDIP(40), -1));
    tools->Add(m_address, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(10));

    m_import = new Button(m_site_tools, _L("Import from this site"));
    m_import->SetStyle(ButtonStyle::Regular, ButtonType::Window);
    m_import->SetToolTip(_L("Open your own likes or a collection on this site first. This adds every model on that page to your favourites."));
    m_import->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { import_this_page(); });
    tools->Add(m_import, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));

    m_save = new Button(m_site_tools, _L("Save to Maelstrom"));
    m_save->SetStyle(ButtonStyle::Confirm, ButtonType::Window);
    m_save->SetToolTip(_L("Add the model on this page to your favourites"));
    m_save->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { save_this_model(); });
    tools->Add(m_save, 0, wxALIGN_CENTER_VERTICAL);
    m_site_tools->SetSizer(tools);

    row->Add(m_site_tools, 1, wxALIGN_CENTER_VERTICAL);
    row->AddSpacer(FromDIP(12));
    auto* bar_column = new wxBoxSizer(wxVERTICAL);
    bar_column->Add(row, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(7));
    m_bar->SetSizer(bar_column);
    column->Add(m_bar, 0, wxEXPAND);

    m_notice      = new wxPanel(this);
    auto* notice  = new wxBoxSizer(wxHORIZONTAL);
    m_notice_text = new wxStaticText(m_notice, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize,
                                     wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
    m_notice_text->SetFont(::Label::Body_13);
    notice->Add(m_notice_text, 1, wxALIGN_CENTER_VERTICAL | wxALL, FromDIP(9));
    m_cancel_download = new Button(m_notice, _L("Cancel"));
    m_cancel_download->SetStyle(ButtonStyle::Regular, ButtonType::Window);
    m_cancel_download->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { cancel_downloads(); });
    notice->Add(m_cancel_download, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
    m_notice->SetSizer(notice);
    m_notice->Hide();
    column->Add(m_notice, 0, wxEXPAND);

    SetSizer(column);
}

void ModelsPanel::apply_colors()
{
    const Colors colors = current_colors();
    SetBackgroundColour(colors.page);
    m_bar->SetBackgroundColour(colors.page);
    m_site_tools->SetBackgroundColour(colors.page);
    m_address->SetBackgroundColour(colors.page);
    m_address->SetForegroundColour(colors.quiet);
    m_notice->SetBackgroundColour(colors.raised);
    m_notice_text->SetBackgroundColour(colors.raised);
    m_notice_text->SetForegroundColour(colors.text);

    for (const auto& [place, button] : m_place_buttons) {
        button->SetBackgroundColour(colors.page);
        button->SetBackgroundColor(StateColor(std::make_pair(colors.raised, (int) StateColor::Checked),
                                              std::make_pair(colors.raised, (int) StateColor::Hovered),
                                              std::make_pair(colors.page, (int) StateColor::Normal)));
        button->SetTextColor(StateColor(std::make_pair(colors.text, (int) StateColor::Checked),
                                        std::make_pair(colors.text, (int) StateColor::Hovered),
                                        std::make_pair(colors.quiet, (int) StateColor::Normal)));
    }
    // Rounded buttons paint their corners in the colour of what is behind them.
    for (Button* button : { m_back, m_forward, m_refresh, m_import, m_save })
        button->SetBackgroundColour(colors.page);
    m_cancel_download->SetBackgroundColour(colors.raised);
    if (m_site_view != nullptr)
        m_site_view->SetBackgroundColour(colors.page);
    Refresh();
}

void ModelsPanel::msw_rescale()
{
    for (const auto& [place, button] : m_place_buttons) {
        button->SetPaddingSize(FromDIP(wxSize(12, 6)));
        button->Rescale();
    }
    for (Button* button : { m_back, m_forward, m_refresh, m_import, m_save, m_cancel_download })
        button->Rescale();
    Layout();
}

void ModelsPanel::on_sys_color_changed()
{
    apply_colors();
    for (Button* button : { m_back, m_forward, m_refresh, m_import, m_save, m_cancel_download })
        button->Rescale(); // also picks its colours again
}

bool ModelsPanel::Show(bool show)
{
    const bool changed = wxPanel::Show(show);
    m_visible          = show;
    if (show) {
        // The app's dark mode pass ran over the widgets after they were built.
        apply_colors();
        show_place();
    } else {
        m_release_timer.StartOnce(RELEASE_HIDDEN_MS);
    }
    return changed;
}

void ModelsPanel::on_iconize(wxIconizeEvent& event)
{
    event.Skip();
    m_minimised = event.IsIconized();
    if (m_minimised)
        m_release_timer.StartOnce(m_visible ? RELEASE_MINIMISED_MS : RELEASE_HIDDEN_MS);
    else if (m_visible)
        show_place();
}

void ModelsPanel::open_model(const std::string& link)
{
    if (const ModelSite* site = model_site_for_url(link))
        select_place(site->id, link);
}

void ModelsPanel::select_place(const std::string& place, const std::string& url)
{
    const ModelSite* site = find_model_site(place);
    if (!place.empty() && site == nullptr)
        return;

    // A second click on the site that is already open goes back to its start page.
    const bool home = site != nullptr && url.empty() && place == m_place;
    m_place         = place;
    if (site != nullptr) {
        std::string& address = m_addresses[place];
        if (!url.empty())
            address = url;
        else if (home || address.empty())
            address = site->home;
        if (m_site_view != nullptr && (home || !url.empty() || m_site_in_view != place)) {
            m_switching_site = m_site_in_view != place;
            load_in_site_view(address);
        }
        m_site_in_view = place;
    }
    show_place();
}

void ModelsPanel::show_place()
{
    const bool favourites = m_place.empty();
    if (favourites)
        ensure_favourites_view();
    else
        ensure_site_view();
    if (m_favourites_view != nullptr)
        m_favourites_view->Show(favourites);
    if (m_site_view != nullptr)
        m_site_view->Show(!favourites);
    update_bar();
    // Whichever view is not on screen now goes away after the same wait as a hidden tab.
    m_release_timer.StartOnce(RELEASE_HIDDEN_MS);
}

void ModelsPanel::update_bar()
{
    for (const auto& [place, button] : m_place_buttons)
        button->SetValue(place == m_place);
    m_site_tools->Show(!m_place.empty());

    wxString address;
    if (const auto url = parse_https_url(site_view_url())) // without the query, it can hold a sign-in token
        address = from_u8(url->host + url->path.substr(0, url->path.find_first_of("?#")));
    m_address->SetLabelText(address);
    m_save->Enable(!m_reading_page);
    m_import->Enable(!m_reading_page);
    m_bar->Layout();
    Layout();
}

void ModelsPanel::release_hidden_views()
{
    const bool on_screen = m_visible && !m_minimised;
    if (m_favourites_view != nullptr && !(on_screen && m_place.empty())) {
        m_favourites_view->Destroy();
        m_favourites_view = nullptr;
    }
    if (m_site_view == nullptr || (on_screen && !m_place.empty()))
        return;
    // Closing the view would break off the download or the sign-in it is in the middle of.
    if (!m_downloads.empty() || m_sign_in_window || m_reading_page)
        m_release_timer.StartOnce(RELEASE_HIDDEN_MS);
    else
        release_site_view();
}

void ModelsPanel::ensure_favourites_view()
{
    if (m_favourites_view != nullptr)
        return;
    m_favourites_view = WebView::CreateWebView(this, wxEmptyString);
    m_favourites_view->SetBackgroundColour(current_colors().page);
    m_favourites_view->AddUserScript(wxString::FromUTF8(WebViewHostDialog::theme_user_script()));
    m_favourites_view->AddUserScript(wxString::FromUTF8(web_hosting::orca_bridge_script()));
    m_favourites_view->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &ModelsPanel::on_favourites_message, this);
    m_favourites_view->Bind(EVT_WEBVIEW_RECREATED, [this](wxCommandEvent&) {
        // Not skipped, so the page is recoloured in place instead of reloaded.
        WebView::RunScript(m_favourites_view, wxString::FromUTF8(WebViewHostDialog::theme_apply_script()));
    });
    // This view carries the bridge, so nothing but our own page may ever load in it.
    m_favourites_view->Bind(wxEVT_WEBVIEW_NAVIGATING, [](wxWebViewEvent& event) {
        const wxString url = event.GetURL().Lower();
        if (!url.StartsWith("file:") && url != BLANK_PAGE)
            event.Veto();
    });
    m_favourites_view->Bind(wxEVT_WEBVIEW_NEWWINDOW, [](wxWebViewEvent& event) { event.Veto(); });
    WebView::LoadUrl(m_favourites_view, file_url_from_path(fs::path(resources_dir()) / FAVOURITES_PAGE));
    GetSizer()->Add(m_favourites_view, 1, wxEXPAND);
}

void ModelsPanel::on_favourites_message(wxWebViewEvent& event)
{
    const std::string text = into_u8(event.GetString());
    if (text.size() > MAX_PAGE_MESSAGE)
        return;
    const json message = json::parse(text, nullptr, false);
    if (!message.is_object() || !message.contains("channel") || message["channel"] != "orca" || !message.contains("data") ||
        !message["data"].is_object())
        return;
    const json& data  = message["data"];
    const auto  field = [&data](const char* name) {
        const auto it = data.find(name);
        return it != data.end() && it->is_string() ? it->get<std::string>() : std::string();
    };

    const std::string type = field("type");
    if (type == "ready") {
        push_favourites();
    } else if (type == "site.open") {
        // Later and not now: this is the page's own event, and its view gets hidden.
        CallAfter([this, site = field("site")] { select_place(site); });
    } else if (type == "favourite.open") {
        if (const ModelFavourite* item = m_favourites.find(field("id")))
            CallAfter([this, site = item->site, link = item->link] { select_place(site, link); });
    } else if (type == "favourite.remove") {
        if (m_favourites.remove(field("id")))
            save_favourites();
    } else if (type == "favourite.undo") {
        if (m_favourites.undo_remove())
            save_favourites();
    } else {
        BOOST_LOG_TRIVIAL(warning) << "Models: the favourites page sent something unknown";
    }
}

void ModelsPanel::push_favourites()
{
    if (m_favourites_view == nullptr)
        return;
    json sites = json::array();
    for (const ModelSite& site : model_sites())
        sites.push_back(json{ { "id", site.id }, { "name", site.name } });
    const std::string error   = json(m_favourites_error).dump(-1, ' ', false, json::error_handler_t::replace);
    const std::string message = "{\"type\":\"favourites\",\"items\":" + m_favourites.to_json() + ",\"sites\":" + sites.dump() +
                                ",\"error\":" + error + "}";
    // The page asks with "ready" once it is loaded. Before that there is no one to tell.
    WebView::RunScript(m_favourites_view, wxString::FromUTF8("if (window.__orcaDispatch) window.__orcaDispatch({data:" + message + "})"));
}

bool ModelsPanel::save_favourites()
{
    m_favourites_error.clear();
    const bool saved = m_favourites.save(m_favourites_error);
    if (!saved)
        BOOST_LOG_TRIVIAL(error) << "Models: " << m_favourites_error;
    push_favourites();
    return saved;
}

void ModelsPanel::ensure_site_view()
{
    if (m_site_view != nullptr)
        return;
    // Not WebView::CreateWebView(), that one gives every page it shows a window.wx into the app. Without a
    // message handler Edge switches page messages off altogether. The default profile folder is the one all
    // our views share, it keeps the cookies and saves a second browser process.
    wxWebView* view = wxWebView::New();
    if (view == nullptr || !view->Create(this, wxID_ANY, BLANK_PAGE, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)) {
        if (view != nullptr)
            view->Destroy();
        show_notice(_L("The sites can't be shown because the Microsoft Edge WebView2 runtime is missing."));
        return;
    }
    m_site_view = view;
    view->SetBackgroundColour(current_colors().page);
    view->EnableHistory(false); // wx would keep its own list of every page visited, Edge has one already
    view->Bind(wxEVT_WEBVIEW_CREATED, [this, view](wxWebViewEvent&) { watch_native_events(view); });
    view->Bind(wxEVT_WEBVIEW_NAVIGATING, &ModelsPanel::on_site_navigating, this);
    view->Bind(wxEVT_WEBVIEW_NAVIGATED, &ModelsPanel::on_site_page_changed, this);
    view->Bind(wxEVT_WEBVIEW_LOADED, &ModelsPanel::on_site_page_changed, this);
    view->Bind(wxEVT_WEBVIEW_NEWWINDOW, &ModelsPanel::on_site_new_window, this);
    view->Bind(wxEVT_WEBVIEW_NEWWINDOW_FEATURES, &ModelsPanel::on_sign_in_window, this);
#ifndef _WIN32
    view->Bind(wxEVT_WEBVIEW_SCRIPT_RESULT, [this](wxWebViewEvent& event) {
        if (auto done = std::exchange(m_read_done, nullptr))
            done(event.IsError() ? std::string() : into_u8(event.GetString()));
    });
#endif
    GetSizer()->Add(view, 1, wxEXPAND);

    std::string& address = m_addresses[m_place];
    if (address.empty())
        if (const ModelSite* site = find_model_site(m_place))
            address = site->home;
    m_site_in_view   = m_place;
    m_switching_site = false;
    load_in_site_view(address);
}

void ModelsPanel::release_site_view()
{
    close_sign_in_window();
    m_site_view->Destroy();
    m_site_view      = nullptr;
    m_reading_page   = false;
    m_switching_site = false;
}

void ModelsPanel::load_in_site_view(const std::string& url)
{
    if (m_site_view != nullptr && parse_https_url(url))
        m_site_view->LoadURL(wxString::FromUTF8(url));
}

std::string ModelsPanel::site_view_url() const
{
    return m_site_view == nullptr ? std::string() : into_u8(m_site_view->GetCurrentURL());
}

void ModelsPanel::on_site_navigating(wxWebViewEvent& event)
{
    const std::string url = into_u8(event.GetURL());
    if (is_slicer_link(url)) {
        event.Veto();
        CallAfter([this, url] { open_slicer_link(url); });
        return;
    }
    if (!event.IsTargetMainFrame())
        return;
    // Any https page is fine, signing in wanders through hosts nobody can list in advance and there is
    // nothing of ours to reach from here. Files, plain http and other programs' links are not.
    const wxString lower = event.GetURL().Lower();
    if (lower.StartsWith("http://")) {
        event.Veto();
        if (event.GetEventObject() == m_site_view)
            CallAfter([this, secure = "https://" + url.substr(7)] { load_in_site_view(secure); });
    } else if (!lower.StartsWith("https://") && lower != BLANK_PAGE) {
        event.Veto();
    }
}

void ModelsPanel::on_site_page_changed(wxWebViewEvent&)
{
    const std::string url  = site_view_url();
    const ModelSite*  site = model_site_for_url(url);
    if (site != nullptr) {
        m_addresses[site->id] = url;
        if (site->id == m_site_in_view) {
            m_switching_site = false;
        } else if (!m_switching_site) {
            // A link led from one site to another, the bar follows.
            m_site_in_view = site->id;
            if (!m_place.empty())
                m_place = site->id;
        }
    }
    update_bar();
}

void ModelsPanel::on_site_new_window(wxWebViewEvent& event)
{
    const std::string url     = into_u8(event.GetURL());
    const bool        by_user = event.GetNavigationAction() == wxWEBVIEW_NAV_ACTION_USER;
    // Left allowed, wx makes a view for it and on_sign_in_window() gives that one a window.
    if (by_user && !m_sign_in_window && (url == BLANK_PAGE || is_sign_in_url(url)))
        return;

    event.Veto();
    if (is_slicer_link(url))
        CallAfter([this, url] { open_slicer_link(url); });
    else if (is_model_site_file(url))
        CallAfter([this, url] { load_in_site_view(url); }); // one view for everything, new tabs included
    else if (by_user && parse_https_url(url))
        wxLaunchDefaultBrowser(event.GetURL());
}

void ModelsPanel::on_sign_in_window(wxWebViewEvent& event)
{
    wxWebViewWindowFeatures* features = event.GetTargetWindowFeatures();
    if (features == nullptr)
        return;
    auto* window = new wxDialog(wxGetTopLevelParent(this), wxID_ANY, _L("Sign in"), wxDefaultPosition,
                                FromDIP(wxSize(SIGN_IN_WIDTH, SIGN_IN_HEIGHT)), wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    wxWebView* view = features->GetChildWebView();
    if (!view->Create(window, wxID_ANY, BLANK_PAGE, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)) {
        if (view->GetParent() == nullptr)
            delete view;
        window->Destroy();
        show_notice(_L("The sign-in window could not be opened."));
        return;
    }
    view->Bind(wxEVT_WEBVIEW_CREATED, [this, view](wxWebViewEvent&) { watch_native_events(view); });
    view->Bind(wxEVT_WEBVIEW_NAVIGATING, &ModelsPanel::on_site_navigating, this);
    view->Bind(wxEVT_WEBVIEW_NAVIGATED, [window, view](wxWebViewEvent&) {
        // The host in the title, there is no address bar and the page is about to ask for a password.
        if (const auto url = parse_https_url(into_u8(view->GetCurrentURL())))
            window->SetTitle(_L("Sign in") + " - " + from_u8(url->host));
    });
    view->Bind(wxEVT_WEBVIEW_NEWWINDOW, [](wxWebViewEvent& inner) { inner.Veto(); });
    view->Bind(wxEVT_WEBVIEW_WINDOW_CLOSE_REQUESTED, [this](wxWebViewEvent&) { CallAfter([this] { close_sign_in_window(); }); });
    window->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent&) { close_sign_in_window(); });

    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(view, 1, wxEXPAND);
    window->SetSizer(sizer);
    window->Layout();
    window->CentreOnParent();
    wxGetApp().UpdateDlgDarkUI(window);
    m_sign_in_window = window;
    window->Show();
}

void ModelsPanel::close_sign_in_window()
{
    if (wxDialog* window = m_sign_in_window.get()) {
        m_sign_in_window = nullptr;
        window->Destroy();
    }
}

void ModelsPanel::go_back()
{
#ifdef _WIN32
    if (ICoreWebView2* view = native_view(m_site_view))
        view->GoBack();
#else
    if (m_site_view != nullptr && m_site_view->CanGoBack())
        m_site_view->GoBack();
#endif
}

void ModelsPanel::go_forward()
{
#ifdef _WIN32
    if (ICoreWebView2* view = native_view(m_site_view))
        view->GoForward();
#else
    if (m_site_view != nullptr && m_site_view->CanGoForward())
        m_site_view->GoForward();
#endif
}

void ModelsPanel::refresh()
{
    if (m_site_view != nullptr)
        m_site_view->Reload();
}

void ModelsPanel::read_site_page(const std::string& mode, std::function<void(const std::string&)> done)
{
    const ModelSite* site = model_site_for_url(site_view_url());
    if (site == nullptr || m_reading_page)
        return;
    std::string reader;
    try {
        load_string_file(fs::path(resources_dir()) / SITE_READER, reader);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Models: site-reader.js could not be read: " << e.what();
        done(std::string());
        return;
    }
    // In a function, so nothing of it stays behind in the site's page. The mode and the id are our own words.
    const wxString script = wxString::FromUTF8("(function () {\n" + reader + "\nreturn readSitePage('" + mode + "', '" + site->id + "');\n})()");

    m_reading_page = true;
    update_bar();
    const std::function<void(const std::string&)> finish = [this, done = std::move(done)](const std::string& answer) {
        m_reading_page = false;
        update_bar();
        done(answer);
    };
#ifdef _WIN32
    // Straight to Edge: wx wraps scripts in eval(), which the sites' own security rules may forbid.
    ICoreWebView2* view    = native_view(m_site_view);
    const auto     alive   = std::weak_ptr<bool>(m_alive);
    HRESULT        started = E_FAIL;
    if (view != nullptr)
        started = view->ExecuteScript(script.wc_str(), Microsoft::WRL::Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [this, alive, finish](HRESULT result, LPCWSTR text) -> HRESULT {
                if (alive.expired())
                    return S_OK;
                std::string answer;
                if (SUCCEEDED(result) && text != nullptr && ::wcsnlen(text, MAX_PAGE_ANSWER + 1) <= MAX_PAGE_ANSWER)
                    answer = into_u8(wxString(text));
                CallAfter([finish, answer] { finish(answer); });
                return S_OK;
            }).Get());
    if (FAILED(started))
        finish(std::string());
#else
    m_read_done = finish;
    m_site_view->RunScriptAsync(script);
#endif
}

void ModelsPanel::save_this_model()
{
    const std::string url  = site_view_url();
    const ModelSite*  site = model_site_for_url(url);
    if (site == nullptr) {
        show_notice(_L("Open a model on one of the sites first, then save it."));
        return;
    }
    read_site_page("page", [this, url, site_id = site->id](const std::string& answer) {
        auto item = parse_page_model(answer, site_id, url, std::time(nullptr));
        if (!item) {
            show_notice(_L("This doesn't look like a model's page. Open the model itself, then save it."));
            return;
        }
        const wxString title = from_u8(item->title);
        const auto     added = m_favourites.add(std::move(*item));
        if (added == ModelFavourites::AddResult::Full)
            show_notice(wxString::Format(_L("Your favourites are full at %d models. Remove some to make room."), (int) ModelFavourites::MAX_ITEMS));
        else if (!save_favourites())
            show_notice(from_u8(m_favourites_error));
        else if (added == ModelFavourites::AddResult::AlreadyThere)
            show_notice(wxString::Format(_L("%s is already in your favourites."), title));
        else
            show_notice(wxString::Format(_L("Saved %s to your favourites."), title));
    });
}

void ModelsPanel::import_this_page()
{
    const ModelSite* site = model_site_for_url(site_view_url());
    if (site == nullptr) {
        show_notice(_L("Open your likes or a collection on one of the sites first, then import it."));
        return;
    }
    read_site_page("cards", [this, site_id = site->id, site_name = site->name](const std::string& answer) {
        std::vector<ModelFavourite> cards;
        std::size_t                 skipped = 0;
        if (!parse_page_cards(answer, site_id, std::time(nullptr), cards, skipped) || cards.empty()) {
            show_notice(wxString::Format(_L("No models were found on this page. If you can see some, %s has probably changed its pages and the import needs an update."),
                                         from_u8(site_name)));
            return;
        }
        if (skipped > 0)
            BOOST_LOG_TRIVIAL(info) << "Models: skipped " << skipped << " cards while importing from " << site_id;

        MessageDialog question(this,
                               wxString::Format(_L("Add the %d models on this page to your favourites?\n\nOnly models the page has loaded are counted. "
                                                   "Scroll to the end of it first to get them all."), (int) cards.size()),
                               _L("Import favourites"), wxYES_NO | wxICON_QUESTION);
        if (question.ShowModal() != wxID_YES)
            return;

        int  added = 0;
        int  known = 0;
        bool full  = false;
        for (ModelFavourite& card : cards) {
            switch (m_favourites.add(std::move(card))) {
            case ModelFavourites::AddResult::Added: ++added; break;
            case ModelFavourites::AddResult::AlreadyThere: ++known; break;
            case ModelFavourites::AddResult::Full: full = true; break;
            }
        }
        if (!save_favourites())
            show_notice(from_u8(m_favourites_error));
        else if (full)
            show_notice(wxString::Format(_L("Added %d models, then your favourites were full."), added));
        else
            show_notice(wxString::Format(_L("Added %d models. %d were already in your favourites."), added, known));
    });
}

void ModelsPanel::open_slicer_link(const std::string& link)
{
    auto file = parse_slicer_link(link);
    if (!file) {
        show_notice(_L("That link doesn't lead to a model file on this site, so it was not opened. Try the site's download button."));
        return;
    }
    m_expected_file = std::move(*file);
    // The browser fetches it like any other download, signed in and straight to disk. The way
    // Plater::import_model_id() does it keeps the whole file in memory. Whether every site's storage
    // answers such a link with a download has not been checked with a signed-in account.
    load_in_site_view(m_expected_file.url);
}

void ModelsPanel::watch_native_events(wxWebView* view)
{
#ifdef _WIN32
    using Microsoft::WRL::Callback;
    using Microsoft::WRL::ComPtr;

    ICoreWebView2* core = native_view(view);
    if (core == nullptr)
        return;
    const auto             alive = std::weak_ptr<bool>(m_alive);
    EventRegistrationToken token{}; // both handlers stay for as long as the view does

    ComPtr<ICoreWebView2_4> downloads;
    if (SUCCEEDED(core->QueryInterface(IID_PPV_ARGS(&downloads))))
        downloads->add_DownloadStarting(Callback<ICoreWebView2DownloadStartingEventHandler>(
            [this, alive, view](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) -> HRESULT {
                if (alive.expired())
                    return S_OK;
                start_download(args);
                if (view != m_site_view) // an empty window some pages open just to start a download
                    CallAfter([this] { close_sign_in_window(); });
                return S_OK;
            }).Get(), &token);
    else
        BOOST_LOG_TRIVIAL(error) << "Models: this WebView2 runtime is too old to take over downloads";

    // Links to other programs. wx reports most of them as a navigation first, this catches the rest, and
    // keeps Edge from offering to start whatever Windows has registered for them.
    ComPtr<ICoreWebView2_18> schemes;
    if (SUCCEEDED(core->QueryInterface(IID_PPV_ARGS(&schemes))))
        schemes->add_LaunchingExternalUriScheme(Callback<ICoreWebView2LaunchingExternalUriSchemeEventHandler>(
            [this, alive](ICoreWebView2*, ICoreWebView2LaunchingExternalUriSchemeEventArgs* args) -> HRESULT {
                args->put_Cancel(TRUE);
                const std::string link = read_text([args](LPWSTR* text) { return args->get_Uri(text); });
                if (!alive.expired() && is_slicer_link(link))
                    CallAfter([this, link] { open_slicer_link(link); });
                return S_OK;
            }).Get(), &token);
#endif
}

#ifdef _WIN32
void ModelsPanel::start_download(ICoreWebView2DownloadStartingEventArgs* args)
{
    using Microsoft::WRL::Callback;

    args->put_Handled(TRUE); // our own line shows the progress, not Edge's bubble
    args->put_Cancel(TRUE);  // unless everything below works out
    const auto refuse = [this](const wxString& why) { CallAfter([this, why] { show_notice(why); }); };
    try {
        auto download = std::make_unique<Download>();
        if (FAILED(args->get_DownloadOperation(&download->operation)))
            return;
        ICoreWebView2DownloadOperation* operation = download->operation.Get();

        const std::string address = read_text([operation](LPWSTR* text) { return operation->get_Uri(text); });
        const std::string page    = site_view_url(); // also for a popup, it belongs to this page
        std::string       name    = clean_download_name(read_text([args](LPWSTR* text) { return args->get_ResultFilePath(text); }));
        INT64             total   = -1;
        if (FAILED(operation->get_TotalBytesToReceive(&total)))
            total = -1;

        DownloadCheck check = check_model_download(page, address, name, total);
        // Signed links can end in a bare hash, and the "open in slicer" link knew the real name.
        const SlicerLink expected = std::exchange(m_expected_file, SlicerLink());
        if (check == DownloadCheck::NotAModel && !expected.file_name.empty() && expected.url == address) {
            name  = expected.file_name;
            check = check_model_download(page, address, name, total);
        }
        switch (check) {
        case DownloadCheck::Ok: break;
        case DownloadCheck::NotFromASite:
            refuse(_L("That download didn't come from one of the model sites, so it was stopped."));
            return;
        case DownloadCheck::NotAModel:
            refuse(_L("That file is not a model. Only 3MF, STL, STEP and ZIP files can be opened here."));
            return;
        case DownloadCheck::Sliced:
            refuse(_L("That file is already sliced for one printer. Download the model instead, so it can be sliced for yours."));
            return;
        case DownloadCheck::TooBig:
            refuse(_L("That file is larger than 512 MB, so it was not downloaded."));
            return;
        }
        if (m_downloads.size() >= MAX_DOWNLOADS) {
            refuse(_L("Wait for the other downloads to finish, then try this one again."));
            return;
        }

        std::string    error;
        const fs::path folder = make_download_folder(downloads_root(), error);
        if (folder.empty()) {
            refuse(wxString::Format(_L("The download could not be saved: %s"), from_u8(error)));
            return;
        }
        download->id        = ++m_next_download_id;
        download->file_name = name;
        download->path      = folder / into_path(from_u8(name));
        if (FAILED(args->put_ResultFilePath(download->path.wstring().c_str()))) {
            refuse(_L("The download could not be saved."));
            return;
        }

        const auto    alive       = std::weak_ptr<bool>(m_alive);
        const int     id          = download->id;
        const HRESULT state_bound = operation->add_StateChanged(Callback<ICoreWebView2StateChangedEventHandler>(
            [this, alive, id](ICoreWebView2DownloadOperation*, IUnknown*) -> HRESULT {
                if (!alive.expired())
                    CallAfter([this, id] { on_download_state(id); });
                return S_OK;
            }).Get(), &download->state_token);
        if (FAILED(state_bound)) { // nobody would notice it finishing
            refuse(_L("The download could not be saved."));
            return;
        }
        operation->add_BytesReceivedChanged(Callback<ICoreWebView2BytesReceivedChangedEventHandler>(
            [this, alive, id](ICoreWebView2DownloadOperation*, IUnknown*) -> HRESULT {
                if (!alive.expired())
                    on_download_progress(id);
                return S_OK;
            }).Get(), &download->bytes_token);

        m_downloads.push_back(std::move(download));
        args->put_Cancel(FALSE);
        CallAfter([this] { show_download_notice(); });
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Models: a download could not start: " << e.what();
        refuse(_L("The download could not be saved."));
    }
}
#endif

void ModelsPanel::on_download_progress(int id)
{
#ifdef _WIN32
    const auto it = std::find_if(m_downloads.begin(), m_downloads.end(), [id](const auto& download) { return download->id == id; });
    if (it == m_downloads.end())
        return;
    Download& download = **it;
    INT64     received = 0;
    INT64     total    = -1;
    download.operation->get_BytesReceived(&received);
    download.operation->get_TotalBytesToReceive(&total);
    // A server that never said how big the file is can't be allowed to fill the disk.
    if (received > MAX_MODEL_DOWNLOAD_BYTES) {
        if (!download.too_big) {
            download.too_big = true;
            download.operation->Cancel();
        }
        return;
    }
    const int percent = total > 0 ? int(received * 100 / total) : -1;
    if (percent == download.percent)
        return;
    download.percent = percent;
    show_download_notice();
#endif
}

void ModelsPanel::on_download_state(int id)
{
#ifdef _WIN32
    const auto it = std::find_if(m_downloads.begin(), m_downloads.end(), [id](const auto& download) { return download->id == id; });
    if (it == m_downloads.end())
        return;
    COREWEBVIEW2_DOWNLOAD_STATE state = COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS;
    if (FAILED((*it)->operation->get_State(&state)) || state == COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS)
        return;

    const std::unique_ptr<Download> download = std::move(*it);
    m_downloads.erase(it);
    download->stop_listening();
    COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON reason = COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_NONE;
    download->operation->get_InterruptReason(&reason);

    if (state == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED) {
        boost::system::error_code ec;
        const std::uintmax_t      size = fs::file_size(download->path, ec);
        if (!ec && size > 0 && size <= std::uintmax_t(MAX_MODEL_DOWNLOAD_BYTES)) {
            mark_downloaded(download->path);
            m_finished_models.push_back(download->path);
            show_download_notice();
            open_finished_models();
            return;
        }
    }

    boost::system::error_code cleanup_ec;
    fs::remove_all(download->path.parent_path(), cleanup_ec);
    const wxString name = from_u8(download->file_name);
    if (download->too_big)
        show_notice(_L("That file is larger than 512 MB, so it was not downloaded."));
    else if (download->cancelled)
        show_notice(_L("Download cancelled."));
    else if (reason == COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_FILE_NO_SPACE)
        show_notice(wxString::Format(_L("%s could not be saved because the disk is full."), name));
    else
        show_notice(wxString::Format(_L("%s didn't finish downloading. Check your connection and try again."), name));
    BOOST_LOG_TRIVIAL(warning) << "Models: a download stopped, reason " << int(reason);
#endif
}

void ModelsPanel::cancel_downloads()
{
#ifdef _WIN32
    for (const auto& download : m_downloads) {
        download->cancelled = true;
        download->operation->Cancel(); // on_download_state() tidies up
    }
#endif
}

void ModelsPanel::open_finished_models()
{
    // Loading can ask questions, and the next download may finish while one is on screen.
    if (m_opening_models)
        return;
    m_opening_models = true;
    ScopeGuard done([this]() { m_opening_models = false; });
    while (!m_finished_models.empty()) {
        const fs::path path = m_finished_models.front();
        m_finished_models.pop_front();
        Plater*    plater = wxGetApp().plater();
        MainFrame* frame  = wxGetApp().mainframe;
        if (plater == nullptr || frame == nullptr)
            return;
        // The same way in as a file dropped on the plate, so a 3MF asks what the user set it to ask.
        frame->select_tab(wxString(TAB_ID_PREPARE));
        wxArrayString files;
        files.Add(from_path(path));
        if (!plater->load_files(files))
            show_notice(wxString::Format(_L("%s could not be opened."), from_path(path.filename())));
    }
}

void ModelsPanel::show_notice(const wxString& text)
{
    m_notice_text->SetLabelText(text);
    m_notice_text->SetToolTip(text);
    m_cancel_download->Show(!m_downloads.empty());
    m_notice->Show();
    m_notice->Layout();
    Layout();
    m_notice_timer.StartOnce(NOTICE_MS);
}

void ModelsPanel::show_download_notice()
{
    if (m_downloads.empty()) {
        m_notice->Hide();
        Layout();
        return;
    }
#ifdef _WIN32
    const Download& first = *m_downloads.front();
    wxString        text;
    if (m_downloads.size() > 1)
        text = wxString::Format(_L("Downloading %d models"), (int) m_downloads.size());
    else
        text = wxString::Format(_L("Downloading %s"), from_u8(first.file_name));
    if (m_downloads.size() == 1 && first.percent >= 0)
        text += wxString::Format(", %d%%", first.percent);
    show_notice(text);
    m_notice_timer.Stop(); // stays until the download is over
#endif
}

}} // namespace Slic3r::GUI
