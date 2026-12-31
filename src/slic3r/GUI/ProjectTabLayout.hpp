#ifndef slic3r_ProjectTabLayout_hpp_
#define slic3r_ProjectTabLayout_hpp_

#include <vector>

namespace Slic3r { namespace GUI {

// Pixels, already scaled for the screen.
struct ProjectTabMetrics
{
    int max_tab   = 0;
    int min_tab   = 0; // below this the names can't be told apart, so tabs go out of view instead
    int gap       = 0;
    int close_box = 0; // the x at a tab's right end
    int new_tab   = 0; // the + after the last tab
    int drag_room = 0; // bare strip kept on the right, the window is moved by it
};

// Where each tab of the title bar goes. All tabs get the same width and shrink together.
class ProjectTabLayout
{
public:
    enum class Part { None, Tab, Close, NewTab };
    struct Hit
    {
        Part part = Part::None;
        int  tab  = -1; // position in the row
    };

    ProjectTabLayout() = default;
    ProjectTabLayout(int count, int active, int width, const ProjectTabMetrics& metrics);

    int first() const { return m_first; } // the leftmost one in view, always keeps the active one in view
    int visible() const { return m_visible; }
    int tab_width() const { return m_tab_width; }
    int tab_left(int tab) const { return (tab - m_first) * (m_tab_width + m_metrics.gap); }
    int new_tab_left() const { return m_visible * (m_tab_width + m_metrics.gap); }

    Hit hit(int x) const;

private:
    ProjectTabMetrics m_metrics;
    int               m_first     = 0;
    int               m_visible   = 0;
    int               m_tab_width = 0;
};

}} // namespace Slic3r::GUI

#endif // slic3r_ProjectTabLayout_hpp_
