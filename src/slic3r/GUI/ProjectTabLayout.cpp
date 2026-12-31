#include "ProjectTabLayout.hpp"

#include <algorithm>

namespace Slic3r { namespace GUI {

ProjectTabLayout::ProjectTabLayout(int count, int active, int width, const ProjectTabMetrics& metrics) : m_metrics(metrics)
{
    if (count <= 0)
        return;
    const int room = std::max(0, width - metrics.new_tab - metrics.drag_room);
    // Each tab brings its gap along, the last one's sits before the +.
    m_visible   = std::clamp(room / (metrics.min_tab + metrics.gap), 1, count);
    m_tab_width = std::clamp(room / m_visible - metrics.gap, metrics.min_tab, metrics.max_tab);
    // Scrolled no further than it takes to show the active tab.
    m_first = std::clamp(active - m_visible + 1, 0, count - m_visible);
}

ProjectTabLayout::Hit ProjectTabLayout::hit(int x) const
{
    if (x < 0 || m_visible == 0)
        return {};
    const int pitch = m_tab_width + m_metrics.gap;
    const int slot  = x / pitch;
    if (slot < m_visible) {
        const int inside = x - slot * pitch;
        if (inside >= m_tab_width)
            return {};
        return {inside >= m_tab_width - m_metrics.close_box ? Part::Close : Part::Tab, m_first + slot};
    }
    return {x < new_tab_left() + m_metrics.new_tab ? Part::NewTab : Part::None, -1};
}

}} // namespace Slic3r::GUI
