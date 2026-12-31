#pragma once

// Printers report a number when something is wrong. Nobody knows what a 2849 is, so this puts words to it.
// The texts are in resources/fleet/printer_errors, one file per brand.

#include "FleetTypes.hpp"

#include <string>

namespace Slic3r::Fleet {

// `slot` is the spool it is about, like "1B", when the printer says so. Empty for a number we have no words for.
std::string explain_printer_error(LinkKind kind, const std::string& code, const std::string& slot = {});

// Sets the code of a status together with its words.
void set_printer_error(PrinterStatus& status, LinkKind kind, const std::string& code, const std::string& slot = {});

// What to tell him. An unknown number is better than nothing, so that one is named.
std::string describe_printer_error(const PrinterStatus& status);

} // namespace Slic3r::Fleet
