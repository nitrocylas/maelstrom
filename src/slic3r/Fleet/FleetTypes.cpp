#include "FleetTypes.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

namespace Slic3r::Fleet {

using nlohmann::json;

namespace {

// The keys end up in fleet.json and in the page's messages, so they are never renamed or translated.
constexpr struct
{
    LinkKind    kind;
    const char* key;
} LINK_KIND_KEYS[] = {
    {LinkKind::Creality, "creality"},
    {LinkKind::Flashforge, "flashforge"},
    {LinkKind::Bambu, "bambu"},
    {LinkKind::Moonraker, "moonraker"},
    {LinkKind::SendOnly, "send_only"},
};

constexpr struct
{
    SettingKind kind;
    const char* key;
} SETTING_KEYS[] = {
    {SettingKind::Nozzle, "nozzle"},         {SettingKind::Bed, "bed"},
    {SettingKind::Chamber, "chamber"},       {SettingKind::Speed, "speed"},
    {SettingKind::Flow, "flow"},             {SettingKind::PartFan, "part_fan"},
    {SettingKind::SideFan, "side_fan"},      {SettingKind::ChamberFan, "chamber_fan"},
    {SettingKind::HeightOffset, "height_offset"},
};

json temperature_json(const Temperature& temperature)
{
    return json{{"current", temperature.current}, {"target", temperature.target}};
}

} // namespace

const char* to_key(LinkKind kind)
{
    for (const auto& entry : LINK_KIND_KEYS)
        if (entry.kind == kind)
            return entry.key;
    return "send_only";
}

const char* to_key(PrinterState state)
{
    switch (state) {
    case PrinterState::Offline: return "offline";
    case PrinterState::NeedsAuth: return "needs_auth";
    case PrinterState::Idle: return "idle";
    case PrinterState::Preparing: return "preparing";
    case PrinterState::Printing: return "printing";
    case PrinterState::Paused: return "paused";
    case PrinterState::Finished: return "finished";
    case PrinterState::Error: return "error";
    case PrinterState::Busy: break;
    }
    return "busy";
}

const char* to_key(CameraKind kind)
{
    switch (kind) {
    case CameraKind::None: break;
    case CameraKind::Mjpeg: return "mjpeg";
    case CameraKind::WebRtc: return "webrtc";
    case CameraKind::Frames: return "frames";
    }
    return "none";
}

const char* to_key(SettingKind kind)
{
    for (const auto& entry : SETTING_KEYS)
        if (entry.kind == kind)
            return entry.key;
    return "";
}

std::optional<SettingKind> setting_kind_from_key(const std::string& key)
{
    for (const auto& entry : SETTING_KEYS)
        if (key == entry.key)
            return entry.kind;
    return std::nullopt;
}

std::optional<LinkKind> link_kind_from_key(const std::string& key)
{
    for (const auto& entry : LINK_KIND_KEYS)
        if (key == entry.key)
            return entry.kind;
    return std::nullopt;
}

std::string normalize_color(const std::string& raw)
{
    std::string digits = raw;
    if (!digits.empty() && digits.front() == '#')
        digits.erase(0, 1);
    if (!std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isxdigit(c) != 0; }))
        return {};

    // Creality puts a 0 in front: "#0ffffff" is white.
    if (digits.size() == 7 && digits.front() == '0')
        digits.erase(0, 1);
    if (digits.size() == 8) {
        // Bambu adds an alpha and sends "00000000" for clear filament. Reading that as black
        // would match it to a black part.
        if (digits.compare(6, 2, "00") == 0)
            return {};
        digits.resize(6);
    }
    if (digits.size() != 6)
        return {};

    std::transform(digits.begin(), digits.end(), digits.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return "#" + digits;
}

bool is_job_active(PrinterState state)
{
    return state == PrinterState::Preparing || state == PrinterState::Printing || state == PrinterState::Paused ||
           state == PrinterState::Busy;
}

bool can_start_job(PrinterState state) { return state == PrinterState::Idle || state == PrinterState::Finished; }

json to_json(const FilamentSlot& slot)
{
    return json{
        {"unit", slot.unit},
        {"index", slot.index},
        {"label", slot.label},
        {"loaded", slot.loaded},
        {"external", slot.external},
        {"material", slot.material},
        {"name", slot.name},
        {"color", slot.color},
        {"remaining_percent", slot.remaining_percent},
        {"filament_id", slot.filament_id},
        {"editable", slot.editable},
        {"head", slot.head},
    };
}

json to_json(const Setting& setting)
{
    return json{
        {"key", to_key(setting.kind)}, {"index", setting.index}, {"value", setting.value},
        {"min", setting.min},          {"max", setting.max},     {"steps", setting.steps},
        {"name", setting.name},
    };
}

json to_json(const PrinterStatus& status)
{
    json nozzles = json::array();
    for (const Temperature& nozzle : status.nozzles)
        nozzles.push_back(temperature_json(nozzle));
    json slots = json::array();
    for (const FilamentSlot& slot : status.slots)
        slots.push_back(to_json(slot));
    json settings = json::array();
    for (const Setting& setting : status.settings)
        settings.push_back(to_json(setting));

    json result;
    result["state"]             = to_key(status.state);
    result["message"]           = status.message;
    result["job_name"]          = status.job_name;
    result["progress"]          = status.progress;
    result["layer"]             = status.layer;
    result["total_layers"]      = status.total_layers;
    result["seconds_left"]      = status.seconds_left;
    result["nozzles"]           = std::move(nozzles);
    result["bed"]               = temperature_json(status.bed);
    result["chamber"]           = status.chamber ? temperature_json(*status.chamber) : json(nullptr);
    result["slots"]             = std::move(slots);
    result["slots_known"]       = status.slots_known;
    result["light"]             = status.light ? json(*status.light) : json(nullptr);
    result["settings"]          = std::move(settings);
    result["error_code"]        = status.error_code;
    result["error_text"]        = status.error_text;
    result["bed_type"]          = status.bed_type;
    result["plate_waiting"]     = status.plate_waiting;
    result["last_print_failed"] = status.last_print_failed;
    return result;
}

json to_json(const DiscoveredPrinter& printer)
{
    return json{
        {"kind", to_key(printer.kind)},
        {"name", printer.name},
        {"model", printer.model},
        {"host", printer.host},
        {"serial", printer.serial},
        {"needs_code", printer.needs_code},
    };
}

json to_public_json(const PrinterRecord& record)
{
    return json{
        {"id", record.id},
        {"name", record.name},
        {"kind", to_key(record.kind)},
        {"host", record.host},
        {"serial", record.serial},
        {"host_type", record.host_type},
        {"printer_preset", record.printer_preset},
        {"process_preset", record.process_preset},
        {"has_code", !record.access_code.empty()},
    };
}

} // namespace Slic3r::Fleet
