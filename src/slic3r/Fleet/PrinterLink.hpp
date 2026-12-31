#pragma once

#include "FleetTypes.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

struct SendRequest
{
    std::string                 file_path;   // .gcode or .gcode.3mf, see PrinterLink::wants_3mf()
    std::string                 remote_name; // no path, already safe to use as a file name
    int                         plate = 1;   // 1-based
    bool                        start = false;
    bool                        level_bed = true;
    int                         project_filament_count = 0;
    int                         used_filament_count = 0; // on this plate, 0 = not told. Says how much is at stake when assignments is empty
    std::vector<SlotAssignment> assignments;
};

struct Result
{
    bool        ok = true;
    std::string error; // UTF-8, written for the user
    bool        start_sent = false; // failed or cancelled after the start went out, so the printer may still begin

    static Result success() { return {}; }
    static Result failure(std::string why) { return {false, std::move(why)}; }
    static Result failure_after_start(std::string why) { return {false, std::move(why), true}; }
};

// A connection to one printer. The service gives each link its own worker thread and
// makes every call from there, except camera calls and stop(), which come from others.
// Every network call needs a timeout: a printer that got unplugged must not hang a worker.
class PrinterLink
{
public:
    using Progress = std::function<void(double)>;                    // 0..1 of the upload
    using FrameFn  = std::function<void(const std::string& jpeg)>;   // raw bytes

    virtual ~PrinterLink() = default;

    virtual PrinterStatus poll() = 0; // blocking, never throws; offline is a status
    virtual bool          wants_3mf() const = 0;
    virtual bool          can_control() const { return true; }
    virtual Result        control(JobAction action) = 0;
    virtual Result        set_light(bool on) // only offered when PrinterStatus::light is set
    {
        (void) on;
        return Result::failure("This printer's light can't be switched from here.");
    }

    // What tapping "plate is clear" on the printer's screen does. Only offered when PrinterStatus::plate_waiting is set,
    // and only ever on the user's click: nothing in here can see whether the bed is really empty.
    virtual Result        confirm_plate_clear()
    {
        return Result::failure("This printer doesn't wait for its plate to be cleared.");
    }

    // Changes one of PrinterStatus::settings. ok means the printer reports the new value itself.
    virtual Result        adjust(SettingKind kind, int index, double value)
    {
        (void) kind; (void) index; (void) value;
        return Result::failure("That can't be changed from here for this printer.");
    }

    // Tells the printer what is in one of its slots. ok means the printer lists it like that itself.
    virtual Result        set_spool(const SpoolEdit& edit)
    {
        (void) edit;
        return Result::failure("The slots of this printer can't be changed from here.");
    }

    // Uploads and, if asked, starts. ok means the printer was seen taking the job,
    // not just that the bytes were sent: several of these printers say OK to anything.
    virtual Result        send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled) = 0;

    virtual CameraInfo    camera() const { return {}; }
    virtual Result        camera_answer(const std::string& offer_sdp, std::string& answer_sdp, const std::atomic<bool>& cancelled)
    {
        (void) offer_sdp; (void) answer_sdp; (void) cancelled;
        return Result::failure("This printer has no live camera link.");
    }
    virtual void          start_frames(FrameFn) {}
    virtual void          stop_frames() {}
    // One JPEG from a camera of that kind, empty when none came. Doesn't disturb whoever takes the frames.
    virtual std::string   single_frame(const std::atomic<bool>& cancelled)
    {
        (void) cancelled;
        return {};
    }

    virtual void          stop() {} // unblock anything that is waiting; the link is about to be destroyed
};

// Each brand lives in its own file and exposes just these.
std::unique_ptr<PrinterLink> make_creality_link(const PrinterRecord& record);
std::unique_ptr<PrinterLink> make_moonraker_link(const PrinterRecord& record);
std::unique_ptr<PrinterLink> make_flashforge_link(const PrinterRecord& record);
std::unique_ptr<PrinterLink> make_bambu_link(const PrinterRecord& record);
std::unique_ptr<PrinterLink> make_send_only_link(const PrinterRecord& record);
std::unique_ptr<PrinterLink> make_link(const PrinterRecord& record); // picks by record.kind

std::vector<DiscoveredPrinter> discover_creality(const std::atomic<bool>& cancelled);
std::vector<DiscoveredPrinter> discover_flashforge(const std::atomic<bool>& cancelled);
std::vector<DiscoveredPrinter> discover_bambu(const std::atomic<bool>& cancelled);

} // namespace Slic3r::Fleet
