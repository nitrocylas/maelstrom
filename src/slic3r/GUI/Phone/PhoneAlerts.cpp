#include "PhoneAlerts.hpp"

#include <algorithm>
#include <chrono>

namespace Slic3r::GUI::Phone {

std::int64_t PhoneAlerts::add(PhoneAlert alert, std::int64_t now_ms)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_newest = std::max(now_ms, m_newest + 1); // two in one millisecond, or the clock was set back
    alert.id = m_newest;
    m_alerts.push_back(std::move(alert));
    if (m_alerts.size() > KEPT)
        m_alerts.pop_front();
    return m_newest;
}

std::vector<PhoneAlert> PhoneAlerts::after(std::int64_t id) const
{
    std::vector<PhoneAlert> news;
    if (id <= 0)
        return news;
    std::lock_guard<std::mutex> lock(m_mutex);
    std::copy_if(m_alerts.begin(), m_alerts.end(), std::back_inserter(news), [id](const PhoneAlert& alert) { return alert.id > id; });
    return news;
}

std::int64_t PhoneAlerts::newest() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_newest;
}

std::int64_t clock_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

} // namespace Slic3r::GUI::Phone
