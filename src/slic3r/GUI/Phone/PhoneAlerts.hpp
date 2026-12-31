#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace Slic3r::GUI::Phone {

struct PhoneAlert
{
    std::int64_t id = 0;
    std::string  printer; // its id
    std::string  title;
    std::string  body;
    bool         is_warning = false;
};

// What Windows was told lately, for phones that ask what they missed. The numbers come from the clock, so they keep
// going up when Maelstrom starts again and a phone never gets the same one twice.
class PhoneAlerts
{
public:
    static constexpr std::size_t KEPT = 50;

    std::int64_t add(PhoneAlert alert, std::int64_t now_ms);

    // Everything newer than `id`. A phone that has just been paired asks with 0 and gets nothing old.
    std::vector<PhoneAlert> after(std::int64_t id) const;
    // Where a phone that knows nothing yet starts.
    std::int64_t            newest() const;

private:
    mutable std::mutex     m_mutex;
    std::deque<PhoneAlert> m_alerts;
    std::int64_t           m_newest = 0;
};

std::int64_t clock_ms();

} // namespace Slic3r::GUI::Phone
