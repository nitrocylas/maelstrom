#ifndef slic3r_ProjectTabBar_hpp_
#define slic3r_ProjectTabBar_hpp_

#include "ProjectTabLayout.hpp"

#include <functional>
#include <vector>

#include <wx/control.h>
#include <wx/string.h>
#include <wx/timer.h>

namespace Slic3r { namespace GUI {

// The open projects in the title bar, where the project's name used to stand. The bare strip to
// their right still belongs to the title bar, the window is moved and maximised by it.
class ProjectTabBar : public wxControl
{
public:
    struct Item
    {
        int      id = 0;
        wxString label;
        wxString tip;
        bool     unsaved = false;

        bool operator==(const Item& other) const { return id == other.id && label == other.label && tip == other.tip && unsaved == other.unsaved; }
    };

    std::function<void(int id)> on_select;
    std::function<void(int id)> on_close;
    std::function<void()>       on_new;

    explicit ProjectTabBar(wxWindow* parent);

    void set_tabs(std::vector<Item> items, int active_id);
    void rescale(); // after the window moved to a screen with another scaling

    wxSize DoGetBestSize() const override;
    bool   AcceptsFocusFromKeyboard() const override { return false; }

protected:
#ifdef __WXMSW__
    WXLRESULT MSWWindowProc(WXUINT message, WXWPARAM wparam, WXLPARAM lparam) override;
#endif

private:
    void on_paint();
    void on_mouse_move(const wxPoint& position);
    void on_press(const wxPoint& position, bool closes);
    void on_fade();
    void update_layout();
    void set_hover(ProjectTabLayout::Hit hit);
    void paint_tab(class wxGraphicsContext& gc, int tab);
    void paint_new_tab(wxGraphicsContext& gc);
    int  active_index() const;

    std::vector<Item>     m_items;
    int                   m_active_id = 0;
    ProjectTabLayout      m_layout;
    ProjectTabLayout::Hit m_hover;
    // How far each tab, and the + as the last entry, has lit up under the mouse: 0 to 1.
    std::vector<double>   m_glow{0.};
    wxTimer               m_fade;
};

}} // namespace Slic3r::GUI

#endif // slic3r_ProjectTabBar_hpp_
