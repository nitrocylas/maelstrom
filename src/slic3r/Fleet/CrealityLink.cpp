#include "CrealityLink.hpp"
#include "PrinterErrors.hpp"
#include "PrinterSettings.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <iterator>
#include <set>
#include <sstream>
#include <string_view>
#include <thread>
#include <utility>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>
#include <wx/string.h>

#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/CrealityCfs.hpp"
#include "slic3r/Utils/CrealityHostDiscovery.hpp"
#include "slic3r/Utils/CrealityPrint.hpp"
#include "slic3r/Utils/Http.hpp"

namespace Slic3r::Fleet {

namespace net       = boost::asio;
namespace beast     = boost::beast;
namespace websocket = beast::websocket;
using tcp           = net::ip::tcp;
using udp           = net::ip::udp;
using json          = nlohmann::json;
using Clock         = std::chrono::steady_clock;

namespace {

constexpr auto        CONNECT_LIMIT       = std::chrono::seconds(4);
constexpr auto        RECONNECT_INTERVAL  = std::chrono::seconds(15);
constexpr auto        REPLY_LIMIT         = std::chrono::seconds(3);
constexpr auto        SLOTS_REPLY_LIMIT   = std::chrono::seconds(5);
constexpr auto        SETTLE_TIME         = std::chrono::milliseconds(200); // collects the rest of a burst of messages
constexpr auto        SLOTS_INTERVAL      = std::chrono::seconds(60);
constexpr auto        SILENCE_LIMIT       = std::chrono::seconds(20); // Creality Print gives up on a quiet printer after the same time
constexpr auto        PUMP_SLICE          = std::chrono::milliseconds(100);
constexpr auto        SETTING_LIMIT       = std::chrono::seconds(8);
constexpr auto        SETTING_ASK_PAUSE   = std::chrono::seconds(1);
constexpr auto        CONTROL_LIMIT       = std::chrono::seconds(12); // it may finish a move first. The page waits 20 s
constexpr auto        ERROR_OLD_AFTER     = std::chrono::seconds(60); // a new jam's number can come a message before the pause
constexpr double      STILL_HEATING       = 5; // degrees below the target
constexpr double      MIN_SPEED           = 10, MAX_SPEED = 300; // percent
constexpr double      MIN_FLOW            = 50, MAX_FLOW = 150;
constexpr auto        UPLOAD_PATIENCE     = std::chrono::seconds(60);
constexpr auto        START_LIMIT         = std::chrono::seconds(90);
constexpr int         START_LOOKS         = 3; // it can be slow to answer while it still writes the upload
constexpr auto        START_LOOK_PAUSE    = std::chrono::seconds(2);
constexpr auto        STOP_CHECK_INTERVAL = std::chrono::milliseconds(50);
constexpr long        INFO_CONNECT_SECONDS = 3;
constexpr long        INFO_SECONDS        = 5;
constexpr std::size_t MAX_INFO_BYTES      = 64 * 1024;
constexpr long        CAMERA_CONNECT_SECONDS = 5;
constexpr long        CAMERA_ANSWER_SECONDS  = 20;
constexpr std::size_t MAX_CAMERA_ANSWER   = 128 * 1024;
constexpr std::size_t MAX_MESSAGE_BYTES   = 2 * 1024 * 1024; // a printer full of files sends a list this big to everyone connected
constexpr std::size_t KEEP_BUFFER_BYTES   = 64 * 1024;
constexpr std::size_t MAX_UNSENT_MESSAGES = 32;
constexpr std::size_t MAX_BOXES           = 16;
constexpr std::size_t MAX_SLOTS_PER_BOX   = 16;
constexpr int         SLOTS_PER_CFS       = 4;
constexpr double      MATERIAL_RAN_OUT    = 1;      // "materialStatus"
constexpr const char* RUNOUT_ERROR        = "116"; // the number a Creality without a CFS uses for it
constexpr double      MAX_ETA_SECONDS     = 60.0 * 24 * 3600;
constexpr int         K1_CAMERA_PORT      = 8080;

// The box id Creality gives the spool holder. One of these in a mapping turns the whole job into a plain start.
constexpr int SPOOL_HOLDER_BOX = 0;

constexpr const char* K2_MODELS[] = {"F008", "F012", "F016", "F021"}; // K2 Plus, K2 Pro, K2 SE, K2

constexpr const char* OTHER_PRINTER_MESSAGE = "Another printer has this address now. Maelstrom will look for the right one. "
                                              "If it stays like this, look up the address on the printer's screen and enter it here.";

// From Creality Print 7.3's own device page. Not checked on a real printer.
enum CrealityJobState { JobIdle = 0, JobPrinting = 1, JobComplete = 2, JobFailed = 3, JobAborted = 4, JobPaused = 5, JobPausing = 6, JobStopping = 7, JobRestoring = 8 };
bool is_print_over(double state) { return state == JobIdle || state == JobComplete || state == JobFailed || state == JobAborted; }

// Feeding and jam errors of the CFS and the extruder. While one of these stays set, a K2 has printed air through the
// next jam without a new report. The others (humidity sensor, spool tags, storage) have nothing to do with that.
bool is_feed_error(const std::string& code)
{
    static const std::set<std::string> codes = {
        "528",  "2831", "2832", "2833", "2835", "2836", "2837", "2838", "2839", "2841", "2844", "2845", "2846", "2847",
        "2848", "2849", "2850", "2851", "2852", "2856", "2857", "2863", "2865", "2866",
    };
    return codes.count(code) > 0;
}

// "deviceState" values that make Creality Print grey out its print button. Not checked on a real printer.
constexpr int BUSY_DEVICE_STATES[] = {2, 5, 6};

// Not checked on a real printer. If a K2 ignores it we still get what it pushes on its own.
constexpr const char* STATUS_QUERY = R"({"method":"get","params":{"ReqPrinterPara":1}})";
constexpr const char* SLOTS_QUERY  = R"({"method":"get","params":{"boxsInfo":1}})";

const std::set<std::string>& kept_fields()
{
    static const std::set<std::string> fields = {
        "state",          "deviceState", "withSelfTest",     "repoPlrStatus", "webrtcSupport", "printProgress", "dProgress",
        "layer",          "TotalLayer",  "printLeftTime",    "printJobTime",  "printFileName", "nozzleTemp",    "targetNozzleTemp",
        "bedTemp0",       "targetBedTemp0", "boxTemp",       "targetBoxTemp", "cfsConnect",    "lightSw",
        "maxNozzleTemp",  "maxBedTemp",  "maxBoxTemp",       "curFeedratePct", "curFlowratePct", "speedMode",   "modelFanPct",
        "auxiliaryFanPct", "caseFanPct",    "materialStatus",
    };
    return fields;
}

std::optional<std::string> scalar_text(const json& value)
{
    if (value.is_string())
        return value.get<std::string>();
    if (value.is_boolean())
        return std::string(value.get<bool>() ? "1" : "0");
    if (value.is_number())
        return value.dump();
    return std::nullopt;
}

// With a CFS error comes the slot it is about, as [1, "B"] or the same as text. Other errors put other things there.
std::string error_slot(const json& error)
{
    json value = error.value("value", json());
    if (value.is_string())
        value = json::parse(value.get<std::string>(), nullptr, false);
    if (!value.is_array() || value.size() != 2)
        return {};
    const std::string box = scalar_text(value[0]).value_or(""), letter = scalar_text(value[1]).value_or("");
    const bool        is_slot = box.size() == 1 && box[0] >= '1' && box[0] <= '4' && letter.size() == 1 && letter[0] >= 'A' && letter[0] <= 'D';
    return is_slot ? box + letter : std::string();
}

int to_int(double value, double limit = 1e6) { return static_cast<int>(std::clamp(value, 0.0, limit)); }

bool is_h264(const std::string& line) { return line.find("H264") != std::string::npos || line.find("h264") != std::string::npos; }

// The codec number of an "a=rtpmap:", "a=fmtp:" or "a=rtcp-fb:" line, -1 for any other line.
int codec_number(const std::string& line)
{
    for (const std::string_view prefix : {"a=rtpmap:", "a=fmtp:", "a=rtcp-fb:"}) {
        if (line.compare(0, prefix.size(), prefix) != 0)
            continue;
        int         number = 0;
        std::size_t at     = prefix.size();
        if (at >= line.size() || line[at] < '0' || line[at] > '9')
            return -1;
        for (; at < line.size() && line[at] >= '0' && line[at] <= '9' && number < 1000; ++at)
            number = number * 10 + (line[at] - '0');
        return number;
    }
    return -1;
}

std::vector<std::string> sdp_lines(const std::string& sdp)
{
    std::vector<std::string> lines;
    std::istringstream       stream(sdp);
    for (std::string line; std::getline(stream, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty())
            lines.push_back(std::move(line));
    }
    return lines;
}

// "a=candidate:<foundation> <component> <protocol> <priority> <address> <port> typ host ..."
void replace_hidden_address(std::string& line, const std::string& lan_address)
{
    constexpr int ADDRESS_FIELD = 4;
    if (lan_address.empty() || line.rfind("a=candidate:", 0) != 0)
        return;
    std::size_t begin = 0;
    for (int field = 0; field < ADDRESS_FIELD; ++field) {
        begin = line.find(' ', begin);
        if (begin == std::string::npos)
            return;
        ++begin;
    }
    const std::size_t      end    = line.find(' ', begin);
    const std::string      hidden = line.substr(begin, end == std::string::npos ? end : end - begin);
    const std::string_view suffix = ".local";
    if (hidden.size() > suffix.size() && hidden.compare(hidden.size() - suffix.size(), suffix.size(), suffix) == 0)
        line.replace(begin, hidden.size(), lan_address);
}

// Which of this PC's addresses the printer can reach us on. Connecting a UDP socket only picks the route, it sends nothing.
std::string lan_address_toward(const std::string& host, int port)
{
    net::io_context   ioc;
    beast::error_code ec;
    udp::resolver     resolver(ioc);
    const auto        found = resolver.resolve(udp::v4(), host, std::to_string(port), ec);
    if (ec || found.empty())
        return {};
    udp::socket socket(ioc);
    socket.connect(found.begin()->endpoint(), ec);
    if (ec)
        return {};
    const udp::endpoint local = socket.local_endpoint(ec);
    return ec ? std::string() : local.address().to_string();
}

std::string http_root(const std::string& host, int port)
{
    return "http://" + host + (port == CrealityPorts{}.http ? std::string() : ":" + std::to_string(port));
}

// {"model":"F021","mac":...}, or something that is no object when the printer doesn't answer.
json read_creality_info(const std::string& root, const std::atomic<bool>& stopping)
{
    std::string body;
    Http        http = Http::get(root + "/info");
    http.timeout_connect(INFO_CONNECT_SECONDS)
        .timeout_max(INFO_SECONDS)
        .size_limit(MAX_INFO_BYTES)
        .on_complete([&body](std::string reply, unsigned) { body = std::move(reply); })
        .on_progress([&stopping](Http::Progress, bool& cancel) { cancel = cancel || stopping; })
        .perform_sync();
    return json::parse(body, nullptr, false);
}

// The serial field can hold anything the user typed, for example the number from the printer's label.
bool looks_like_mac(const std::string& text)
{
    constexpr int MAC_DIGITS = 12;
    int           digits     = 0;
    for (const unsigned char c : text) {
        if (std::isxdigit(c) != 0)
            ++digits;
        else if (c != ':' && c != '-')
            return false;
    }
    return digits == MAC_DIGITS;
}

DynamicPrintConfig upload_config(const std::string& host, int port)
{
    // CrealityPrint reads all six and doesn't check that they are there.
    DynamicPrintConfig config;
    config.set_key_value("print_host", new ConfigOptionString(http_root(host, port)));
    config.set_key_value("print_host_webui", new ConfigOptionString(""));
    config.set_key_value("printhost_cafile", new ConfigOptionString(""));
    config.set_key_value("printhost_port", new ConfigOptionString(""));
    config.set_key_value("printhost_apikey", new ConfigOptionString(""));
    config.set_key_value("printhost_ssl_ignore_revoke", new ConfigOptionBool(false));
    return config;
}

// Orca's own uploader, with the websocket port open to change so the tests can stand in for a printer. Uploading
// and starting are two steps here, because a lot can happen at the printer while a big file goes out.
class FleetCrealityUpload : public CrealityPrint
{
public:
    FleetCrealityUpload(DynamicPrintConfig config, int websocket_port, bool cfs_listed) : CrealityPrint(&config)
    {
        ws_settings.port = std::to_string(websocket_port);
        has_listed_cfs   = cfs_listed;
    }

    bool start(wxString& error, const std::string& name, const std::map<std::string, std::string>& options,
               const std::function<bool()>& should_stop, bool& sent) const
    {
        return start_print(error, name, options, should_stop, &sent);
    }
};

} // namespace

double creality_seconds_left(const CrealityPace& pace)
{
    constexpr double TRUST_PACE_FROM = 0.5; // before that the pace of a few layers says too little

    if (pace.percent <= 0 || pace.elapsed <= 0)
        return pace.printer_left;
    const double slicer_total = pace.elapsed + pace.printer_left;
    const auto   left_at      = [&](double done, double elapsed) {
        done               = std::min(done, 1.0);
        const double trust = std::min(done / TRUST_PACE_FROM, 1.0);
        return (1 - done) * ((1 - trust) * slicer_total + trust * elapsed / done);
    };

    const double done = pace.percent / 100.0;
    if (!pace.percent_since || *pace.percent_since <= 0 || *pace.percent_since > pace.elapsed)
        return left_at(done + 0.005, pace.elapsed); // somewhere inside this percent
    // One percent of a day long print is a quarter of an hour, so count down in between. Not past
    // the next percent: that one hasn't come yet.
    const double counted_down = left_at(done, *pace.percent_since) - (pace.elapsed - *pace.percent_since);
    return std::max(counted_down, left_at(done + 0.01, pace.elapsed));
}

bool CrealityTelemetry::merge(const std::string& message, Clock::time_point now)
{
    const json update = json::parse(message, nullptr, false);
    if (!update.is_object())
        return false;

    const auto        state_before = number("state");
    const std::string error_before = error_identity();
    if (m_printing_with_error_since && now - *m_printing_with_error_since >= ERROR_OLD_AFTER)
        m_error_is_old = true;

    const auto percent_before = number("printProgress");
    bool       used           = false;
    for (const std::string& field : kept_fields()) {
        const auto it = update.find(field);
        if (it == update.end())
            continue;
        if (const auto value = scalar_text(*it)) {
            m_fields[field] = *value;
            used            = true;
        }
    }
    // A jump of more than one is another job, or messages we missed.
    if (const auto percent = number("printProgress"); percent != percent_before)
        m_percent_since = percent && percent_before && *percent == *percent_before + 1 ? number("printJobTime") : std::nullopt;
    if (const json& error = json_child(update, "err"); !error.empty()) {
        for (const char* field : {"errcode", "key"})
            if (const auto it = error.find(field); it != error.end())
                if (const auto value = scalar_text(*it)) {
                    m_fields[std::string("err.") + field] = *value;
                    used                                  = true;
                }
        m_fields["err.slot"] = error_slot(error);
    }
    if (const json& boxes = json_child(update, "boxsInfo"); boxes.contains("materialBoxs")) {
        m_slots     = parse_creality_boxes(boxes);
        used        = true;
        ++m_slot_updates;
    }

    const auto        state = number("state");
    const std::string error = error_identity();
    if (error != error_before) {
        m_error_is_old = false;
        m_printing_with_error_since.reset();
    }
    if (error.empty() || state != JobPrinting)
        m_printing_with_error_since.reset();
    else {
        if (error == error_before && state_before && is_print_over(*state_before))
            m_error_is_old = true;
        if (!m_printing_with_error_since)
            m_printing_with_error_since = now;
    }
    return used;
}

void CrealityTelemetry::clear()
{
    m_fields.clear();
    m_slots.clear();
    m_slot_updates = 0;
    m_percent_since.reset();
    m_error_is_old = false;
    m_printing_with_error_since.reset();
}

std::string CrealityTelemetry::error_identity() const
{
    if (number("err.errcode").value_or(0) == 0 && number("err.key").value_or(0) == 0)
        return {};
    return text("err.errcode") + "/" + text("err.key") + "/" + text("err.slot");
}

std::optional<double> CrealityTelemetry::number(const std::string& field) const
{
    const auto it = m_fields.find(field);
    if (it == m_fields.end())
        return std::nullopt;
    char*        end   = nullptr;
    const double value = strtod_decimal_point(it->second.c_str(), &end);
    if (end == it->second.c_str() || !std::isfinite(value))
        return std::nullopt;
    return value;
}

std::string CrealityTelemetry::text(const std::string& field) const
{
    const auto it = m_fields.find(field);
    return it == m_fields.end() ? std::string() : it->second;
}

bool CrealityTelemetry::lost_power() const { return number("repoPlrStatus").value_or(0) == 1; }

bool CrealityTelemetry::has_done(JobAction action, bool after_power_loss) const
{
    if (after_power_loss && action != JobAction::Pause && !lost_power())
        return true;
    const auto state = number("state");
    if (!state)
        return false;
    switch (action) {
    case JobAction::Pause: return *state == JobPaused || *state == JobPausing;
    case JobAction::Resume:
        // It can stay "paused" for minutes while the nozzle comes back up.
        return *state == JobPrinting || *state == JobRestoring ||
               (!after_power_loss && number("targetNozzleTemp").value_or(0) > number("nozzleTemp").value_or(0) + STILL_HEATING);
    case JobAction::Cancel: return !after_power_loss && (*state == JobStopping || is_print_over(*state));
    }
    return false;
}

bool CrealityTelemetry::hides_cfs() const { return m_slot_updates == 0 && number("cfsConnect").value_or(0) == 1; }

bool CrealityTelemetry::silent_about_cfs() const { return m_slot_updates == 0 && !number("cfsConnect"); }

bool CrealityTelemetry::silent_mode() const { return number("speedMode").value_or(0) == 1; }

std::vector<Setting> CrealityTelemetry::settings(PrinterState state) const
{
    std::vector<Setting> found;
    const auto add = [this, &found](SettingKind kind, const char* field, double min, double max) {
        if (const auto value = number(field); value && max > min)
            found.push_back({kind, 0, *value, min, max, {}});
    };
    // The printer names its own limits. Without one the heater stays out of reach, a guess could be too high.
    add(SettingKind::Nozzle, "targetNozzleTemp", 0, number("maxNozzleTemp").value_or(0));
    add(SettingKind::Bed, "targetBedTemp0", 0, number("maxBedTemp").value_or(0));
    add(SettingKind::Chamber, "targetBoxTemp", 0, number("maxBoxTemp").value_or(0));
    if (is_job_active(state)) {
        add(SettingKind::Speed, "curFeedratePct", MIN_SPEED, MAX_SPEED);
        add(SettingKind::Flow, "curFlowratePct", MIN_FLOW, MAX_FLOW);
    }
    add(SettingKind::PartFan, "modelFanPct", 0, 100);
    add(SettingKind::SideFan, "auxiliaryFanPct", 0, 100);
    add(SettingKind::ChamberFan, "caseFanPct", 0, 100);
    return found;
}

bool CrealityTelemetry::lacks_webrtc() const { return number("webrtcSupport").value_or(1) == 0; }

PrinterStatus CrealityTelemetry::status() const
{
    PrinterStatus status;
    status.slots       = m_slots;
    status.slots_known = m_slot_updates > 0;
    status.job_name    = file_name_only(text("printFileName"));
    if (const auto light = number("lightSw"))
        status.light = *light != 0;
    if (const auto nozzle = number("nozzleTemp"))
        status.nozzles.push_back({*nozzle, number("targetNozzleTemp").value_or(0)});
    status.bed = {number("bedTemp0").value_or(0), number("targetBedTemp0").value_or(0)};
    if (const auto chamber = number("boxTemp"))
        status.chamber = Temperature{*chamber, number("targetBoxTemp").value_or(0)};

    const double error_code = number("err.errcode").value_or(0);
    const double error_key  = number("err.key").value_or(0);
    if (error_code != 0 || error_key != 0) {
        set_printer_error(status, LinkKind::Creality, text(error_key != 0 ? "err.key" : "err.errcode"), text("err.slot"));
        status.needs_clearing = true;
    }

    const auto state = number("state");
    switch (state ? static_cast<int>(std::clamp(*state, -1.0, 1000.0)) : -1) {
    case JobIdle: status.state = PrinterState::Idle; break;
    case JobPrinting: status.state = PrinterState::Printing; break;
    case JobComplete: status.state = PrinterState::Finished; break;
    case JobFailed:
        status.state             = PrinterState::Idle;
        status.message           = "The last print failed.";
        status.last_print_failed = true;
        break;
    case JobAborted: status.state = PrinterState::Idle; break;
    case JobPaused: status.state = PrinterState::Paused; break;
    case JobPausing:
        status.state   = PrinterState::Busy;
        status.message = "Pausing.";
        break;
    case JobStopping:
        status.state   = PrinterState::Busy;
        status.message = "Stopping.";
        break;
    case JobRestoring:
        status.state   = PrinterState::Preparing;
        status.message = "Picking the print back up.";
        break;
    default:
        status.state   = PrinterState::Busy;
        status.message = state ? "The printer is doing something Maelstrom doesn't know (state " + text("state") + ")." :
                                 "Waiting for the printer to say what it is doing.";
        break;
    }

    const double self_test = number("withSelfTest").value_or(0);
    const bool   testing   = self_test >= 1 && self_test <= 99;
    if (testing && (status.state == PrinterState::Idle || status.state == PrinterState::Printing)) {
        status.state   = PrinterState::Preparing;
        status.message = "Running its self test.";
    }
    const int device_state = static_cast<int>(std::clamp(number("deviceState").value_or(0), 0.0, 1e6));
    if ((status.state == PrinterState::Idle || status.state == PrinterState::Finished) &&
        std::find(std::begin(BUSY_DEVICE_STATES), std::end(BUSY_DEVICE_STATES), device_state) != std::end(BUSY_DEVICE_STATES)) {
        status.state   = PrinterState::Busy;
        status.message = "Somebody is using the printer, for example loading filament.";
    }
    // An old error can stay set through a good print, so it only counts as the state when nothing is running.
    if (!status.error_code.empty() && status.state == PrinterState::Idle) {
        status.state   = PrinterState::Error;
        status.message = describe_printer_error(status);
    }
    // An empty spool is not an error to a K2, it only pauses and says so in a field of its own. The field can also be
    // set on a printer that is just standing there without filament, and that one may still get a job.
    if (status.state == PrinterState::Paused && status.error_code.empty() && number("materialStatus") == MATERIAL_RAN_OUT)
        set_printer_error(status, LinkKind::Creality, RUNOUT_ERROR);
    if (status.state == PrinterState::Paused && !status.error_code.empty()) {
        status.message = describe_printer_error(status);
        if (m_error_is_old)
            status.message = (number("materialStatus") == MATERIAL_RAN_OUT ? explain_printer_error(LinkKind::Creality, RUNOUT_ERROR) :
                                                                             std::string("It paused.")) +
                             " An older error is still set: " + status.message;
    }
    status.may_miss_jams = (status.state == PrinterState::Printing || status.state == PrinterState::Preparing) && is_feed_error(status.error_code);
    if (status.may_miss_jams && status.message.empty())
        status.message = "The printer may not report a new jam until this error" +
                         (status.error_slot.empty() ? std::string() : " (slot " + status.error_slot + ")") + " is cleared on its screen.";
    if (lost_power() && !is_job_active(status.state)) {
        status.state   = PrinterState::Paused;
        status.message = "The power went out during this print. Resume it or cancel it.";
    }

    if (status.state != PrinterState::Idle)
        status.last_print_failed = false; // not free yet, the state says it all
    else if (!status.last_print_failed)
        status.job_name.clear(); // still the name of the last job
    if (is_job_active(status.state)) {
        status.progress     = std::clamp(number("printProgress").value_or(number("dProgress").value_or(0)) / 100.0, 0.0, 1.0);
        status.layer        = to_int(number("layer").value_or(0));
        status.total_layers = to_int(number("TotalLayer").value_or(0));
        if (const auto seconds = number("printLeftTime"); seconds && (*seconds > 0 || status.progress > 0))
            status.seconds_left = to_int(creality_seconds_left({number("printJobTime").value_or(0),
                                                                static_cast<int>(status.progress * 100 + 0.5), *seconds, m_percent_since}),
                                         MAX_ETA_SECONDS);
    } else if (status.state == PrinterState::Finished)
        status.progress = 1;
    status.settings = settings(status.state);
    return status;
}

std::vector<FilamentSlot> parse_creality_boxes(const json& boxes_info)
{
    constexpr int CFS_BOX = 0, SPOOL_HOLDER = 1; // "type". Others are filament racks the start command has no mapping for
    std::vector<FilamentSlot> slots;
    if (!boxes_info.is_object())
        return slots;
    const auto boxes = boxes_info.find("materialBoxs");
    if (boxes == boxes_info.end() || !boxes->is_array())
        return slots;

    for (std::size_t box_at = 0; box_at < std::min(boxes->size(), MAX_BOXES); ++box_at) {
        const json& box    = (*boxes)[box_at];
        const auto  box_id = json_number(box, "id");
        const auto  type   = json_number(box, "type");
        if (!box_id || !type || (*type != CFS_BOX && *type != SPOOL_HOLDER))
            continue;
        const bool external = *type == SPOOL_HOLDER;
        if (!external && json_number(box, "state").value_or(0) != 1)
            continue; // a CFS that was unplugged stays in the list
        const auto materials = box.find("materials");
        if (materials == box.end() || !materials->is_array())
            continue;
        for (std::size_t at = 0; at < std::min(materials->size(), MAX_SLOTS_PER_BOX); ++at) {
            const json& material = (*materials)[at];
            const auto  slot_id  = json_number(material, "id");
            if (!slot_id)
                continue;
            FilamentSlot slot;
            slot.unit     = to_int(*box_id);
            slot.index    = to_int(*slot_id);
            slot.external = external;
            slot.label    = external ? std::string("Spool holder") :
                                       std::to_string(slot.unit) + static_cast<char>('A' + std::min(slot.index, 25));
            const double state = json_number(material, "state").value_or(0);
            slot.loaded        = state == 1 || state == 2; // 2 = read from the spool's RFID tag
            slot.editable      = state == 1;
            if (slot.loaded) {
                slot.material = json_text(material, "type");
                slot.name     = json_text(material, "name");
                slot.filament_id = json_text(material, "rfid"); // of the filament, not of the spool
                // Two-tone spools list both colours, the first one is close enough to match by.
                const std::string color = json_text(material, "color");
                slot.color              = normalize_color(color.substr(0, color.find(',')));
                if (const auto percent = json_number(material, "percent"))
                    slot.remaining_percent = to_int(*percent, 100);
            }
            slots.push_back(std::move(slot));
        }
    }
    return slots;
}

std::vector<FilamentSlot> parse_creality_moonraker_boxes(const std::string& body)
{
    std::vector<CrealityCfsSlot> found;
    std::vector<FilamentSlot>    slots;
    if (!parse_creality_cfs_response(body, found))
        return slots;
    for (const CrealityCfsSlot& cfs_slot : found) {
        FilamentSlot slot;
        slot.unit     = cfs_slot.slot_index / SLOTS_PER_CFS + 1; // T1 here is box 1 on the websocket
        slot.index    = cfs_slot.slot_index % SLOTS_PER_CFS;
        slot.label    = std::to_string(slot.unit) + static_cast<char>('A' + slot.index);
        slot.loaded   = true;
        slot.material = cfs_slot.material_type;
        slot.color    = normalize_color(cfs_slot.color);
        slots.push_back(std::move(slot));
    }
    return slots;
}

std::string creality_file_name(const std::string& name)
{
    // CrealityPrint swaps the spaces itself. Creality's firmware drops the others when it stores the file,
    // and then the start command would point at a file that isn't there.
    constexpr std::string_view DROPPED = "\\/:*?\"'<>|#&=+";
    std::string                safe;
    for (const char c : file_name_only(name))
        if (DROPPED.find(c) == std::string_view::npos)
            safe += c == ' ' ? '_' : c;
    return safe.empty() || safe.front() == '.' ? "job" + safe : safe;
}

std::string creality_tool_id(int filament_index)
{
    const int index = std::max(filament_index, 0);
    return "T" + std::to_string(index / SLOTS_PER_CFS + 1) + static_cast<char>('A' + index % SLOTS_PER_CFS);
}

std::map<std::string, std::string> creality_start_options(const std::vector<SlotAssignment>& assignments, bool level_bed)
{
    std::map<std::string, std::string> options;
    options["enableSelfTest"] = level_bed ? "1" : "0";
    // Numbered without gaps even when the plate skips a filament, CrealityPrint stops at the first missing one.
    int entry = 0;
    for (const SlotAssignment& assignment : assignments) {
        const std::string color = assignment.slot.color.empty() ? assignment.filament.color : assignment.slot.color;
        options["colorMatch_" + std::to_string(entry++)] = creality_tool_id(assignment.filament.index) + "\t" + assignment.filament.material +
                                                           "\t" + color + "\t" + std::to_string(assignment.slot.unit) + "\t" +
                                                           std::to_string(assignment.slot.index);
    }
    return options;
}

Result check_creality_mapping(const std::vector<SlotAssignment>& assignments, const std::vector<FilamentSlot>& slots)
{
    if (assignments.empty()) {
        const bool has_cfs = std::any_of(slots.begin(), slots.end(), [](const FilamentSlot& slot) { return !slot.external; });
        return has_cfs ? Result::failure("No CFS slot is picked for this job, so it would print from the spool holder. Pick one first.") :
                         Result::success();
    }
    for (const SlotAssignment& assignment : assignments) {
        const FilamentSlot& wanted = assignment.slot;
        if ((wanted.external || wanted.unit == SPOOL_HOLDER_BOX) && assignments.size() > 1)
            return Result::failure("The spool holder can't be mixed with CFS slots in one job.");
        const auto now = std::find_if(slots.begin(), slots.end(), [&wanted](const FilamentSlot& slot) {
            return slot.unit == wanted.unit && slot.index == wanted.index;
        });
        if (now == slots.end())
            return Result::failure("The printer no longer lists slot " + wanted.label + ". Check the CFS and match the filaments again.");
        if (!now->loaded)
            return Result::failure("Slot " + wanted.label + " is empty now. Load it or pick another one.");
        if (now->material != wanted.material || now->color != wanted.color)
            return Result::failure("Slot " + wanted.label + " holds a different filament now. Match the filaments again.");
    }
    return Result::success();
}

bool creality_must_know_slots(const std::string& model, int used_filaments)
{
    return used_filaments > 1 || std::find(std::begin(K2_MODELS), std::end(K2_MODELS), model) != std::end(K2_MODELS);
}

// "lightSw" is what Creality Print 7.3's device page sends and reads back. Not checked on a real printer.
std::string creality_spool_command(const SpoolEdit& edit, const SpoolType& type)
{
    const std::string color = normalize_color(edit.color);
    json              spool;
    spool["boxId"]    = edit.unit;
    spool["boxType"]  = edit.unit == SPOOL_HOLDER_BOX ? 1 : 0;
    spool["id"]       = edit.index;
    spool["rfid"]     = type.id;
    spool["vendor"]   = type.vendor;
    spool["type"]     = type.material;
    spool["name"]     = type.name;
    spool["color"]    = "#0" + boost::to_lower_copy(color.substr(1)); // it wants seven digits
    // Creality Print makes sure these arrive with a decimal point.
    spool["minTemp"]  = static_cast<double>(type.min_nozzle);
    spool["maxTemp"]  = static_cast<double>(type.max_nozzle);
    spool["pressure"] = type.pressure;
    json message;
    message["method"]                   = "set";
    message["params"]["modifyMaterial"] = std::move(spool);
    return message.dump();
}

std::string creality_light_command(bool on)
{
    json command;
    command["method"]            = "set";
    command["params"]["lightSw"] = on ? 1 : 0;
    return command.dump();
}

std::vector<std::string> creality_setting_commands(SettingKind kind, double value, bool silent)
{
    const auto set = [](const char* name, json what) {
        json command;
        command["method"]       = "set";
        command["params"][name] = std::move(what);
        return command.dump();
    };
    const int whole = static_cast<int>(std::lround(value));
    switch (kind) {
    case SettingKind::Nozzle: return {set("nozzleTempControl", whole)};
    case SettingKind::Bed: return {set("bedTempControl", json{{"num", 0}, {"val", whole}})};
    case SettingKind::Chamber: return {set("boxTempControl", whole)};
    case SettingKind::Speed:
        if (silent)
            return {set("speedMode", 0), set("setFeedratePct", whole)};
        return {set("setFeedratePct", whole)};
    case SettingKind::Flow: return {set("gcodeCmd", "M221 S" + std::to_string(whole))};
    case SettingKind::PartFan: return {set("gcodeCmd", fan_gcode(0, value))};
    case SettingKind::ChamberFan: return {set("gcodeCmd", fan_gcode(1, value))};
    case SettingKind::SideFan: return {set("gcodeCmd", fan_gcode(2, value))};
    case SettingKind::HeightOffset: break; // the K2 doesn't report it, so nobody could tell where it stands
    }
    return {};
}

std::string creality_control_command(JobAction action, bool lost_power)
{
    json params;
    if (lost_power && action != JobAction::Pause)
        params["repoPlrStatus"] = action == JobAction::Resume ? 1 : 0;
    else if (action == JobAction::Cancel)
        params["stop"] = 1;
    else
        params["pause"] = action == JobAction::Pause ? 1 : 0;
    json command;
    command["method"] = "set";
    command["params"] = std::move(params);
    return command.dump();
}

std::string prepare_creality_offer(const std::string& offer_sdp, const std::string& lan_address)
{
    // Creality Print cuts its offer down to the first H264 entry too, the camera only sends that.
    constexpr int            FIRST_DYNAMIC_CODEC = 96, LAST_DYNAMIC_CODEC = 127;
    std::vector<std::string> lines = sdp_lines(offer_sdp);
    int                      h264  = -1;
    for (const std::string& line : lines) {
        const int codec = codec_number(line);
        if (line.rfind("a=rtpmap:", 0) == 0 && is_h264(line) && codec >= FIRST_DYNAMIC_CODEC && codec <= LAST_DYNAMIC_CODEC) {
            h264 = codec;
            break;
        }
    }
    std::string offer;
    for (std::string& line : lines) {
        const int codec = codec_number(line);
        if (h264 >= 0 && codec >= 0 && codec != h264)
            continue;
        replace_hidden_address(line, lan_address);
        // The K2 skips an address with nothing behind its type, and then never answers. Browsers always add this,
        // libdatachannel doesn't.
        if (line.rfind("a=candidate:", 0) == 0 && boost::ends_with(line, " typ host"))
            line += " generation 0";
        offer += line + "\r\n";
    }
    return offer;
}

std::string encode_creality_offer(const std::string& offer_sdp)
{
    json offer;
    offer["type"]          = "offer";
    offer["sdp"]           = offer_sdp;
    const std::string text = offer.dump();
    std::string       encoded(beast::detail::base64::encoded_size(text.size()), '\0');
    encoded.resize(beast::detail::base64::encode(encoded.data(), text.data(), text.size()));
    return encoded;
}

Result decode_creality_answer(const std::string& body, std::string& answer_sdp)
{
    std::string encoded;
    for (const char c : body)
        if (c != '\r' && c != '\n' && c != ' ' && c != '"')
            encoded += c;
    std::string text(beast::detail::base64::decoded_size(encoded.size()) + 1, '\0');
    text.resize(beast::detail::base64::decode(text.data(), encoded.data(), encoded.size()).first);

    const json        answer = json::parse(text, nullptr, false);
    const std::string sdp    = json_text(answer, "sdp");
    if (sdp.empty() || json_text(answer, "type") != "answer")
        return Result::failure("The printer's camera sent an answer that can't be used. Restarting the printer often helps.");
    answer_sdp = sdp;
    return Result::success();
}

// The open connection. Everything on it is asynchronous but only runs inside pump(), on the worker's own
// thread, so it needs neither a thread nor a lock. A read is always pending: giving up on one with a
// timeout would cost us the connection.
class CrealityLink::Socket
{
public:
    explicit Socket(std::function<void(const std::string&)> on_message) : m_on_message(std::move(on_message)) {}

    ~Socket()
    {
        beast::error_code ignored;
        m_ws.next_layer().close(ignored);
    }

    Socket(const Socket&)            = delete;
    Socket& operator=(const Socket&) = delete;

    bool open(const std::string& host, int port, const std::atomic<bool>& stopping)
    {
        m_host = host + ":" + std::to_string(port);
        m_resolver.async_resolve(host, std::to_string(port), [this](beast::error_code ec, tcp::resolver::results_type found) {
            if (ec)
                return fail(ec);
            net::async_connect(m_ws.next_layer(), found, [this](beast::error_code ec, const tcp::endpoint&) {
                if (ec)
                    return fail(ec);
                m_ws.async_handshake(m_host, "/", [this](beast::error_code ec) {
                    if (ec)
                        return fail(ec);
                    m_ws.text(true);
                    m_ws.read_message_max(MAX_MESSAGE_BYTES);
                    m_open         = true;
                    m_last_message = Clock::now();
                    read_next();
                });
            });
        });
        pump(CONNECT_LIMIT, stopping, [this] { return m_open; });
        return alive();
    }

    void send(std::string message)
    {
        if (!alive())
            return;
        if (m_unsent.size() >= MAX_UNSENT_MESSAGES)
            return fail(net::error::no_buffer_space); // it stopped reading
        m_unsent.push_back(std::move(message));
        if (m_unsent.size() == 1)
            write_next();
    }

    // Handles messages until done() holds or the time is up.
    void pump(std::chrono::milliseconds limit, const std::atomic<bool>& stopping, const std::function<bool()>& done)
    {
        const auto deadline = Clock::now() + limit;
        if (m_ioc.stopped())
            m_ioc.restart();
        while (!m_failed && !stopping && !done()) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            if (left.count() <= 0)
                return;
            m_ioc.run_one_for(std::min<std::chrono::milliseconds>(left, PUMP_SLICE));
        }
    }

    bool              alive() const { return m_open && !m_failed; }
    bool              all_sent() const { return m_unsent.empty(); }
    Clock::time_point last_message() const { return m_last_message; }

private:
    void fail(beast::error_code ec)
    {
        if (!m_failed)
            BOOST_LOG_TRIVIAL(info) << "Fleet: Creality websocket closed: " << ec.message();
        m_failed = true;
    }

    void read_next()
    {
        m_ws.async_read(m_buffer, [this](beast::error_code ec, std::size_t) {
            if (ec)
                return fail(ec);
            const std::string message = beast::buffers_to_string(m_buffer.data());
            m_buffer.consume(m_buffer.size());
            if (m_buffer.capacity() > KEEP_BUFFER_BYTES)
                m_buffer.shrink_to_fit();
            m_last_message = Clock::now();
            // It hangs up on clients that don't answer these.
            if (message.find("heart_beat") != std::string::npos)
                send("ok");
            else if (message.find("retGcodeFileInfo") == std::string::npos) // file lists are big and not for us
                m_on_message(message);
            read_next();
        });
    }

    void write_next()
    {
        m_ws.async_write(net::buffer(m_unsent.front()), [this](beast::error_code ec, std::size_t) {
            if (ec)
                return fail(ec);
            m_unsent.pop_front();
            if (!m_unsent.empty())
                write_next();
        });
    }

    std::function<void(const std::string&)> m_on_message;
    std::string                             m_host;
    bool                                    m_open   = false;
    bool                                    m_failed = false;
    Clock::time_point                       m_last_message{};
    // Windows may still be filling these when the socket closes, so they are declared first and go last.
    beast::flat_buffer                      m_buffer;
    std::deque<std::string>                 m_unsent;
    net::io_context                         m_ioc;
    tcp::resolver                           m_resolver{m_ioc};
    websocket::stream<tcp::socket>          m_ws{m_ioc};
};

CrealityLink::CrealityLink(const PrinterRecord& record, CrealityPorts ports, HostLookup lookup)
    : m_ports(ports), m_lookup(std::move(lookup)), m_mac(looks_like_mac(record.serial) ? record.serial : std::string())
{
    move_to(plain_host(record.host));
}

CrealityLink::~CrealityLink() = default;

std::string CrealityLink::host() const
{
    std::lock_guard<std::mutex> lock(m_host_mutex);
    return m_host;
}

void CrealityLink::move_to(const std::string& host)
{
    disconnect();
    m_moonraker.emplace("http://" + host + ":" + std::to_string(m_ports.moonraker), std::string(), m_stopping);
    m_next_connect  = {};
    m_other_printer = false;
    std::lock_guard<std::mutex> lock(m_host_mutex);
    m_host = host;
}

// After a router restart two K2s can have swapped addresses, and each would happily take the other's job.
bool CrealityLink::is_other_printer()
{
    const json info = read_creality_info(http_root(host(), m_ports.http), m_stopping);
    if (const std::string model = json_text(info, "model"); !model.empty())
        m_model = model;
    const std::string mac = json_text(info, "mac");
    if (mac.empty())
        return m_other_printer; // not checked that every firmware sends one, so this proves nothing new
    if (m_mac.empty())
        m_mac = mac;
    m_other_printer = !same_serial(mac, m_mac);
    if (m_other_printer) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: " << host() << " belongs to another Creality printer now";
        disconnect();
    }
    return m_other_printer;
}

bool CrealityLink::connect()
{
    if (m_socket && m_socket->alive())
        return true;
    disconnect();
    const std::string address = host();
    if (address.empty() || m_stopping)
        return false;
    auto socket = std::make_unique<Socket>([this](const std::string& message) { m_telemetry.merge(message); });
    if (!socket->open(address, m_ports.websocket, m_stopping)) {
        m_next_connect  = Clock::now() + RECONNECT_INTERVAL;
        m_other_printer = false; // whoever it was may be gone, read_status() asks again if somebody answers
        return false;
    }
    if (is_other_printer()) {
        m_next_connect = Clock::now() + RECONNECT_INTERVAL;
        return false;
    }
    m_socket     = std::move(socket);
    m_next_slots = {};
    return true;
}

void CrealityLink::disconnect()
{
    m_socket.reset();
    m_telemetry.clear(); // updates were missed while we were away, so none of it can be trusted
}

bool CrealityLink::refresh(bool want_slots)
{
    if (want_slots)
        m_slots_fresh = false;
    // Twice, because a connection that died since the last look only shows it once we use it.
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!connect())
            return false;

        const auto asked          = Clock::now();
        const int  slot_updates   = m_telemetry.slot_updates();
        const auto heard_anything = [this, asked] { return m_socket->last_message() > asked; };
        m_socket->send(STATUS_QUERY);
        if (want_slots || asked >= m_next_slots) {
            m_socket->send(SLOTS_QUERY);
            m_next_slots = asked + SLOTS_INTERVAL;
        }
        m_socket->pump(REPLY_LIMIT, m_stopping, [&] { return heard_anything() && m_telemetry.has_state(); });
        if (want_slots)
            m_socket->pump(SLOTS_REPLY_LIMIT, m_stopping, [&] { return m_telemetry.slot_updates() != slot_updates; });
        m_socket->pump(SETTLE_TIME, m_stopping, [] { return false; });

        const bool silent = Clock::now() - m_socket->last_message() > SILENCE_LIMIT;
        if (m_socket->alive() && !silent) {
            if (want_slots)
                m_slots_fresh = m_telemetry.slot_updates() != slot_updates;
            m_mjpeg_camera = m_telemetry.lacks_webrtc();
            return m_telemetry.has_state();
        }
        disconnect();
    }
    return false;
}

PrinterStatus CrealityLink::read_status(bool want_slots)
{
    const bool may_connect = m_socket || want_slots || Clock::now() >= m_next_connect;
    if (may_connect && refresh(want_slots))
        return m_telemetry.status();

    const bool    connected = m_socket && m_socket->alive(); // which also means that we know who it is
    PrinterStatus status;
    if (!m_other_printer) {
        const HttpReply reply = m_moonraker->get(moonraker_status_path() + "&box");
        status                = moonraker_status_from(reply);
        // It lists the loaded CFS slots only, so slots_known stays false.
        if (reply.ok())
            status.slots = parse_creality_moonraker_boxes(reply.body);
        if (status.state != PrinterState::Offline && (connected || !is_other_printer()))
            return status;
        // Connected but not saying what it is doing yet is not the same as gone.
        if (connected)
            return m_telemetry.status();
    }
    status         = PrinterStatus();
    status.message = m_other_printer ? OTHER_PRINTER_MESSAGE :
                                       "No answer. Check that the printer is on and on the same network, and that its address hasn't changed.";
    return status;
}

PrinterStatus CrealityLink::poll()
{
    try {
        PrinterStatus status = read_status(false);
        if (status.state != PrinterState::Offline) {
            m_lookup.answered();
            return status;
        }
        // Only here and never during a send: it takes seconds and can't be interrupted.
        const std::string found = m_lookup.missed(m_mac, host(), m_other_printer, m_stopping);
        if (found.empty())
            return status;
        move_to(found);
        return read_status(false);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: reading a Creality printer failed: " << e.what();
        PrinterStatus status;
        status.message = "The printer's status couldn't be read.";
        return status;
    }
}

Result CrealityLink::control(JobAction action)
{
    try {
        // Refreshing first finds a dead connection, and tells whether this is about a print the power cut stopped.
        if (!refresh(false))
            return is_other_printer() ? Result::failure(OTHER_PRINTER_MESSAGE) : m_moonraker->control(action);
        const bool after_power_loss = m_telemetry.lost_power();
        m_socket->send(creality_control_command(action, after_power_loss));
        m_socket->pump(REPLY_LIMIT, m_stopping, [this] { return m_socket->all_sent(); });
        if (!m_socket->alive() || !m_socket->all_sent())
            return Result::failure("The connection dropped while sending the command. Check the printer before trying again.");

        // It takes every command without a word, also the ones it then ignores. Asked again, but never sent twice.
        const auto done     = [&] { return m_telemetry.has_done(action, after_power_loss); };
        const auto deadline = Clock::now() + CONTROL_LIMIT;
        while (!done() && Clock::now() < deadline && m_socket->alive() && !m_stopping) {
            m_socket->send(STATUS_QUERY);
            m_socket->pump(SETTING_ASK_PAUSE, m_stopping, done);
        }
        if (done())
            return Result::success();
        const char* asked_for = action == JobAction::Pause ? "the pause" : action == JobAction::Resume ? "that it goes on" : "the stop";
        return Result::failure(std::string("The printer hasn't confirmed ") + asked_for + ". Check it before trying again.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: controlling a Creality printer failed: " << e.what();
        return Result::failure(std::string("The command couldn't be sent: ") + e.what());
    }
}

Result CrealityLink::set_light(bool on)
{
    try {
        if (!refresh(false))
            return Result::failure("The printer isn't answering, so the light wasn't switched.");
        if (!m_telemetry.status().light)
            return Result::failure("This printer doesn't report a light.");
        m_socket->send(creality_light_command(on));
        m_socket->send(STATUS_QUERY);
        const auto switched = [this, on] { return m_telemetry.status().light == on; };
        m_socket->pump(REPLY_LIMIT, m_stopping, [this, &switched] { return m_socket->all_sent() && switched(); });
        return switched() ? Result::success() : Result::failure("The light didn't react. Try again, or use the printer's screen.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: switching a Creality light failed: " << e.what();
        return Result::failure(std::string("The light couldn't be switched: ") + e.what());
    }
}

Result CrealityLink::adjust(SettingKind kind, int index, double value)
{
    try {
        if (!refresh(false))
            return Result::failure("The printer isn't answering, so nothing was changed.");
        if (const Result allowed = check_setting(m_telemetry.status(), kind, index, value); !allowed.ok)
            return allowed;
        for (std::string& command : creality_setting_commands(kind, value, m_telemetry.silent_mode()))
            m_socket->send(std::move(command));

        const auto applied  = [&] { return setting_applied(m_telemetry.status(), kind, index, value); };
        const auto deadline = Clock::now() + SETTING_LIMIT;
        while (Clock::now() < deadline && m_socket->alive() && !m_stopping) {
            m_socket->send(STATUS_QUERY);
            m_socket->pump(SETTING_ASK_PAUSE, m_stopping, applied);
            if (applied())
                return Result::success();
        }
        return Result::failure("The printer hasn't taken the new value. It can be busy with something else, so check it before trying again.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: changing a Creality setting failed: " << e.what();
        return Result::failure(std::string("The change couldn't be sent: ") + e.what());
    }
}

Result CrealityLink::set_spool(const SpoolEdit& edit)
{
    try {
        if (!refresh(true) || !m_slots_fresh)
            return Result::failure("The printer isn't saying what is in its slots, so nothing was changed.");
        if (const Result allowed = check_spool_edit(LinkKind::Creality, m_telemetry.status(), edit); !allowed.ok)
            return allowed;
        m_socket->send(creality_spool_command(edit, *find_spool_type(LinkKind::Creality, edit.type)));

        const auto applied  = [&] { return spool_edit_applied(LinkKind::Creality, m_telemetry.status(), edit); };
        const auto deadline = Clock::now() + SETTING_LIMIT;
        while (Clock::now() < deadline && m_socket->alive() && !m_stopping) {
            m_socket->send(SLOTS_QUERY);
            m_socket->pump(SETTING_ASK_PAUSE, m_stopping, applied);
            if (applied())
                return Result::success();
        }
        return Result::failure("The printer hasn't taken the new filament. Check the slot on its screen before trying again.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: setting a Creality slot failed: " << e.what();
        return Result::failure(std::string("The change couldn't be sent: ") + e.what());
    }
}

// The printer's own list of slots outweighs the model table: without it a model we don't know would print from
// the spool holder, whatever was paired.
bool CrealityLink::lists_cfs_for(const SendRequest& request) const
{
    return m_telemetry.slot_updates() > 0 && std::any_of(request.assignments.begin(), request.assignments.end(), [](const SlotAssignment& a) {
               return a.slot.unit != SPOOL_HOLDER_BOX;
           });
}

Result CrealityLink::check_start(const SendRequest& request, const std::string& name, const PrinterStatus& status) const
{
    const Result ready = check_ready_for(status, name, true);
    if (!ready.ok)
        return ready;
    // Then it was Moonraker that answered, and its list of slots is not the whole one.
    if (!m_telemetry.has_state())
        return Result::failure("The printer is on, but it isn't taking print jobs. Restart it and try again.");
    // It says "complete" with a jam from the last print still set, and the next print would run into it.
    if (status.needs_clearing)
        return Result::failure("The printer still has an error. " + describe_printer_error(status) + " Clear it on the printer first.");
    const int  used_filaments = std::max(request.used_filament_count, static_cast<int>(request.assignments.size()));
    const bool should_answer  = m_telemetry.slot_updates() > 0 || m_telemetry.hides_cfs() ||
                                (m_telemetry.silent_about_cfs() && creality_must_know_slots(m_model, used_filaments));
    // Without its slots the job would quietly print from the spool holder.
    if (!m_slots_fresh && should_answer)
        return Result::failure("The printer didn't say what filament is loaded. Try again in a moment.");
    return check_creality_mapping(request.assignments, status.slots);
}

Result CrealityLink::wait_until_ready(const SendRequest& request, const std::string& name, const std::atomic<bool>& cancelled, PrinterStatus& status)
{
    for (int look = 1;; ++look) {
        status             = read_status(true);
        const Result ready = check_start(request, name, status);
        // With fresh slots it did answer, so a no is a no.
        if (ready.ok || m_slots_fresh || m_other_printer || look == START_LOOKS)
            return ready;
        const auto next_look = Clock::now() + START_LOOK_PAUSE;
        while (Clock::now() < next_look) {
            if (cancelled || m_stopping)
                return ready;
            std::this_thread::sleep_for(STOP_CHECK_INTERVAL);
        }
    }
}

Result CrealityLink::upload(const SendRequest& request, const std::string& name, const Progress& progress, const std::atomic<bool>& cancelled)
{
    PrintHostUpload job;
    job.source_path = boost::filesystem::path(request.file_path);
    job.upload_path = boost::filesystem::path(name);
    job.post_action = PrintHostPostUploadAction::None;

    const FleetCrealityUpload uploader(upload_config(host(), m_ports.http), m_ports.websocket, lists_cfs_for(request));
    UploadWatch               watch(UPLOAD_PATIENCE);
    bool                      stalled = false;
    std::string               error;

    const bool uploaded = uploader.upload(
        std::move(job),
        [&](Http::Progress now, bool& cancel) {
            if (cancel)
                return; // the last call after an abort, its numbers are all zero
            if (now.ultotal > 0 && progress)
                progress(static_cast<double>(now.ulnow) / static_cast<double>(now.ultotal));
            stalled = watch.stalled(now.ulnow);
            cancel  = stalled || cancelled || m_stopping;
        },
        [&error](wxString message) { error = message.ToUTF8().data(); }, [](wxString, wxString) {});

    if (uploaded)
        return Result::success();
    if (stalled)
        return Result::failure("The upload got stuck. Check the printer's Wi-Fi and try again.");
    if (!error.empty())
        return Result::failure("The printer didn't accept the file: " + error);
    return Result::failure(cancelled || m_stopping ? "Upload cancelled." : "The printer didn't accept the file.");
}

// The upload can take minutes, long enough for someone to start a print at the machine or to swap a spool. So
// everything is checked again, and a cancel counts until the first command is out.
Result CrealityLink::start_print(const SendRequest& request, const std::string& name, const std::atomic<bool>& cancelled, bool& start_sent)
{
    const std::string not_started = " The file is on the printer but wasn't started.";
    const auto        should_stop = [this, &cancelled] { return cancelled || m_stopping; };

    PrinterStatus before;
    Result        ready = wait_until_ready(request, name, cancelled, before);
    if (ready.ok && is_other_printer())
        ready = Result::failure(OTHER_PRINTER_MESSAGE);
    if (should_stop())
        return Result::failure("Cancelled." + not_started);
    if (!ready.ok)
        return Result::failure(ready.error + not_started);

    const FleetCrealityUpload starter(upload_config(host(), m_ports.http), m_ports.websocket, lists_cfs_for(request));
    wxString                  problem;
    const bool started = starter.start(problem, name, creality_start_options(request.assignments, request.level_bed), should_stop, start_sent);
    if (!started && !start_sent) {
        if (should_stop())
            return Result::failure("Cancelled." + not_started);
        return Result::failure("The printer didn't take the start command: " + std::string(problem.ToUTF8().data()) + "." + not_started);
    }
    // The start command gets no real answer, and a dropped connection doesn't mean it got lost. So watch what the printer does.
    return wait_until_started([this] { return read_status(false); }, before, name, START_LIMIT, cancelled, m_stopping);
}

Result CrealityLink::send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled)
{
    bool start_sent = false;
    try {
        boost::system::error_code ec;
        if (!boost::filesystem::is_regular_file(boost::filesystem::path(request.file_path), ec))
            return Result::failure("The sliced file is gone. Slice it again.");

        const std::string name = creality_file_name(request.remote_name);
        PrinterStatus     status;
        const Result      ready = request.start ? wait_until_ready(request, name, cancelled, status) :
                                                  check_ready_for(read_status(false), name, false);
        if (!ready.ok)
            return ready;
        // Asked again although the websocket was checked: the file goes over a connection of its own.
        if (is_other_printer())
            return Result::failure(OTHER_PRINTER_MESSAGE);

        const Result uploaded = upload(request, name, progress, cancelled);
        if (!uploaded.ok || !request.start)
            return uploaded;
        return start_print(request, name, cancelled, start_sent);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: sending to a Creality printer failed: " << e.what();
        return start_sent ? Result::failure_after_start(START_INTERRUPTED_MESSAGE) :
                            Result::failure(std::string("The job couldn't be sent: ") + e.what());
    }
}

CameraInfo CrealityLink::camera() const
{
    if (m_mjpeg_camera)
        return {CameraKind::Mjpeg, "http://" + host() + ":" + std::to_string(K1_CAMERA_PORT) + "/?action=stream"};
    return {CameraKind::WebRtc, {}};
}

Result CrealityLink::camera_answer(const std::string& offer_sdp, std::string& answer_sdp, const std::atomic<bool>& cancelled)
{
    if (m_other_printer)
        return Result::failure(OTHER_PRINTER_MESSAGE);
    try {
        const std::string address     = host();
        const std::string lan_address = lan_address_toward(address, m_ports.camera);
        const std::string offer       = encode_creality_offer(prepare_creality_offer(offer_sdp, lan_address));

        unsigned    status = 0;
        std::string body;
        Http        http = Http::post("http://" + address + ":" + std::to_string(m_ports.camera) + "/call/webrtc_local");
        http.header("Content-Type", "text/plain")
            .timeout_connect(CAMERA_CONNECT_SECONDS)
            .timeout_max(CAMERA_ANSWER_SECONDS)
            .size_limit(MAX_CAMERA_ANSWER)
            .set_post_body(offer)
            .on_complete([&](std::string reply, unsigned http_status) {
                status = http_status;
                body   = std::move(reply);
            })
            .on_error([&](std::string, std::string, unsigned http_status) { status = http_status; })
            .on_progress([this, &cancelled](Http::Progress, bool& cancel) { cancel = cancel || cancelled || m_stopping; })
            .perform_sync();
        if (status == 0)
            return Result::failure("The printer's camera didn't answer.");
        if (status >= 400)
            return Result::failure("The printer refused the camera connection (HTTP " + std::to_string(status) + ").");
        return decode_creality_answer(body, answer_sdp);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: opening a Creality camera failed: " << e.what();
        return Result::failure(std::string("The camera couldn't be opened: ") + e.what());
    }
}

std::unique_ptr<PrinterLink> make_creality_link(const PrinterRecord& record) { return std::make_unique<CrealityLink>(record); }

std::vector<DiscoveredPrinter> discover_creality(const std::atomic<bool>& cancelled)
{
    std::vector<DiscoveredPrinter> printers;
    if (cancelled)
        return printers;
    try {
        // The scan itself can't be interrupted, it takes five seconds and up to four more per printer.
        for (const CrealityHost& host : CrealityHostDiscovery::scan(true)) {
            DiscoveredPrinter printer;
            printer.kind   = LinkKind::Creality;
            printer.name   = host.hostname.empty() ? host.ip : host.hostname;
            printer.model  = host.model_name.empty() ? host.model_code : host.model_name;
            printer.host   = host.ip;
            printer.serial = host.mac;
            printers.push_back(std::move(printer));
        }
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: looking for Creality printers failed: " << e.what();
    }
    return cancelled ? std::vector<DiscoveredPrinter>() : printers;
}

} // namespace Slic3r::Fleet
