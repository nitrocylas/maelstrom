#pragma once

#include "FleetTypes.hpp"

#include <string>
#include <vector>

namespace Slic3r::Fleet {

// The saved printer list, <data_dir>/fleet.json.
class FleetStore
{
public:
    explicit FleetStore(std::string path);

    bool load(std::string& error); // a missing file is an empty fleet, a broken one is an error and is left alone
    bool save(std::string& error) const; // writes next to it and swaps, his PC loses power sometimes

    const std::vector<PrinterRecord>& printers() const { return m_printers; }
    const PrinterRecord*              find(const std::string& id) const;
    std::string                       add(PrinterRecord record); // returns the new id
    // An empty access_code keeps the saved one, unless clear_code is set or the entry now stands for another printer.
    bool                              update(const PrinterRecord& record, bool clear_code = false);
    bool                              remove(const std::string& id);

private:
    std::string                m_path;
    std::vector<PrinterRecord> m_printers;
    bool                       m_load_failed = false;
};

} // namespace Slic3r::Fleet
