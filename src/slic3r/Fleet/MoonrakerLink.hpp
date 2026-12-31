#pragma once

#include "PrinterLink.hpp"

#include <nlohmann/json_fwd.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace Slic3r::Fleet {

// Reading what a printer sent. None of these throw: a firmware update that changes a field
// must cost us that field, not the connection.

// Creality sends some numbers as text ("25.000000"), so both count. Empty when it is neither.
std::optional<double> json_number(const nlohmann::json& object, const char* key);
std::string           json_text(const nlohmann::json& object, const char* key);
// The object under key, or an empty one when it is missing or something else.
const nlohmann::json& json_child(const nlohmann::json& object, const char* key);

std::string plain_host(const std::string& host); // "http://10.0.0.5:80/" -> "10.0.0.5"
std::string file_name_only(const std::string& path);
// Firmware drops or swaps some characters when it stores a file, so names are compared without them.
bool        same_job_name(const std::string& a, const std::string& b);

struct HttpReply
{
    unsigned    status = 0; // 0 = never got an answer
    std::string body;

    bool ok() const { return status >= 200 && status < 300; }
};

std::string   moonraker_base_url(const std::string& host, int default_port);
std::string   moonraker_web_root(const std::string& host); // where Mainsail/Fluidd live, webcam paths are relative to it
std::string   moonraker_status_path();
std::string   moonraker_error_text(const std::string& body); // empty when the body explains nothing
PrinterStatus parse_moonraker_status(const std::string& body);
PrinterStatus moonraker_status_from(const HttpReply& reply);
// The first enabled MJPEG webcam of a /server/webcams/list reply, empty when there is none.
std::string   find_mjpeg_webcam(const std::string& body, const std::string& web_root);
std::string   uploaded_gcode_path(const std::string& body, const std::string& fallback);

// The calls Fleet needs from Moonraker. Creality's K2 has one too, next to its own protocol.
class MoonrakerClient
{
public:
    // stopping is watched while a request runs and has to outlive the client.
    MoonrakerClient(std::string base_url, std::string api_key, const std::atomic<bool>& stopping);

    HttpReply     get(const std::string& path) const;
    HttpReply     post(const std::string& path, const std::string& json_body) const;
    PrinterStatus status() const;
    Result        control(JobAction action) const;
    Result        start(const std::string& gcode_path) const;
    // stored_path is the name Moonraker gave it, which is the one to start.
    Result        upload(const SendRequest& request, const PrinterLink::Progress& progress, const std::atomic<bool>& cancelled,
                         std::string& stored_path) const;

private:
    std::string              m_base_url;
    std::string              m_api_key;
    const std::atomic<bool>& m_stopping;
};

// Notices an upload that stopped moving. A total time limit can't do that: a big file over weak Wi-Fi is slow but fine.
class UploadWatch
{
public:
    explicit UploadWatch(std::chrono::milliseconds patience) : m_patience(patience) {}

    bool stalled(std::size_t bytes_sent);

private:
    std::chrono::milliseconds             m_patience;
    std::size_t                           m_bytes_sent = 0;
    std::chrono::steady_clock::time_point m_last_move  = std::chrono::steady_clock::now();
};

// For when something broke between the start command and seeing the printer react to it.
inline constexpr const char* START_INTERRUPTED_MESSAGE =
    "The connection failed while the print was being started. Check the printer's screen, it may still begin.";

enum class StartCheck { Waiting, Taken, Refused };

// Compares what the printer says now with what it said before we asked it to print job_name.
StartCheck check_started(const PrinterStatus& before, const PrinterStatus& now, const std::string& job_name);

// Reads the status until the printer takes the job, refuses it, or the time is up.
Result wait_until_started(const std::function<PrinterStatus()>& read_status, const PrinterStatus& before, const std::string& job_name,
                          std::chrono::milliseconds limit, const std::atomic<bool>& cancelled, const std::atomic<bool>& stopping);

// Why a job can't go to a printer in this state, or success.
Result check_ready_for(const PrinterStatus& status, const std::string& job_name, bool start);

// Any Klipper printer with Moonraker: Voron, Sovol, rooted Creality and so on.
class MoonrakerLink : public PrinterLink
{
public:
    explicit MoonrakerLink(const PrinterRecord& record);

    PrinterStatus poll() override;
    bool          wants_3mf() const override { return false; }
    Result        control(JobAction action) override;
    Result        send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled) override;
    CameraInfo    camera() const override;
    void          stop() override { m_stopping = true; }

private:
    void refresh_camera();

    std::atomic<bool>                     m_stopping{false}; // m_client keeps a reference to it
    MoonrakerClient                       m_client;
    std::string                           m_web_root;
    std::chrono::steady_clock::time_point m_next_camera_check{};
    mutable std::mutex                    m_camera_mutex; // camera() is called from the UI side
    CameraInfo                            m_camera;
};

} // namespace Slic3r::Fleet
