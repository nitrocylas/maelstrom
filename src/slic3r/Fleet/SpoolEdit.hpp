#pragma once

#include "PrinterLink.hpp"

#include <string>
#include <vector>

namespace Slic3r::Fleet {

// A filament as the printer's own menu has it. The printer wants all of it back when a slot is set.
struct SpoolType
{
    std::string name;     // "Generic PLA", what he picks
    std::string material; // "PLA"
    std::string id;       // the printer's number for it, empty for a Flashforge
    std::string vendor;
    int         min_nozzle = 0;
    int         max_nozzle = 0;
    double      pressure   = 0; // pressure advance, only a K2 asks for it
};

// The filaments a printer of that kind lets us put into a slot. Empty when its slots can't be set.
const std::vector<SpoolType>&   spool_types(LinkKind kind);
const SpoolType*                find_spool_type(LinkKind kind, const std::string& name);
// The only colours the printer keeps, or empty when it takes any.
const std::vector<std::string>& spool_colors(LinkKind kind);

// Whether the printer should be asked at all. Also looks at what it is doing: the slots of a running print stay alone.
Result                          check_spool_edit(LinkKind kind, const PrinterStatus& status, const SpoolEdit& edit);

// True once the printer itself reports the slot like that.
bool                            spool_edit_applied(LinkKind kind, const PrinterStatus& status, const SpoolEdit& edit);

// Types and colours of every kind of printer, for the page: {"bambu": {"types": [{"id", "name", "material"}], "colors": []}}
nlohmann::json                  spool_choices_json();

} // namespace Slic3r::Fleet
