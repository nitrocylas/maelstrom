#include "HostLookup.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

#include <boost/log/trivial.hpp>

namespace Slic3r::Fleet {

namespace {

std::string bare_serial(const std::string& serial)
{
    std::string bare;
    for (const unsigned char c : serial)
        if (std::isalnum(c) != 0)
            bare += static_cast<char>(std::toupper(c));
    return bare;
}

} // namespace

bool same_serial(const std::string& a, const std::string& b)
{
    const std::string left = bare_serial(a);
    return !left.empty() && left == bare_serial(b);
}

HostLookup::HostLookup(Discover discover, HostLookupPace pace) : m_discover(std::move(discover)), m_pace(pace) {}

std::string HostLookup::missed(const std::string& serial, const std::string& current_host, bool somebody_else, const std::atomic<bool>& stopping)
{
    using Clock = std::chrono::steady_clock;
    m_misses    = std::min(m_misses + 1, m_pace.misses);
    if (!m_discover || serial.empty() || stopping || (m_misses < m_pace.misses && !somebody_else) || Clock::now() < m_next_search)
        return {};

    const std::vector<DiscoveredPrinter> printers = m_discover(stopping);
    m_next_search = Clock::now() + m_pace.interval; // counted from the end, the search itself takes a while
    const auto found = std::find_if(printers.begin(), printers.end(),
                                    [&serial](const DiscoveredPrinter& printer) { return same_serial(printer.serial, serial); });
    if (found == printers.end() || found->host.empty() || found->host == current_host)
        return {};
    BOOST_LOG_TRIVIAL(info) << "Fleet: a printer moved from " << current_host << " to " << found->host;
    m_misses = 0;
    return found->host;
}

} // namespace Slic3r::Fleet
