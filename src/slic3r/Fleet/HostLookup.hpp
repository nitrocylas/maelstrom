#pragma once

#include "PrinterLink.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

// Serials and MAC addresses are written with or without separators and in either case.
bool same_serial(const std::string& a, const std::string& b);

struct HostLookupPace
{
    int                                 misses = 3; // a printer that skips one answer hasn't moved
    std::chrono::steady_clock::duration interval = std::chrono::minutes(5); // most of them are just switched off
};

// Finds a printer again after the router gave it another address. A search blocks the worker for seconds,
// so it waits until the printer has really gone quiet and then stays rare.
class HostLookup
{
public:
    using Discover = std::function<std::vector<DiscoveredPrinter>(const std::atomic<bool>&)>;

    explicit HostLookup(Discover discover, HostLookupPace pace = {});

    void        answered() { m_misses = 0; }
    // Call this each time the printer didn't answer. Returns its new address, or nothing when it is unknown, unchanged
    // or not yet time to search. With somebody_else answering at current_host there is nothing to wait for.
    std::string missed(const std::string& serial, const std::string& current_host, bool somebody_else, const std::atomic<bool>& stopping);

private:
    Discover                              m_discover;
    HostLookupPace                        m_pace;
    int                                   m_misses = 0;
    std::chrono::steady_clock::time_point m_next_search{};
};

} // namespace Slic3r::Fleet
