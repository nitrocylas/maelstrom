#pragma once

#include "PrinterLink.hpp"

namespace Slic3r::Fleet {

// Null when the printer doesn't offer it right now.
const Setting* find_setting(const PrinterStatus& status, SettingKind kind, int index);

// Whether the printer should be asked at all. The page checks the limits too, but the printer can have moved on since
// it was drawn.
Result         check_setting(const PrinterStatus& status, SettingKind kind, int index, double value);

// True once the printer itself reports the value. Fans come back rounded to their own steps.
bool           setting_applied(const PrinterStatus& status, SettingKind kind, int index, double value);

// "M106 P0 S204" for 80 %.
std::string    fan_gcode(int fan, double percent);

} // namespace Slic3r::Fleet
