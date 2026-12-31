#pragma once

#include "PrinterLink.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>

namespace Slic3r::Fleet {

// One /detail answer. The numeric code is kept because 1 (wrong check code) and -2 (LAN mode
// off) need the user, while everything else just needs time.
struct FlashforgeDetail
{
    bool          answered = false; // false: nobody there, or something that isn't a Flashforge
    int           code = 0;
    std::string   raw_state;        // the printer's own word; "pausing" and "pause" matter to control()
    std::string   camera_url;       // empty when it doesn't give a usable one
    PrinterStatus status;
};

FlashforgeDetail                 parse_flashforge_detail(const std::string& body);
std::optional<DiscoveredPrinter> parse_flashforge_discovery(const unsigned char* data, std::size_t size, const std::string& host);

// The /control payload that changes one setting. Both commands carry a whole set of values, so the ones that stay
// are filled in from what the printer reported just before.
nlohmann::json                   flashforge_setting_payload(const FlashforgeDetail& now, SettingKind kind, int index, double value);

// What /printGcode wants: toolId is the 0-based project filament, slotId the 1-based slot.
nlohmann::json                   flashforge_material_mappings(const std::vector<SlotAssignment>& assignments);

// Broadcast address of the subnet an adapter is on. Host byte order.
std::uint32_t                    flashforge_broadcast(std::uint32_t address, unsigned prefix_bits);

// Waits and the port are settable so the tests can run against a fake printer in milliseconds.
struct FlashforgeOptions
{
    using Discover = std::function<std::vector<DiscoveredPrinter>(const std::atomic<bool>&)>;

    unsigned short            port = 8898;
    Discover                  discover = discover_flashforge;
    std::chrono::milliseconds poll_interval{1000};
    std::chrono::milliseconds control_timeout{20000};
    std::chrono::milliseconds light_timeout{5000};
    std::chrono::milliseconds plate_timeout{8000};
    std::chrono::milliseconds setting_timeout{8000};
    std::chrono::milliseconds ready_timeout{120000}; // it unpacks the upload first
    std::chrono::milliseconds start_timeout{60000};
    std::chrono::milliseconds lookup_interval{30000}; // a printer that is switched off shouldn't cost a scan on every poll
};

// Creator 5 / Creator 5 Pro over the local HTTP API.
class FlashforgeLink : public PrinterLink
{
public:
    explicit FlashforgeLink(const PrinterRecord& record, FlashforgeOptions options = {});

    PrinterStatus poll() override;
    bool          wants_3mf() const override { return true; } // it ignores slot mappings for plain .gcode
    Result        control(JobAction action) override;
    Result        set_light(bool on) override;
    Result        confirm_plate_clear() override;
    Result        adjust(SettingKind kind, int index, double value) override;
    Result        set_spool(const SpoolEdit& edit) override;
    Result        send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled) override;
    CameraInfo    camera() const override;
    void          stop() override { m_stopping = true; }

private:
    using Clock = std::chrono::steady_clock;

    FlashforgeDetail fetch_detail();
    FlashforgeDetail read_detail(); // fetch_detail, plus looking the printer up again when it isn't where it was
    std::string      look_up_host();
    void             remember(const FlashforgeDetail& detail);
    void             open_camera();
    Result           upload(const SendRequest& request, const std::string& name, const Progress& progress, const std::atomic<bool>& cancelled);
    Result           start_print(const SendRequest& request, const std::string& name, const std::atomic<bool>& cancelled, bool& start_sent);
    bool             wait_a_moment(const std::atomic<bool>& cancelled) const; // false when it was cut short
    std::string      host() const;

    const std::string m_name;
    const std::string m_serial;
    const std::string m_check_code;
    FlashforgeOptions m_options;
    std::atomic<bool> m_stopping{false};

    // camera() comes from other threads, so these two are shared. The rest belongs to the worker.
    mutable std::mutex m_mutex;
    std::string        m_host;
    std::string        m_camera_url;

    bool                             m_online = false;
    std::optional<Clock::time_point> m_last_lookup;
    Clock::time_point                m_hold_until{};
    PrinterStatus                    m_refused;
};

} // namespace Slic3r::Fleet
