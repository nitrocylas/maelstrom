#pragma once

#include "FleetSlicer.hpp"
#include "PrinterLink.hpp"
#include "SpoolEdit.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Bambu printers over the LAN without Bambu's network plugin: MQTT for status and commands, FTPS for
// the file, and the camera: a small JPEG stream on the P1 and A1, video on the H2. Nothing outside the Bambu and MQTT files
// knows about it, so dropping them later means deleting those files and their two factory lines.
namespace Slic3r::Fleet {

// The printer's answer to one of our commands.
struct BambuReply
{
    std::string command;
    std::string sequence_id;
    std::string reason;
    bool        refused = false;
    bool        needs_developer_mode = false;
    std::vector<int> nozzle_mapping; // only for bambu_nozzle_request(), see there
};

// Puts the printer's status together. A P1 sends everything once and from then on only what changed,
// so every message is merged into what we already have. Only the fields we show are kept.
class BambuReport
{
public:
    enum class Kind {
        Ignored,
        Update, // part of the status
        Full,   // the whole status
        Reply   // see reply()
    };

    Kind              apply(const std::string& payload);
    const BambuReply& reply() const { return m_reply; }

    PrinterStatus status() const;
    std::uint32_t print_error() const;
    bool          has_new_error(std::uint32_t before) const; // since a start, `before` is what it said until then
    bool          developer_mode_warning() const; // the printer complains about unsigned commands
    bool          has_hotend_rack() const;        // the H2C, which wants to know the hotend of every colour

    // True once the printer works on our job and not on some older one.
    bool runs_job(int job_id, const std::string& job_name) const;

private:
    void                      merge(const nlohmann::json& update);
    std::vector<FilamentSlot> slots() const;
    std::vector<Setting>      settings(const PrinterStatus& status) const;
    void                      merge_device(const nlohmann::json& device);
    bool                      has_two_heads() const;

    nlohmann::json m_print = nlohmann::json::object();
    BambuReply     m_reply;
    bool           m_job_broke_off = false; // the printer forgets its error once that is confirmed on the screen, this doesn't
};

// Refuses pairings the printer can't do, before anything is uploaded.
Result check_bambu_assignments(const SendRequest& request);

// Compares the picked slots with what is in them now, and with the head they feed now. Not with the filament: a mismatch
// he chose himself is fine.
Result check_bambu_slots(const std::vector<SlotAssignment>& assignments, const std::vector<FilamentSlot>& slots);

// Switches the chamber light.
nlohmann::json bambu_light_command(bool on, const std::string& sequence_id);

// Temperatures and fans go out as G-code, the speed as one of the printer's four levels. `head` is for a printer with
// two, see NozzleSides.hpp.
nlohmann::json bambu_setting_command(SettingKind kind, double value, const std::string& sequence_id, int head = -1);

// Tells the AMS, or the spool behind the printer, what is loaded.
nlohmann::json bambu_spool_command(const SpoolEdit& edit, const SpoolType& type, const std::string& sequence_id);

// Asks a printer with a rack which hotend each group of colours should get. It knows what was printed with them last.
nlohmann::json bambu_nozzle_request(const std::vector<NozzleGroup>& groups, const std::string& sequence_id);

// That request is answered per group, the start command wants a hotend per filament of the project. Empty when only the
// left hotend prints: Bambu Studio leaves the list out then. Nothing at all when a filament has no hotend.
std::optional<std::vector<int>> nozzles_by_filament(const std::vector<ProjectFilament>& filaments, const std::vector<int>& by_group);

// The project_file command. file_name is what the upload was called, job_id has to be new for every job. nozzle_mapping
// comes from nozzles_by_filament().
nlohmann::json bambu_start_command(const SendRequest& request, const std::string& file_name, int job_id, const std::string& sequence_id,
                                   const std::vector<int>& nozzle_mapping = {});

// One SSDP broadcast of a printer. sender is used when the packet doesn't hold a usable address.
std::optional<DiscoveredPrinter> parse_bambu_ssdp(const std::string& packet, const std::string& sender);

// The login packet of the P1/A1 camera.
std::string camera_login(const std::string& access_code);

// Cuts the camera stream into JPEGs. Holds one frame at most.
class CameraFrameReader
{
public:
    explicit CameraFrameReader(std::size_t max_frame) : m_max_frame(max_frame) {}

    // False when the stream makes no sense or a frame is over the limit. The connection has to be dropped then.
    bool feed(const char* data, std::size_t size, const PrinterLink::FrameFn& on_frame);

private:
    std::size_t m_max_frame;
    std::size_t m_expected = 0; // 0 = reading a header
    std::string m_header;
    std::string m_jpeg;
};

} // namespace Slic3r::Fleet
