#pragma once

#include <map>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

// Which loaded colour he agreed to print a project colour with. A printer only offers a few dozen colours to
// name a spool by, so his teal spool is "blue" on the K2 for good. Once he sent a job like that it is right, and
// nobody should ask again.
class ColorMemory
{
public:
    // The newest choice comes first. Colours in any form normalize_color() knows, unknown ones are left out.
    void agree(const std::string& filament_color, const std::string& slot_color);
    // 0 for the newest choice, then 1 and so on. -1 when he never agreed to this pair.
    int  rank(const std::string& filament_color, const std::string& slot_color) const;

    // A file that isn't there is an empty memory, a broken one is an error and leaves it empty.
    bool load(const std::string& path, std::string& error);
    bool save(const std::string& path, std::string& error) const;

private:
    std::map<std::string, std::vector<std::string>> m_choices; // project colour -> slot colours
};

} // namespace Slic3r::Fleet
