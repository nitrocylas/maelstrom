#include "SpeedHold.hpp"

#include "PrinterSettings.hpp"

#include <cmath>

namespace Slic3r::Fleet {

namespace {

constexpr double NORMAL_SPEED = 100; // percent, what a file puts it back to
constexpr double SAME_SPEED   = 0.6; // the printers report whole percents
// A K2 doesn't take a speed while it changes the filament, which can be minutes. So it is asked now and then, and
// the pages get their status and he his buttons in between. After a quarter of an hour it really doesn't want to.
constexpr int    ASK_EACH     = 3;
constexpr int    MAX_RESETS   = 200;

} // namespace

void SpeedHold::choose(const std::string& job, double percent)
{
    *this = {};
    if (std::abs(percent - NORMAL_SPEED) <= SAME_SPEED)
        return; // that is where a file would put it anyway
    m_job     = job;
    m_percent = percent;
}

std::optional<double> SpeedHold::put_back(const PrinterStatus& status)
{
    if (!m_percent || status.state == PrinterState::Offline || status.state == PrinterState::NeedsAuth)
        return std::nullopt; // the print goes on without us
    const bool other_job = !m_job.empty() && !status.job_name.empty() && status.job_name != m_job;
    if (other_job || !is_job_active(status.state)) {
        *this = {};
        return std::nullopt;
    }
    const Setting* speed = find_setting(status, SettingKind::Speed, 0);
    if (speed == nullptr)
        return std::nullopt;
    if (std::abs(speed->value - *m_percent) <= SAME_SPEED) {
        m_resets = 0;
        return std::nullopt;
    }
    if (std::abs(speed->value - NORMAL_SPEED) > SAME_SPEED || m_resets >= MAX_RESETS) {
        *this = {};
        return std::nullopt;
    }
    return m_resets++ % ASK_EACH == 0 ? m_percent : std::nullopt;
}

} // namespace Slic3r::Fleet
