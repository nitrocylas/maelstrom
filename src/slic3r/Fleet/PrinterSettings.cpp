#include "PrinterSettings.hpp"

#include <algorithm>
#include <cmath>

namespace Slic3r::Fleet {

namespace {

// Below this the extruder grinds the filament or the firmware stops with a cold extrusion error.
constexpr double COLDEST_PRINTING_NOZZLE = 160;

constexpr double MAX_FAN_PWM = 255;

bool is_fan(SettingKind kind) { return kind == SettingKind::PartFan || kind == SettingKind::SideFan || kind == SettingKind::ChamberFan; }

double tolerance(SettingKind kind)
{
    if (kind == SettingKind::HeightOffset)
        return 0.001;
    return is_fan(kind) ? 7.0 : 0.6; // the P1S only knows 15 fan steps, almost 7 % each
}

} // namespace

const Setting* find_setting(const PrinterStatus& status, SettingKind kind, int index)
{
    const auto it = std::find_if(status.settings.begin(), status.settings.end(),
                                 [=](const Setting& setting) { return setting.kind == kind && setting.index == index; });
    return it == status.settings.end() ? nullptr : &*it;
}

Result check_setting(const PrinterStatus& status, SettingKind kind, int index, double value)
{
    const Setting* setting = find_setting(status, kind, index);
    if (setting == nullptr)
        return Result::failure("The printer doesn't let that be changed right now.");
    // Written so that NaN fails too.
    if (!(value >= setting->min && value <= setting->max))
        return Result::failure("That is outside what this printer can do.");
    if (!setting->steps.empty() && std::find(setting->steps.begin(), setting->steps.end(), value) == setting->steps.end())
        return Result::failure("This printer only knows a few fixed steps for that.");
    // A nozzle that is off anyway belongs to a toolhead that isn't in use.
    if (kind == SettingKind::Nozzle && status.state == PrinterState::Printing && setting->value > 0 && value < COLDEST_PRINTING_NOZZLE)
        return Result::failure("That is too cold to print with. Pause the print first if you want the nozzle to cool down.");
    return Result::success();
}

bool setting_applied(const PrinterStatus& status, SettingKind kind, int index, double value)
{
    const Setting* setting = find_setting(status, kind, index);
    if (setting == nullptr)
        return false;
    // Off has to be off, and a slow fan is not.
    if (is_fan(kind) && (value == 0) != (setting->value == 0))
        return false;
    return std::abs(setting->value - value) <= tolerance(kind);
}

std::string fan_gcode(int fan, double percent)
{
    const long pwm = std::lround(std::clamp(percent, 0.0, 100.0) / 100 * MAX_FAN_PWM);
    return "M106 P" + std::to_string(fan) + " S" + std::to_string(pwm);
}

} // namespace Slic3r::Fleet
