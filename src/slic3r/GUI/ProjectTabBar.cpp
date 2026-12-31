#include "ProjectTabBar.hpp"

#include "I18N.hpp"
#include "Theme.hpp"
#include "Widgets/Label.hpp"

#include <algorithm>
#include <memory>
#include <utility>

#include <wx/dcbuffer.h>
#include <wx/graphics.h>

#ifdef __WXMSW__
#include <windowsx.h>
#endif

namespace Slic3r { namespace GUI {

using Part = ProjectTabLayout::Part;

namespace {

// Sizes in DIP.
constexpr int BAR_HEIGHT   = 30;
constexpr int MAX_TAB      = 200;
constexpr int MIN_TAB      = 84;
constexpr int TAB_GAP      = 2;
constexpr int TAB_TOP      = 3;
constexpr int TAB_RADIUS   = 6;
constexpr int TEXT_LEFT    = 12;
constexpr int CLOSE_BOX    = 26;
constexpr int CLOSE_SPOT   = 16; // what lights up around the x
constexpr int CLOSE_ARM    = 3;
constexpr int UNSAVED_DOT  = 6;
constexpr int NEW_TAB      = 30;
constexpr int NEW_TAB_SPOT = 22;
constexpr int NEW_TAB_ARM  = 5;
constexpr int DRAG_ROOM    = 60;
constexpr int UNDERLINE    = 2;

constexpr int    FADE_FRAME_MS = 15;
constexpr double FADE_STEP     = 0.14; // about a tenth of a second from dark to lit

constexpr Theme::Rgb BAR_COLOUR    = 0x101B21; // the rest of the title bar
constexpr Theme::Rgb ACTIVE_COLOUR = 0x2D3A42;
constexpr Theme::Rgb ACCENT        = 0x009688;
constexpr int        IDLE_TEXT     = 175; // of 255, the sleeping tabs' names
constexpr int        GLOW_ALPHA    = 26;
constexpr int        SPOT_ALPHA    = 46;

wxColour white(int alpha) { return wxColour(255, 255, 255, alpha); }

} // namespace

ProjectTabBar::ProjectTabBar(wxWindow* parent) : m_fade(this)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    Create(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);

    Bind(wxEVT_PAINT, [this](wxPaintEvent&) { on_paint(); });
    Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        update_layout();
        event.Skip();
    });
    Bind(wxEVT_MOTION, [this](wxMouseEvent& event) { on_mouse_move(event.GetPosition()); });
    Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) { set_hover({}); });
    Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& event) { on_press(event.GetPosition(), false); });
    Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent& event) { on_press(event.GetPosition(), false); });
    Bind(wxEVT_MIDDLE_DOWN, [this](wxMouseEvent& event) { on_press(event.GetPosition(), true); });
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { on_fade(); });
}

wxSize ProjectTabBar::DoGetBestSize() const { return FromDIP(wxSize(MIN_TAB, BAR_HEIGHT)); }

void ProjectTabBar::rescale()
{
    InvalidateBestSize();
    update_layout();
}

int ProjectTabBar::active_index() const
{
    const auto it = std::find_if(m_items.begin(), m_items.end(), [this](const Item& item) { return item.id == m_active_id; });
    return it == m_items.end() ? 0 : int(it - m_items.begin());
}

void ProjectTabBar::set_tabs(std::vector<Item> items, int active_id)
{
    // Asked after every little change to the project, mostly with nothing new.
    if (items == m_items && active_id == m_active_id)
        return;
    m_items     = std::move(items);
    m_active_id = active_id;
    m_glow.assign(m_items.size() + 1, 0.);
    update_layout();
    // Something may have moved under a mouse that stands still.
    const wxPoint mouse = ScreenToClient(wxGetMousePosition());
    m_hover             = {};
    if (GetClientRect().Contains(mouse))
        on_mouse_move(mouse);
}

void ProjectTabBar::update_layout()
{
    const ProjectTabMetrics metrics{FromDIP(MAX_TAB), FromDIP(MIN_TAB), FromDIP(TAB_GAP), FromDIP(CLOSE_BOX), FromDIP(NEW_TAB), FromDIP(DRAG_ROOM)};
    m_layout = ProjectTabLayout(int(m_items.size()), active_index(), GetClientSize().GetWidth(), metrics);
    Refresh();
}

void ProjectTabBar::on_mouse_move(const wxPoint& position) { set_hover(m_layout.hit(position.x)); }

void ProjectTabBar::set_hover(ProjectTabLayout::Hit hit)
{
    if (hit.part == m_hover.part && hit.tab == m_hover.tab)
        return;
    m_hover = hit;
    switch (hit.part) {
    case Part::Tab: SetToolTip(m_items[hit.tab].tip); break;
    case Part::Close: SetToolTip(_L("Close this project")); break;
    case Part::NewTab: SetToolTip(_L("New project tab")); break;
    case Part::None: UnsetToolTip(); break;
    }
    if (!m_fade.IsRunning())
        m_fade.Start(FADE_FRAME_MS);
    Refresh();
}

void ProjectTabBar::on_fade()
{
    bool moving = false;
    for (std::size_t i = 0; i < m_glow.size(); ++i) {
        const bool lit = i < m_items.size() ? m_hover.tab == int(i) : m_hover.part == Part::NewTab;
        const double next = std::clamp(m_glow[i] + (lit ? FADE_STEP : -FADE_STEP), 0., 1.);
        moving |= next != m_glow[i];
        m_glow[i] = next;
    }
    if (moving)
        Refresh();
    else
        m_fade.Stop();
}

void ProjectTabBar::on_press(const wxPoint& position, bool closes)
{
    const ProjectTabLayout::Hit hit = m_layout.hit(position.x);
    // Switching loads a project and rebuilds this row, so it waits until the click is over.
    if (hit.part == Part::NewTab && !closes)
        CallAfter([this] { if (on_new) on_new(); });
    if (hit.tab < 0)
        return;
    const int id = m_items[hit.tab].id;
    if (closes || hit.part == Part::Close)
        CallAfter([this, id] { if (on_close) on_close(id); });
    else
        CallAfter([this, id] { if (on_select) on_select(id); });
}

void ProjectTabBar::on_paint()
{
    wxBufferedPaintDC dc(this);
    dc.SetBackground(wxBrush(Theme::dark_colour(BAR_COLOUR)));
    dc.Clear();
    const std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (gc == nullptr)
        return;
    for (int i = 0; i < m_layout.visible(); ++i)
        paint_tab(*gc, m_layout.first() + i);
    paint_new_tab(*gc);
}

void ProjectTabBar::paint_tab(wxGraphicsContext& gc, int tab)
{
    const Item&  item   = m_items[tab];
    const bool   active = item.id == m_active_id;
    const double height = GetClientSize().GetHeight();
    const double left   = m_layout.tab_left(tab);
    const double width  = m_layout.tab_width();
    const double top    = FromDIP(TAB_TOP);

    gc.SetPen(*wxTRANSPARENT_PEN);
    if (active || m_glow[tab] > 0.) {
        gc.SetBrush(active ? wxBrush(Theme::dark_colour(ACTIVE_COLOUR)) : wxBrush(white(int(GLOW_ALPHA * m_glow[tab]))));
        gc.DrawRoundedRectangle(left, top, width, height - 2 * top, FromDIP(TAB_RADIUS));
    }
    if (active) {
        const double inset = FromDIP(TAB_RADIUS) + FromDIP(TAB_GAP);
        gc.SetBrush(wxBrush(Theme::colour(ACCENT)));
        gc.DrawRoundedRectangle(left + inset, height - top - FromDIP(UNDERLINE), width - 2 * inset, FromDIP(UNDERLINE), FromDIP(UNDERLINE) / 2.);
    }

    wxDouble text_width = 0., text_height = 0.;
    gc.SetFont(active ? Label::Head_12 : Label::Body_12, white(active ? 255 : IDLE_TEXT + int((255 - IDLE_TEXT) * m_glow[tab])));
    gc.GetTextExtent(item.label, &text_width, &text_height);
    const double text_left = left + FromDIP(TEXT_LEFT);
    const double box_left  = left + width - FromDIP(CLOSE_BOX);
    gc.PushState();
    gc.Clip(text_left, 0, box_left - text_left, height);
    gc.DrawText(item.label, text_left, (height - text_height) / 2);
    gc.PopState();

    // An unsaved project shows a dot where the x appears once the mouse is there.
    const double middle_x = box_left + FromDIP(CLOSE_BOX) / 2.;
    const double middle_y = height / 2;
    const bool   hovered  = m_hover.tab == tab;
    if (item.unsaved && !hovered) {
        const double dot = FromDIP(UNSAVED_DOT);
        gc.SetBrush(wxBrush(Theme::colour(ACCENT)));
        gc.DrawEllipse(middle_x - dot / 2, middle_y - dot / 2, dot, dot);
        return;
    }
    if (!active && !hovered)
        return;
    if (hovered && m_hover.part == Part::Close) {
        const double spot = FromDIP(CLOSE_SPOT);
        gc.SetBrush(wxBrush(white(SPOT_ALPHA)));
        gc.DrawRoundedRectangle(middle_x - spot / 2, middle_y - spot / 2, spot, spot, FromDIP(TAB_RADIUS) / 2.);
    }
    const double arm = FromDIP(CLOSE_ARM);
    gc.SetPen(wxPen(white(hovered ? 255 : IDLE_TEXT), std::max(1, FromDIP(1))));
    gc.StrokeLine(middle_x - arm, middle_y - arm, middle_x + arm, middle_y + arm);
    gc.StrokeLine(middle_x - arm, middle_y + arm, middle_x + arm, middle_y - arm);
}

void ProjectTabBar::paint_new_tab(wxGraphicsContext& gc)
{
    const double middle_x = m_layout.new_tab_left() + FromDIP(NEW_TAB) / 2.;
    const double middle_y = GetClientSize().GetHeight() / 2.;
    const double glow     = m_glow.back();
    if (glow > 0.) {
        const double spot = FromDIP(NEW_TAB_SPOT);
        gc.SetPen(*wxTRANSPARENT_PEN);
        gc.SetBrush(wxBrush(white(int(SPOT_ALPHA * glow))));
        gc.DrawRoundedRectangle(middle_x - spot / 2, middle_y - spot / 2, spot, spot, FromDIP(TAB_RADIUS));
    }
    const double arm = FromDIP(NEW_TAB_ARM);
    gc.SetPen(wxPen(white(IDLE_TEXT + int((255 - IDLE_TEXT) * glow)), std::max(1, FromDIP(1))));
    gc.StrokeLine(middle_x - arm, middle_y, middle_x + arm, middle_y);
    gc.StrokeLine(middle_x, middle_y - arm, middle_x, middle_y + arm);
}

#ifdef __WXMSW__
WXLRESULT ProjectTabBar::MSWWindowProc(WXUINT message, WXWPARAM wparam, WXLPARAM lparam)
{
    if (message == WM_NCHITTEST) {
        const wxPoint position = ScreenToClient(wxPoint(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)));
        // The title bar answers for the bare strip: dragging, double click, snapping.
        if (m_layout.hit(position.x).part == Part::None)
            return HTTRANSPARENT;
    }
    return wxControl::MSWWindowProc(message, wparam, lparam);
}
#endif

}} // namespace Slic3r::GUI
