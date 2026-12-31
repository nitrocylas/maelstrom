#pragma once

#include "HostLookup.hpp"
#include "MoonrakerLink.hpp"
#include "PrinterLink.hpp"
#include "SpoolEdit.hpp"

#include <nlohmann/json_fwd.hpp>

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

// What a K2 tells us about itself. It pushes small messages holding only what changed, so they are merged
// here. Only the fields Fleet shows are kept, which also keeps this from growing.
// Where a K2 print is. It sends whole percents only.
struct CrealityPace
{
    double                elapsed      = 0; // seconds of printing, without the pauses
    int                   percent      = 0;
    double                printer_left = 0; // what the printer itself says
    std::optional<double> percent_since;    // `elapsed` when this percent started, if we saw that
};

// A K2 counts down from the slicer's estimate, and only once that is used up it looks at how far
// the print really is. A slow print then goes from "40 min left" to hours. This looks at the real
// pace all along, and leans on the slicer's estimate only in the first half.
double creality_seconds_left(const CrealityPace& pace);

class CrealityTelemetry
{
public:
    // True when the message held anything we use.
    bool          merge(const std::string& message, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    void          clear();
    bool          has_state() const { return number("state").has_value(); }
    int           slot_updates() const { return m_slot_updates; }
    bool          hides_cfs() const; // reports a CFS but never listed its slots
    bool          silent_about_cfs() const; // didn't even say whether there is one
    bool          lost_power() const; // it is asking whether to carry on with the print a power cut stopped
    bool          lacks_webrtc() const; // K1 era camera
    bool          silent_mode() const;
    // Whether the printer shows that it did what the button asked for.
    bool          has_done(JobAction action, bool after_power_loss) const;
    PrinterStatus status() const;

private:
    std::optional<double> number(const std::string& field) const;
    std::string           text(const std::string& field) const;
    std::vector<Setting>  settings(PrinterState state) const;
    std::string           error_identity() const; // empty without an error

    std::map<std::string, std::string> m_fields;
    std::vector<FilamentSlot>          m_slots;
    int                                m_slot_updates = 0;
    std::optional<double>              m_percent_since; // printJobTime when the last percent was reached
    // An error that was there before the print began, or for a while during it, isn't why the printer pauses now.
    bool                                                 m_error_is_old = false;
    std::optional<std::chrono::steady_clock::time_point> m_printing_with_error_since;
};

// Slots keep the box and slot ids exactly as the printer numbers them, because the start command needs them back.
std::vector<FilamentSlot> parse_creality_boxes(const nlohmann::json& boxes_info);
// The same from Moonraker's "box" object, for when the printer's own port doesn't answer.
std::vector<FilamentSlot> parse_creality_moonraker_boxes(const std::string& body);

// The name the printer will really store the file under.
std::string creality_file_name(const std::string& name);
// "T1A" to "T1D" for the first four filaments, then "T2A" and on.
std::string creality_tool_id(int filament_index);
// The extended_info CrealityPrint::upload() turns into the start commands.
std::map<std::string, std::string> creality_start_options(const std::vector<SlotAssignment>& assignments, bool level_bed);
// The printer says nothing when a mapping is wrong, it just prints from the spool holder. So it is checked here.
Result      check_creality_mapping(const std::vector<SlotAssignment>& assignments, const std::vector<FilamentSlot>& slots);
// Whether silence about the slots has to stop a start. A K1 without a CFS may never answer that question, so it
// only does for a printer that should know, or a plate that can't come from the spool holder anyway.
bool        creality_must_know_slots(const std::string& model, int used_filaments);
std::string creality_control_command(JobAction action, bool lost_power);
std::string creality_light_command(bool on);
// The messages Creality Print sends for it, in order. silent = the printer is in its quiet mode, which ignores a new speed.
std::vector<std::string> creality_setting_commands(SettingKind kind, double value, bool silent);
std::string creality_spool_command(const SpoolEdit& edit, const SpoolType& type);

// Makes a browser's WebRTC offer one the printer can use: only the H264 codec, and a real address
// where the browser hid ours behind a "<random>.local" name.
std::string prepare_creality_offer(const std::string& offer_sdp, const std::string& lan_address);
std::string encode_creality_offer(const std::string& offer_sdp);
Result      decode_creality_answer(const std::string& body, std::string& answer_sdp);

struct CrealityPorts
{
    int http      = 80;
    int websocket = 9999;
    int moonraker = 7125;
    int camera    = 8000;
};

// A K2 (with or without CFS) over the protocol Creality Print uses: one websocket that stays open for status,
// slots and buttons, HTTP for the file. Moonraker answers for the status when the websocket doesn't.
class CrealityLink : public PrinterLink
{
public:
    explicit CrealityLink(const PrinterRecord& record, CrealityPorts ports = {}, HostLookup lookup = HostLookup(discover_creality));
    ~CrealityLink() override;

    PrinterStatus poll() override;
    bool          wants_3mf() const override { return false; }
    Result        control(JobAction action) override;
    Result        set_light(bool on) override;
    Result        adjust(SettingKind kind, int index, double value) override;
    Result        set_spool(const SpoolEdit& edit) override;
    Result        send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled) override;
    CameraInfo    camera() const override;
    Result        camera_answer(const std::string& offer_sdp, std::string& answer_sdp, const std::atomic<bool>& cancelled) override;
    void          stop() override { m_stopping = true; }

private:
    class Socket;

    bool          connect();
    void          disconnect();
    // Brings m_telemetry up to date. False when the websocket can't tell us anything right now.
    bool          refresh(bool want_slots);
    PrinterStatus read_status(bool want_slots);
    // Reads /info and compares the MAC. True when another printer has the address now.
    bool          is_other_printer();
    void          move_to(const std::string& host);
    std::string   host() const;

    bool          lists_cfs_for(const SendRequest& request) const;
    // Everything that has to hold before a start command goes out. Only worth asking right after read_status(true).
    Result        check_start(const SendRequest& request, const std::string& name, const PrinterStatus& status) const;
    // check_start(), with a few more looks when the printer doesn't answer. status is what it said last.
    Result        wait_until_ready(const SendRequest& request, const std::string& name, const std::atomic<bool>& cancelled, PrinterStatus& status);
    Result        upload(const SendRequest& request, const std::string& name, const Progress& progress, const std::atomic<bool>& cancelled);
    Result        start_print(const SendRequest& request, const std::string& name, const std::atomic<bool>& cancelled, bool& start_sent);

    std::atomic<bool>                     m_stopping{false}; // m_moonraker keeps a reference to it
    CrealityPorts                         m_ports;
    HostLookup                            m_lookup;
    std::string                           m_mac;   // from the saved printer, or else the first one seen
    std::string                           m_model; // as /info spells it, "F021"
    std::optional<MoonrakerClient>        m_moonraker; // made again when the address changes
    CrealityTelemetry                     m_telemetry;
    std::unique_ptr<Socket>               m_socket;
    std::chrono::steady_clock::time_point m_next_connect{};
    std::chrono::steady_clock::time_point m_next_slots{};
    bool                                  m_slots_fresh = false; // the last read_status(true) got its answer about the slots

    // The camera calls come from other threads, so these are shared. The rest belongs to the worker.
    mutable std::mutex m_host_mutex;
    std::string        m_host;
    std::atomic<bool>  m_mjpeg_camera{false};
    std::atomic<bool>  m_other_printer{false};
};

} // namespace Slic3r::Fleet
