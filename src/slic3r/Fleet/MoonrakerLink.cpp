#include "MoonrakerLink.hpp"

#include "libslic3r/LocalesUtils.hpp"
#include "slic3r/Utils/Http.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <exception>
#include <string_view>
#include <thread>
#include <utility>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r::Fleet {

using json  = nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int         MOONRAKER_PORT        = 7125;
constexpr long        CONNECT_SECONDS       = 3;
constexpr long        QUERY_SECONDS         = 6;
constexpr long        COMMAND_SECONDS       = 30; // pause and cancel answer only after their macro has run
constexpr long        UPLOAD_SECONDS        = 2 * 60 * 60;
constexpr std::size_t MAX_REPLY_BYTES       = 512 * 1024;
constexpr auto        UPLOAD_PATIENCE       = std::chrono::seconds(60);
constexpr auto        START_LIMIT           = std::chrono::seconds(60);
constexpr auto        START_POLL_INTERVAL   = std::chrono::seconds(1);
constexpr auto        STOP_CHECK_INTERVAL   = std::chrono::milliseconds(100);
constexpr auto        CAMERA_CHECK_INTERVAL = std::chrono::minutes(5);
constexpr double      MIN_PROGRESS_FOR_ETA  = 0.01; // before that the guess is off by hours
constexpr double      MAX_ETA_SECONDS       = 60.0 * 24 * 3600;
constexpr double      MAX_LAYERS            = 1e6;
constexpr const char* EXTRUDERS[]           = {"extruder", "extruder1", "extruder2", "extruder3"};

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool starts_with(const std::string& text, const char* prefix) { return text.rfind(prefix, 0) == 0; }

// "http://host:80/x" -> "host:80"
std::string host_and_port(const std::string& host)
{
    const std::size_t scheme = host.find("://");
    const std::size_t begin  = scheme == std::string::npos ? 0 : scheme + 3;
    const std::size_t end    = std::min(host.find_first_of("/?#", begin), host.size());
    std::string       out    = host.substr(begin, end - begin);
    out.erase(std::remove_if(out.begin(), out.end(), [](unsigned char c) { return std::isspace(c) != 0; }), out.end());
    return out;
}

std::string scheme_of(const std::string& host) { return starts_with(lower(host), "https://") ? "https://" : "http://"; }

std::optional<Temperature> heater(const json& object)
{
    const auto current = json_number(object, "temperature");
    if (!current)
        return std::nullopt;
    return Temperature{*current, json_number(object, "target").value_or(0)};
}

int layer_count(const json& info, const char* key)
{
    return static_cast<int>(std::clamp(json_number(info, key).value_or(0), 0.0, MAX_LAYERS));
}

PrinterState state_from_print_stats(const std::string& state)
{
    if (state == "standby" || state == "cancelled")
        return PrinterState::Idle;
    if (state == "printing")
        return PrinterState::Printing;
    if (state == "paused")
        return PrinterState::Paused;
    if (state == "complete")
        return PrinterState::Finished;
    if (state == "error")
        return PrinterState::Error;
    return PrinterState::Busy;
}

const char* command_path(JobAction action)
{
    switch (action) {
    case JobAction::Pause: return "/printer/print/pause";
    case JobAction::Resume: return "/printer/print/resume";
    default: return "/printer/print/cancel";
    }
}

const char* command_failed_text(JobAction action)
{
    switch (action) {
    case JobAction::Pause: return "The print couldn't be paused.";
    case JobAction::Resume: return "The print couldn't be resumed.";
    default: return "The print couldn't be cancelled.";
    }
}

PrinterState state_after(JobAction action)
{
    switch (action) {
    case JobAction::Pause: return PrinterState::Paused;
    case JobAction::Resume: return PrinterState::Printing;
    default: return PrinterState::Idle;
    }
}

std::string explain_refusal(const HttpReply& reply, const std::string& what)
{
    if (reply.status == 0)
        return what + " The printer didn't answer.";
    const std::string why = moonraker_error_text(reply.body);
    if (!why.empty())
        return what + " " + why;
    if (reply.status == 401 || reply.status == 403)
        return what + " Check the API key.";
    return what + " HTTP error " + std::to_string(reply.status) + ".";
}

void keep_reply(Http& http, HttpReply& reply)
{
    http.size_limit(MAX_REPLY_BYTES)
        .on_complete([&reply](std::string body, unsigned status) {
            reply.status = status;
            reply.body   = std::move(body);
        })
        .on_error([&reply](std::string body, std::string, unsigned status) {
            reply.status = status;
            reply.body   = std::move(body);
        });
}

} // namespace

std::optional<double> json_number(const json& object, const char* key)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end())
        return std::nullopt;
    if (it->is_number())
        return it->get<double>();
    if (!it->is_string())
        return std::nullopt;
    const std::string& text  = it->get_ref<const std::string&>();
    char*              end   = nullptr;
    const double       value = strtod_decimal_point(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(value))
        return std::nullopt;
    return value;
}

std::string json_text(const json& object, const char* key)
{
    if (!object.is_object())
        return {};
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

const json& json_child(const json& object, const char* key)
{
    static const json empty = json::object();
    if (!object.is_object())
        return empty;
    const auto it = object.find(key);
    return it != object.end() && it->is_object() ? *it : empty;
}

std::string plain_host(const std::string& host)
{
    const std::string authority = host_and_port(host);
    return authority.substr(0, authority.find(':'));
}

std::string file_name_only(const std::string& path)
{
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool same_job_name(const std::string& a, const std::string& b)
{
    const auto stripped = [](const std::string& path) {
        const std::string_view dropped = " _:*?\"'<>|#&=+";
        std::string            name    = file_name_only(path);
        name.erase(std::remove_if(name.begin(), name.end(), [dropped](char c) { return dropped.find(c) != std::string_view::npos; }),
                   name.end());
        return name;
    };
    const std::string left = stripped(a);
    return !left.empty() && left == stripped(b);
}

std::string moonraker_base_url(const std::string& host, int default_port)
{
    const std::string scheme    = scheme_of(host);
    std::string       authority = host_and_port(host);
    // https without a port is a reverse proxy, and those sit on the standard one.
    if (authority.find(':') == std::string::npos && scheme == "http://")
        authority += ":" + std::to_string(default_port);
    return scheme + authority;
}

std::string moonraker_web_root(const std::string& host)
{
    std::string       authority = host_and_port(host);
    const std::string api_port  = ":" + std::to_string(MOONRAKER_PORT);
    if (authority.size() > api_port.size() && authority.compare(authority.size() - api_port.size(), api_port.size(), api_port) == 0)
        authority.resize(authority.size() - api_port.size());
    return scheme_of(host) + authority;
}

std::string moonraker_status_path()
{
    std::string path = "/printer/objects/query?webhooks=state,state_message&print_stats&virtual_sdcard=progress"
                       "&display_status=progress&heater_bed=temperature,target";
    // Klipper answers an object it doesn't have with an empty one, so asking for spare nozzles is harmless.
    for (const char* extruder : EXTRUDERS)
        path += std::string("&") + extruder + "=temperature,target";
    return path;
}

std::string moonraker_error_text(const std::string& body)
{
    const json  reply = json::parse(body, nullptr, false);
    std::string text  = json_text(json_child(reply, "error"), "message");
    return text.empty() ? json_text(reply, "message") : text;
}

PrinterStatus parse_moonraker_status(const std::string& body)
{
    PrinterStatus status;
    const json    reply   = json::parse(body, nullptr, false);
    const json&   objects = json_child(json_child(reply, "result"), "status");

    for (const char* extruder : EXTRUDERS)
        if (const auto nozzle = heater(json_child(objects, extruder)))
            status.nozzles.push_back(*nozzle);
    status.bed = heater(json_child(objects, "heater_bed")).value_or(Temperature{});

    const json&       webhooks = json_child(objects, "webhooks");
    const std::string klipper  = json_text(webhooks, "state");
    if (klipper == "startup") {
        status.state   = PrinterState::Busy;
        status.message = "Klipper is still starting.";
        return status;
    }
    if (!klipper.empty() && klipper != "ready") {
        status.state   = PrinterState::Error;
        status.message = json_text(webhooks, "state_message");
        if (status.message.empty())
            status.message = "Klipper stopped. Restart the firmware on the printer.";
        return status;
    }

    const json&       stats = json_child(objects, "print_stats");
    const std::string state = json_text(stats, "state");
    status.state            = state_from_print_stats(state);
    if (status.state == PrinterState::Busy)
        status.message = state.empty() ? "The printer didn't say what it is doing." : "The printer says \"" + state + "\".";
    if (status.state == PrinterState::Error) {
        const std::string why = json_text(stats, "message");
        status.message        = "The last print stopped with an error" + (why.empty() ? std::string(".") : ": " + why);
        // Klipper keeps saying "error" until the next print starts, although it takes one. Real faults show in webhooks.
        if (klipper == "ready") {
            status.state             = PrinterState::Idle;
            status.last_print_failed = true;
        }
    } else if (klipper.empty() && can_start_job(status.state)) {
        status.state   = PrinterState::Busy;
        status.message = "Klipper didn't say whether it is ready.";
    }
    if (status.state != PrinterState::Idle || status.last_print_failed)
        status.job_name = file_name_only(json_text(stats, "filename"));

    double progress = json_number(json_child(objects, "virtual_sdcard"), "progress").value_or(0);
    if (progress <= 0)
        progress = json_number(json_child(objects, "display_status"), "progress").value_or(0);
    if (status.state == PrinterState::Finished)
        progress = 1;
    if (status.state == PrinterState::Idle)
        progress = 0; // a cancelled job leaves its old value behind
    status.progress = std::clamp(progress, 0.0, 1.0);

    // Null unless the slicer wrote SET_PRINT_STATS_INFO into the G-code.
    const json& info    = json_child(stats, "info");
    status.layer        = layer_count(info, "current_layer");
    status.total_layers = layer_count(info, "total_layer");

    const double printed = json_number(stats, "print_duration").value_or(0);
    const bool   running = status.state == PrinterState::Printing || status.state == PrinterState::Paused;
    if (running && printed > 0 && status.progress >= MIN_PROGRESS_FOR_ETA)
        status.seconds_left = static_cast<int>(std::min(printed * (1 - status.progress) / status.progress, MAX_ETA_SECONDS));
    return status;
}

PrinterStatus moonraker_status_from(const HttpReply& reply)
{
    if (reply.ok())
        return parse_moonraker_status(reply.body);

    PrinterStatus status;
    if (reply.status == 0) {
        status.message = "No answer. Check that the printer is on and its address is right. "
                         "If Moonraker is on another port, add it to the address, like 192.168.1.20:80.";
    } else if (reply.status == 401 || reply.status == 403) {
        status.state   = PrinterState::NeedsAuth;
        status.message = "The printer wants an API key. Copy it from the printer's web page and add it here.";
    } else {
        // Moonraker itself answered, so it is Klipper that is down, not the printer that is off.
        const std::string why = moonraker_error_text(reply.body);
        status.state          = PrinterState::Error;
        status.message        = why.empty() ? std::string("Klipper isn't ready.") : "Klipper isn't ready: " + why;
    }
    return status;
}

std::string find_mjpeg_webcam(const std::string& body, const std::string& web_root)
{
    const json  reply   = json::parse(body, nullptr, false);
    const json& result  = json_child(reply, "result");
    const auto  webcams = result.find("webcams");
    if (webcams == result.end() || !webcams->is_array())
        return {};
    for (const json& webcam : *webcams) {
        if (!webcam.is_object())
            continue;
        const auto enabled = webcam.find("enabled");
        if (enabled != webcam.end() && enabled->is_boolean() && !enabled->get<bool>())
            continue;
        // "mjpegstreamer", "mjpegstreamer-adaptive" and "uv4l-mjpeg" are plain MJPEG; the rest need their own player.
        if (lower(json_text(webcam, "service")).find("mjpeg") == std::string::npos)
            continue;
        const std::string url     = json_text(webcam, "stream_url");
        const std::string lowered = lower(url);
        if (url.empty())
            continue;
        if (starts_with(lowered, "http://") || starts_with(lowered, "https://"))
            return url;
        if (url.find("://") != std::string::npos)
            continue;
        return web_root + (url.front() == '/' ? "" : "/") + url;
    }
    return {};
}

std::string uploaded_gcode_path(const std::string& body, const std::string& fallback)
{
    // The upload answers with a bare object. Looks under "result" too, where every other call puts its answer.
    const json  reply = json::parse(body, nullptr, false);
    std::string path  = json_text(json_child(reply, "item"), "path");
    if (path.empty())
        path = json_text(json_child(json_child(reply, "result"), "item"), "path");
    return path.empty() ? fallback : path;
}

bool UploadWatch::stalled(std::size_t bytes_sent)
{
    const auto now = Clock::now();
    if (bytes_sent != m_bytes_sent) {
        m_bytes_sent = bytes_sent;
        m_last_move  = now;
    }
    return now - m_last_move > m_patience;
}

StartCheck check_started(const PrinterStatus& before, const PrinterStatus& now, const std::string& job_name)
{
    const bool ours = same_job_name(now.job_name, job_name);
    // It broke off before we ever saw it run. With an older failure still showing we can't tell the two apart: a K2 can
    // send the new file name before the new state.
    if (now.last_print_failed && ours && !before.last_print_failed)
        return StartCheck::Refused;
    switch (now.state) {
    case PrinterState::Preparing:
    case PrinterState::Printing:
    case PrinterState::Paused: return ours ? StartCheck::Taken : StartCheck::Waiting;
    case PrinterState::Finished:
        // A tiny job can be over between two looks. One that was already finished before doesn't count.
        return ours && before.state != PrinterState::Finished ? StartCheck::Taken : StartCheck::Waiting;
    case PrinterState::Error: return StartCheck::Refused;
    default: return StartCheck::Waiting;
    }
}

Result wait_until_started(const std::function<PrinterStatus()>& read_status, const PrinterStatus& before, const std::string& job_name,
                          std::chrono::milliseconds limit, const std::atomic<bool>& cancelled, const std::atomic<bool>& stopping)
{
    const auto deadline = Clock::now() + limit;
    for (;;) {
        const PrinterStatus now = read_status();
        const StartCheck    check = check_started(before, now, job_name);
        if (check == StartCheck::Taken)
            return Result::success();
        if (check == StartCheck::Refused)
            return Result::failure_after_start("The file is on the printer, but it stopped with an error. " +
                                               (now.message.empty() ? std::string("Check its screen.") : now.message));

        const auto next_look = Clock::now() + START_POLL_INTERVAL;
        while (Clock::now() < next_look) {
            if (cancelled || stopping)
                return Result::failure_after_start("Stopped waiting. The start command was already sent, so the printer may still begin.");
            if (Clock::now() >= deadline)
                return Result::failure_after_start("The file is on the printer, but it hasn't started. Check its screen before sending it again.");
            std::this_thread::sleep_for(STOP_CHECK_INTERVAL);
        }
    }
}

Result check_ready_for(const PrinterStatus& status, const std::string& job_name, bool start)
{
    if (status.state == PrinterState::Offline || status.state == PrinterState::NeedsAuth)
        return Result::failure(status.message.empty() ? "The printer can't be reached." : status.message);
    if (start && status.state == PrinterState::Error)
        return Result::failure("The printer has an error. Clear it on its screen first. " + status.message);
    if (start && !can_start_job(status.state))
        return Result::failure("The printer is busy, so the job wasn't started. " + status.message);
    // Some firmware happily overwrites the file it is reading from.
    if (is_job_active(status.state) && same_job_name(status.job_name, job_name))
        return Result::failure("The printer is printing a file with this name right now. Rename the job first.");
    return Result::success();
}

MoonrakerClient::MoonrakerClient(std::string base_url, std::string api_key, const std::atomic<bool>& stopping)
    : m_base_url(std::move(base_url)), m_api_key(std::move(api_key)), m_stopping(stopping)
{}

HttpReply MoonrakerClient::get(const std::string& path) const
{
    HttpReply reply;
    Http      http = Http::get(m_base_url + path);
    if (!m_api_key.empty())
        http.header("X-Api-Key", m_api_key);
    keep_reply(http, reply);
    http.timeout_connect(CONNECT_SECONDS)
        .timeout_max(QUERY_SECONDS)
        .on_progress([this](Http::Progress, bool& cancel) { cancel = cancel || m_stopping; })
        .perform_sync();
    return reply;
}

HttpReply MoonrakerClient::post(const std::string& path, const std::string& json_body) const
{
    HttpReply reply;
    Http      http = Http::post(m_base_url + path);
    if (!m_api_key.empty())
        http.header("X-Api-Key", m_api_key);
    if (!json_body.empty())
        http.header("Content-Type", "application/json").set_post_body(json_body);
    keep_reply(http, reply);
    http.timeout_connect(CONNECT_SECONDS)
        .timeout_max(COMMAND_SECONDS)
        .on_progress([this](Http::Progress, bool& cancel) { cancel = cancel || m_stopping; })
        .perform_sync();
    return reply;
}

PrinterStatus MoonrakerClient::status() const { return moonraker_status_from(get(moonraker_status_path())); }

Result MoonrakerClient::control(JobAction action) const
{
    const HttpReply reply = post(command_path(action), {});
    if (reply.ok())
        return Result::success();
    // A slow macro can outlive the request while the printer still does what it was told.
    if (reply.status == 0 && status().state == state_after(action))
        return Result::success();
    return Result::failure(explain_refusal(reply, command_failed_text(action)));
}

Result MoonrakerClient::start(const std::string& gcode_path) const
{
    const HttpReply reply = post("/printer/print/start", json{{"filename", gcode_path}}.dump());
    // No answer is not a no. The caller looks at what the printer does next.
    if (reply.ok() || reply.status == 0)
        return Result::success();
    return Result::failure(explain_refusal(reply, "The file is on the printer, but it wouldn't start."));
}

Result MoonrakerClient::upload(const SendRequest& request, const PrinterLink::Progress& progress, const std::atomic<bool>& cancelled,
                               std::string& stored_path) const
{
    HttpReply   reply;
    UploadWatch watch(UPLOAD_PATIENCE);
    bool        stalled = false;

    Http http = Http::post(m_base_url + "/server/files/upload");
    if (!m_api_key.empty())
        http.header("X-Api-Key", m_api_key);
    keep_reply(http, reply);
    http.timeout_connect(CONNECT_SECONDS)
        .timeout_max(UPLOAD_SECONDS)
        .form_add("root", "gcodes")
        .form_add("print", "false") // started separately, so a refusal comes with its reason
        .form_add_file("file", boost::filesystem::path(request.file_path), request.remote_name)
        .on_progress([&](Http::Progress now, bool& cancel) {
            if (cancel)
                return; // the last call after an abort, its numbers are all zero
            if (now.ultotal > 0 && progress)
                progress(static_cast<double>(now.ulnow) / static_cast<double>(now.ultotal));
            stalled = watch.stalled(now.ulnow);
            cancel  = stalled || cancelled || m_stopping;
        })
        .perform_sync();

    if (reply.ok()) {
        stored_path = uploaded_gcode_path(reply.body, request.remote_name);
        return Result::success();
    }
    if (cancelled || m_stopping)
        return Result::failure("Upload cancelled.");
    if (stalled)
        return Result::failure("The upload got stuck. Check the printer's Wi-Fi and try again.");
    return Result::failure(explain_refusal(reply, "The file couldn't be uploaded."));
}

MoonrakerLink::MoonrakerLink(const PrinterRecord& record)
    : m_client(moonraker_base_url(record.host, MOONRAKER_PORT), record.access_code, m_stopping), m_web_root(moonraker_web_root(record.host))
{}

PrinterStatus MoonrakerLink::poll()
{
    try {
        PrinterStatus status = m_client.status();
        if (status.state != PrinterState::Offline && status.state != PrinterState::NeedsAuth)
            refresh_camera();
        return status;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: reading a Moonraker printer failed: " << e.what();
        PrinterStatus status;
        status.message = "The printer's status couldn't be read.";
        return status;
    }
}

void MoonrakerLink::refresh_camera()
{
    if (Clock::now() < m_next_camera_check)
        return;
    m_next_camera_check   = Clock::now() + CAMERA_CHECK_INTERVAL;
    const HttpReply reply = m_client.get("/server/webcams/list");
    if (!reply.ok())
        return;
    CameraInfo camera;
    camera.url = find_mjpeg_webcam(reply.body, m_web_root);
    if (!camera.url.empty())
        camera.kind = CameraKind::Mjpeg;
    std::lock_guard<std::mutex> lock(m_camera_mutex);
    m_camera = std::move(camera);
}

CameraInfo MoonrakerLink::camera() const
{
    std::lock_guard<std::mutex> lock(m_camera_mutex);
    return m_camera;
}

Result MoonrakerLink::control(JobAction action)
{
    try {
        return m_client.control(action);
    } catch (const std::exception& e) {
        return Result::failure(std::string("The command couldn't be sent: ") + e.what());
    }
}

Result MoonrakerLink::send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled)
{
    bool start_sent = false;
    try {
        boost::system::error_code ec;
        if (!boost::filesystem::is_regular_file(boost::filesystem::path(request.file_path), ec))
            return Result::failure("The sliced file is gone. Slice it again.");

        Result ready = check_ready_for(m_client.status(), request.remote_name, request.start);
        if (!ready.ok)
            return ready;

        std::string  stored_path;
        const Result uploaded = m_client.upload(request, progress, cancelled, stored_path);
        if (!uploaded.ok || !request.start)
            return uploaded;

        // The upload can take minutes, long enough for someone to start a print at the machine.
        const PrinterStatus before = m_client.status();
        ready = check_ready_for(before, request.remote_name, true);
        if (!ready.ok)
            return ready;
        if (cancelled || m_stopping)
            return Result::failure("Cancelled. The file is on the printer but wasn't started.");
        start_sent           = true;
        const Result started = m_client.start(stored_path);
        if (!started.ok)
            return started; // it said no, so nothing is going to begin
        return wait_until_started([this] { return m_client.status(); }, before, stored_path, START_LIMIT, cancelled, m_stopping);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: sending to a Moonraker printer failed: " << e.what();
        return start_sent ? Result::failure_after_start(START_INTERRUPTED_MESSAGE) :
                            Result::failure(std::string("The job couldn't be sent: ") + e.what());
    }
}

std::unique_ptr<PrinterLink> make_moonraker_link(const PrinterRecord& record) { return std::make_unique<MoonrakerLink>(record); }

} // namespace Slic3r::Fleet
