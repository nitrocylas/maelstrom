#pragma once

// Plain data shared by every part of the Fleet: the printer links fill it in, the
// service keeps it, and the Fleet page gets it as JSON. No wx and no wxGetApp() in
// here, so the unit tests can use it without a running app.

#include <nlohmann/json_fwd.hpp>

#include <optional>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

enum class LinkKind { Creality, Flashforge, Bambu, Moonraker, SendOnly };

enum class PrinterState {
    Offline,   // no answer
    NeedsAuth, // answered, but refused our code, or LAN/Developer mode is off
    Idle,
    Preparing, // heating, levelling, unzipping
    Printing,
    Paused,
    Finished,
    Error,
    Busy       // answered with a state we don't know; never treated as free
};

enum class JobAction { Pause, Resume, Cancel };

// What can be changed while the printer runs.
enum class SettingKind { Nozzle, Bed, Chamber, Speed, Flow, PartFan, SideFan, ChamberFan, HeightOffset };

enum class CameraKind {
    None,
    Mjpeg,  // the page loads `url` in an <img>
    WebRtc, // the page makes an offer and the link trades it for an answer
    Frames  // the link pushes JPEGs, for printers with their own camera protocol
};

// What the user typed in or discovery found. Saved to fleet.json.
struct PrinterRecord
{
    std::string id;            // made by us, never changes
    std::string name;
    LinkKind    kind = LinkKind::SendOnly;
    std::string host;          // bare IP or host name
    std::string serial;        // Flashforge and Bambu need it, Creality uses the MAC here
    std::string access_code;   // check code / access code / API key. Must not reach the page or the log
    std::string host_type;     // print_host type key for SendOnly, e.g. "octoprint"
    std::string printer_preset;
    std::string process_preset; // empty = the preset's default process
};

struct FilamentSlot
{
    int         unit = 0;   // raw box / AMS id, exactly as the printer numbers it
    int         index = 0;  // raw slot id inside that unit
    std::string label;      // "1A", "Slot 3"
    bool        loaded = false;
    bool        external = false;
    std::string material;   // "PLA"
    std::string name;       // "Hyper PLA", may be empty
    std::string color;      // "#RRGGBB", empty when unknown
    int         remaining_percent = -1;
    std::string filament_id;      // the printer's own number for this filament, empty when it has none
    bool        editable = false; // colour and type can be set from here. Not for an empty slot or a spool with a tag
    int         head = -1;        // the only one it can feed, see NozzleSides.hpp. -1 = any
};

// What he wants a slot to say.
struct SpoolEdit
{
    int         unit = 0; // as in FilamentSlot
    int         index = 0;
    std::string type;  // a SpoolType's name
    std::string color; // "#RRGGBB"
};

struct Temperature
{
    double current = 0;
    double target  = 0;
};

// A nozzle the printer has, on a head or parked in the H2C's rack.
struct Hotend
{
    int    head = 0; // which one uses it, see NozzleSides.hpp
    double diameter = 0;
};

// One thing that can be changed, as the printer has it now. Temperatures in degrees, the height offset in mm, the
// rest in percent.
struct Setting
{
    SettingKind         kind  = SettingKind::Bed;
    int                 index = 0; // which nozzle
    double              value = 0; // for a temperature its target, 0 = off
    double              min   = 0;
    double              max   = 0;
    std::vector<double> steps; // when only these work
    std::string         name;  // when the usual one won't do
};

struct PrinterStatus
{
    PrinterState               state = PrinterState::Offline;
    std::string                message;      // shown as is: what is wrong and what to do about it
    std::string                job_name;
    double                     progress = 0; // 0..1
    int                        layer = 0;
    int                        total_layers = 0;
    int                        seconds_left = -1; // -1 = the printer doesn't say
    std::vector<Temperature>   nozzles;
    std::vector<Hotend>        hotends; // only from printers that have a rack of them
    Temperature                bed;
    std::optional<Temperature> chamber;
    std::vector<FilamentSlot>  slots;
    bool                       slots_known = false; // false = `slots` is missing or partial, not "nothing loaded"
    std::optional<bool>        light;               // empty = no light we can switch
    std::vector<Setting>       settings;            // only what works right now, so an idle printer has no speed
    std::string                error_code;   // can be set while printing too (a latched warning)
    std::string                error_text;   // the same in words, empty for a code we don't know
    std::string                error_slot;   // the spool it is about, like "1B", empty when the printer doesn't say
    bool                       needs_clearing = false; // takes no job until that error is cleared on its screen
    bool                       may_miss_jams = false; // it prints with a filament error still set, and may stay silent about the next one
    std::string                bed_type;     // the build plate it last saw, as curr_bed_type spells it. Empty when it doesn't say
    bool                       plate_waiting = false; // takes no job until someone says the plate is empty, see confirm_plate_clear()
    bool                       last_print_failed = false; // the printer is free again, but the last job didn't finish; job_name still names it
};

struct CameraInfo
{
    CameraKind  kind = CameraKind::None;
    std::string url;
};

struct DiscoveredPrinter
{
    LinkKind    kind = LinkKind::SendOnly;
    std::string name;
    std::string model;
    std::string host;
    std::string serial;
    bool        needs_code = false;
};

// One filament the sliced plate really uses.
struct ProjectFilament
{
    int         index = 0; // 0-based position in the project's filament list, which is also the G-code tool
    std::string material;
    std::string color;
    double      grams = 0;
    int         head = -1; // the one it was sliced for, see NozzleSides.hpp. -1 = the printer has only one
    int         nozzle_group = -1; // SliceOutput::nozzle_groups. -1 = not known, or it is printed with several
};

struct SlotAssignment
{
    ProjectFilament filament;
    FilamentSlot    slot;
};

const char*                to_key(LinkKind kind);
const char*                to_key(PrinterState state);
const char*                to_key(CameraKind kind);
const char*                to_key(SettingKind kind);
std::optional<SettingKind> setting_kind_from_key(const std::string& key);
std::optional<LinkKind>    link_kind_from_key(const std::string& key);

// "#RRGGBB" from whatever a printer sends: "#0RRGGBB", "0RRGGBB", "RRGGBBAA", lower case. Empty if it isn't a colour.
std::string                normalize_color(const std::string& raw);

// True when starting a job can't wreck one that is already running.
bool                       can_start_job(PrinterState state);
// Printing, or close enough to it that its file must not be touched.
bool                       is_job_active(PrinterState state);

nlohmann::json             to_json(const FilamentSlot& slot);
nlohmann::json             to_json(const Setting& setting);
nlohmann::json             to_json(const PrinterStatus& status);
nlohmann::json             to_json(const DiscoveredPrinter& printer);
nlohmann::json             to_public_json(const PrinterRecord& record); // has "has_code", never the code itself

} // namespace Slic3r::Fleet
