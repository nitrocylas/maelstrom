// Flashforge Creator 5 Pro over its local HTTP API (port 8898). The protocol is undocumented, what we
// know comes from other people's clients. The printer answers "Success" to commands it doesn't even
// know, so nothing here counts as done until /detail shows it.

#include "FlashforgeLink.hpp"
#include "PrinterErrors.hpp"
#include "PrinterSettings.hpp"
#include "SpoolEdit.hpp"

#include "slic3r/Utils/Http.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/multicast.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <exception>
#include <iterator>
#include <map>
#include <set>
#include <thread>
#include <utility>

#ifdef _WIN32
    #include <iphlpapi.h> // after asio, which pulls in winsock2
    #ifdef _MSC_VER
        #pragma comment(lib, "iphlpapi.lib")
    #endif
#else
    #include <ifaddrs.h>
    #include <net/if.h>
    #include <netinet/in.h>
#endif

namespace Slic3r::Fleet {

using json = nlohmann::json;
namespace asio = boost::asio;
using udp = asio::ip::udp;

namespace {

constexpr int CODE_OK           = 0;
constexpr int CODE_WRONG_CODE   = 1;
constexpr int CODE_BUSY         = 2;
constexpr int CODE_FILE_MISSING = 3;
constexpr int CODE_BAD_REQUEST  = -1;
constexpr int CODE_LAN_OFF      = -2;

constexpr long        CONNECT_TIMEOUT_S = 3;
constexpr long        REQUEST_TIMEOUT_S = 8;
constexpr std::size_t MAX_REPLY_BYTES   = 256 * 1024; // a real /detail is a few kB

// An upload has no total limit, big files over Wi-Fi take as long as they take. It has to keep moving though.
constexpr std::chrono::seconds UPLOAD_STALL_LIMIT{90};

// One client author suspects the printer locks you out after repeated wrong codes (not checked on a
// real printer), so a refused code isn't retried on every poll. Saving a new code makes a new link anyway.
constexpr std::chrono::minutes WRONG_CODE_HOLD{10};
constexpr std::chrono::seconds LAN_OFF_HOLD{30};

// Chamber temperature is -108 on a machine without the sensor.
constexpr double NO_SENSOR_BELOW = -50;

// Sources disagree on whether the camera needs this first. Not checked on a real printer.
constexpr bool OPEN_CAMERA_WHEN_ONLINE = true;

// The printer doesn't report its limits, these are from Flashforge's data sheet for the Creator 5 series.
constexpr double MAX_NOZZLE = 320, MAX_BED = 120, MAX_CHAMBER = 65;
constexpr double MIN_SPEED = 10, MAX_SPEED = 200; // percent
constexpr double MAX_HEIGHT_OFFSET = 0.5;         // mm, up or down. More than that is a levelling problem
constexpr int    CREATOR_5_PRO     = 41;          // "pid". The plain Creator 5 measures its chamber but can't heat it

// One command carries several settings. From the reverse engineered firmware 1.9.2:
// github.com/Parallel-7/flashforge-api-docs, endpoints_creator5_1.9.2.yaml
constexpr double KEEP_AS_IT_IS   = -200;
constexpr double NO_HEIGHT_OFFSET = -100; // 0 isn't documented to take an offset away again

// Used both in /detail and in the command.
constexpr const char* LIGHT_ON  = "open";
constexpr const char* LIGHT_OFF = "close";

constexpr const char* WRONG_CODE_MESSAGE = "The printer refused the serial number or check code. Copy both again from the printer's network "
                                           "settings screen. Capital and small letters matter in the check code.";
constexpr const char* LAN_OFF_MESSAGE     = "LAN mode is off on the printer. Turn on LAN Only mode in the network settings on its screen.";
constexpr const char* CLEAR_PLATE_MESSAGE = "The last print is still on the plate. Take it off and confirm that the plate is clear.";
constexpr const char* CANCELLED_MESSAGE   = "Cancelled.";
constexpr const char* NOT_STARTED         = " The file is on the printer but wasn't started.";

struct StateName
{
    const char*  raw;
    PrinterState state;
    const char*  message;
};

constexpr StateName STATES[] = {
    {"ready", PrinterState::Idle, ""},
    {"busy", PrinterState::Busy, "The printer is busy."},
    {"calibrate_doing", PrinterState::Preparing, "Calibrating"},
    {"heating", PrinterState::Preparing, "Heating up"},
    {"printing", PrinterState::Printing, ""},
    {"pausing", PrinterState::Busy, "Pausing"},
    {"pause", PrinterState::Paused, ""},
    {"canceling", PrinterState::Busy, "Cancelling"},
    {"cancel", PrinterState::Finished, "The last print was cancelled. Take what is there off and confirm that the plate is clear."},
    {"completed", PrinterState::Finished, CLEAR_PLATE_MESSAGE},
    {"downloading", PrinterState::Preparing, "Downloading a print"},
    {"loading", PrinterState::Preparing, "Loading"},
    {"cloud_slicing", PrinterState::Preparing, "Slicing in the cloud"},
    {"sending", PrinterState::Preparing, "Receiving a print"},
    {"unzipping", PrinterState::Preparing, "Unpacking the print"},
};

// Unzipping is left out on purpose: that step can still fail, and then nothing prints.
bool is_running_job(const std::string& raw)
{
    return raw == "heating" || raw == "calibrate_doing" || raw == "printing" || raw == "pausing" || raw == "pause";
}

const json& member(const json& object, const char* key)
{
    static const json missing(nullptr);
    if (!object.is_object())
        return missing;
    const auto it = object.find(key);
    return it == object.end() ? missing : *it;
}

// Firmware versions disagree on what is a number and what is a string.
std::optional<double> number(const json& value)
{
    if (value.is_number())
        return value.get<double>();
    if (value.is_boolean())
        return value.get<bool>() ? 1. : 0.;
    if (value.is_string()) {
        // json does the parsing because std::stod follows the GUI's decimal comma
        const json parsed = json::parse(boost::trim_copy(value.get<std::string>()), nullptr, false);
        if (parsed.is_number())
            return parsed.get<double>();
    }
    return std::nullopt;
}

double number_or(const json& value, double fallback) { return number(value).value_or(fallback); }

int integer_or(const json& value, int fallback)
{
    constexpr double LIMIT  = 1e9; // keeps the cast defined whatever the printer sends
    const auto       parsed = number(value);
    return parsed ? static_cast<int>(std::clamp(*parsed, -LIMIT, LIMIT)) : fallback;
}

std::string text(const json& value) { return value.is_string() ? boost::trim_copy(value.get<std::string>()) : std::string(); }

std::string error_code_text(const json& value)
{
    const std::string code = value.is_number_integer() ? std::to_string(value.get<long long>()) : text(value);
    return code == "0" ? std::string() : code;
}

std::string describe_code(int code, const std::string& message)
{
    switch (code) {
    case CODE_WRONG_CODE: return WRONG_CODE_MESSAGE;
    case CODE_LAN_OFF: return LAN_OFF_MESSAGE;
    case CODE_BUSY: return "The printer is busy.";
    case CODE_FILE_MISSING: return "The printer can't find the uploaded file.";
    case CODE_BAD_REQUEST: return "The printer didn't understand the request. Its firmware may be too old or too new.";
    default: return "The printer reported error " + std::to_string(code) + (message.empty() ? "." : ": " + message);
    }
}

struct Reply
{
    bool        answered = false; // got JSON with a result code in it
    int         code = 0;
    std::string message;
    std::string body;
};

Reply read_reply(std::string body)
{
    Reply       reply;
    const json  parsed = json::parse(body, nullptr, false);
    const json& code   = member(parsed, member(parsed, "code").is_null() ? "err" : "code");
    reply.answered = number(code).has_value();
    reply.code     = integer_or(code, CODE_OK);
    reply.message  = text(member(parsed, "message"));
    reply.body     = std::move(body);
    return reply;
}

std::string endpoint(const std::string& host, unsigned short port, const char* path)
{
    return "http://" + host + ":" + std::to_string(port) + path;
}

Reply post_json(const std::string& url, const json& request, const std::atomic<bool>& stopping)
{
    Reply reply;
    auto  http = Http::post(url);
    http.header("Content-Type", "application/json")
        .timeout_connect(CONNECT_TIMEOUT_S)
        .timeout_max(REQUEST_TIMEOUT_S)
        .size_limit(MAX_REPLY_BYTES)
        .set_post_body(request.dump(-1, ' ', false, json::error_handler_t::replace))
        .on_complete([&reply](std::string body, unsigned) { reply = read_reply(std::move(body)); })
        .on_error([&reply](std::string body, std::string, unsigned) { reply = read_reply(std::move(body)); })
        .on_progress([&stopping](Http::Progress, bool& cancel) { cancel = stopping; })
        .perform_sync();
    return reply;
}

// The page puts this in an <img>, so only take something that looks like a plain http address.
std::string usable_camera_url(const std::string& url)
{
    const bool clean = std::none_of(url.begin(), url.end(),
                                    [](unsigned char c) { return c <= 0x20 || c == '"' || c == '\'' || c == '<' || c == '>'; });
    return clean && boost::istarts_with(url, "http://") ? url : std::string();
}

// The two states in which it holds every new job back until the plate was confirmed.
bool waits_for_plate(const std::string& raw) { return raw == "completed" || raw == "cancel"; }

// Every command goes to /control in this wrapping.
json control_request(const std::string& serial, const std::string& check_code, const char* command, json args)
{
    json request;
    request["serialNumber"]    = serial;
    request["checkCode"]       = check_code;
    request["payload"]["cmd"]  = command;
    request["payload"]["args"] = std::move(args);
    return request;
}

std::vector<Setting> read_settings(const json& detail, const PrinterStatus& status)
{
    std::vector<Setting> found;
    const auto add = [&found, &detail](SettingKind kind, const char* field, double min, double max) {
        if (const auto value = number(member(detail, field)))
            found.push_back({kind, 0, *value, min, max, {}});
    };
    for (std::size_t i = 0; i < status.nozzles.size(); ++i)
        found.push_back({SettingKind::Nozzle, static_cast<int>(i), status.nozzles[i].target, 0, MAX_NOZZLE, {}});
    add(SettingKind::Bed, "platTargetTemp", 0, MAX_BED);
    if (status.chamber && integer_or(member(detail, "pid"), 0) == CREATOR_5_PRO)
        add(SettingKind::Chamber, "chamberTargetTemp", 0, MAX_CHAMBER);
    // One command carries speed, fans and height, and the speed only has a real value during a print.
    if (status.state == PrinterState::Printing || status.state == PrinterState::Paused) {
        add(SettingKind::Speed, "printSpeedAdjust", MIN_SPEED, MAX_SPEED);
        add(SettingKind::PartFan, "coolingFanSpeed", 0, 100);
        add(SettingKind::ChamberFan, "chamberFanSpeed", 0, 100);
        add(SettingKind::HeightOffset, "zAxisCompensation", -MAX_HEIGHT_OFFSET, MAX_HEIGHT_OFFSET);
    }
    return found;
}

// The spool could have been swapped while the slice was running or the file went out, so this looks at the slots as they are now.
std::string pairing_problem(const std::vector<SlotAssignment>& assignments, const std::vector<FilamentSlot>& slots)
{
    // Without mappings the printer quietly prints filament N from slot N.
    if (assignments.empty())
        return "No filament slots were picked for this print.";

    std::set<int> used_slots, used_filaments;
    for (const SlotAssignment& assignment : assignments) {
        const int         index     = assignment.slot.index;
        const std::string slot_name = "Slot " + std::to_string(index);
        const auto slot = std::find_if(slots.begin(), slots.end(), [index](const FilamentSlot& s) { return s.index == index; });
        if (slot == slots.end())
            return slot_name + " doesn't exist on this printer.";
        if (!slot->loaded)
            return slot_name + " is empty now. Check the filament pairing.";
        if (!boost::iequals(slot->material, assignment.slot.material))
            return slot_name + " now holds " + (slot->material.empty() ? std::string("an unknown material") : slot->material) +
                   ". Check the filament pairing.";
        // Both come from the same parser. Empty only means that the printer didn't say.
        if (!slot->color.empty() && !assignment.slot.color.empty() && slot->color != assignment.slot.color)
            return slot_name + " holds another colour now. Check the filament pairing.";
        if (!used_slots.insert(index).second)
            return slot_name + " is picked for two filaments.";
        if (assignment.filament.index < 0 || !used_filaments.insert(assignment.filament.index).second)
            return "A filament is paired twice. Check the filament pairing.";
    }
    return {};
}

std::string remote_file_name(const std::string& name)
{
    if (name.empty())
        return "print.gcode.3mf";
    if (boost::iends_with(name, ".3mf"))
        return name;
    return name + (boost::iends_with(name, ".gcode") ? ".3mf" : ".gcode.3mf");
}

constexpr unsigned short DISCOVERY_PORT           = 48899;
constexpr unsigned short DISCOVERY_MULTICAST_PORT = 19000;
constexpr const char*    DISCOVERY_MULTICAST      = "225.0.0.9";

// Same probe Utils/Flashforge.cpp sends. The printer reportedly doesn't look at it.
constexpr std::array<unsigned char, 20> DISCOVERY_PROBE = {0x77, 0x77, 0x77, 0x2e, 0x75, 0x73, 0x72, 0x22, 0x65, 0x36, 0xc0};

constexpr std::size_t NAME_OFFSET     = 0x00;
constexpr std::size_t VENDOR_OFFSET   = 0x86;
constexpr std::size_t PRODUCT_OFFSET  = 0x88;
constexpr std::size_t SERIAL_OFFSET   = 0x92;
constexpr std::size_t TEXT_SIZE       = 128;
constexpr std::size_t MIN_PACKET_SIZE = 0xC4;
constexpr std::size_t PACKET_BUFFER   = 512; // real ones are 276

constexpr int FLASHFORGE_VENDOR     = 0x2B71;
constexpr int CREATOR_5_PRODUCT     = 40;
constexpr int CREATOR_5_PRO_PRODUCT = 41;

constexpr int                       PROBE_ROUNDS = 3; // UDP over Wi-Fi drops some
constexpr std::chrono::milliseconds PROBE_INTERVAL{600};
constexpr std::chrono::milliseconds DISCOVERY_TIME{2500};
constexpr std::chrono::milliseconds DISCOVERY_IDLE{25};
constexpr int                       MAX_PACKETS_PER_PASS = 32;
constexpr std::size_t               MAX_FOUND            = 64;

std::string packet_text(const unsigned char* data, std::size_t size)
{
    const std::string raw(data, std::find(data, data + size, static_cast<unsigned char>(0)));
    // These bytes can be anything, and bad UTF-8 would throw later when the page gets its JSON.
    const std::string clean = json(raw).dump(-1, ' ', false, json::error_handler_t::replace);
    return boost::trim_copy(json::parse(clean).get<std::string>());
}

struct Adapter
{
    asio::ip::address_v4 address;
    unsigned             prefix_bits;
};

std::vector<Adapter> network_adapters()
{
    std::vector<Adapter> adapters;
#ifdef _WIN32
    constexpr ULONG FLAGS = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    constexpr int   ATTEMPTS = 3; // the list can grow between two calls, e.g. while a VPN connects

    std::vector<unsigned char> buffer;
    ULONG                      size   = 16 * 1024;
    ULONG                      result = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < ATTEMPTS && result == ERROR_BUFFER_OVERFLOW; ++attempt) {
        buffer.resize(size);
        result = ::GetAdaptersAddresses(AF_INET, FLAGS, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    }
    if (result != NO_ERROR) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: can't list the network adapters, error " << result;
        return adapters;
    }
    for (auto* adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter != nullptr; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
            continue;
        for (auto* unicast = adapter->FirstUnicastAddress; unicast != nullptr; unicast = unicast->Next) {
            const auto* address = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
            if (address != nullptr && address->sin_family == AF_INET)
                adapters.push_back({asio::ip::address_v4(ntohl(address->sin_addr.s_addr)), unicast->OnLinkPrefixLength});
        }
    }
#else
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0)
        return adapters;
    for (const ifaddrs* entry = list; entry != nullptr; entry = entry->ifa_next) {
        if (entry->ifa_addr == nullptr || entry->ifa_netmask == nullptr || entry->ifa_addr->sa_family != AF_INET ||
            (entry->ifa_flags & IFF_UP) == 0 || (entry->ifa_flags & IFF_LOOPBACK) != 0)
            continue;
        const auto* address = reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
        const auto* netmask = reinterpret_cast<const sockaddr_in*>(entry->ifa_netmask);
        unsigned    prefix  = 0;
        for (std::uint32_t mask = ntohl(netmask->sin_addr.s_addr); mask != 0; mask <<= 1)
            ++prefix;
        adapters.push_back({asio::ip::address_v4(ntohl(address->sin_addr.s_addr)), prefix});
    }
    ::freeifaddrs(list);
#endif
    return adapters;
}

struct Probe
{
    udp::socket                socket;
    std::vector<udp::endpoint> targets;
};

// One socket per adapter, bound to its address. With a single socket Windows picks the adapter for
// a broadcast, and on a PC with Hyper-V it picked the virtual switch, where there is no printer.
std::vector<Probe> open_probes(asio::io_context& io)
{
    constexpr unsigned POINT_TO_POINT_BITS = 31; // VPN style adapters have no broadcast address

    std::vector<Probe> probes;
    for (const Adapter& adapter : network_adapters()) {
        udp::socket               socket(io);
        boost::system::error_code ec;
        socket.open(udp::v4(), ec);
        if (!ec)
            socket.set_option(asio::socket_base::broadcast(true), ec);
        if (!ec)
            socket.bind(udp::endpoint(adapter.address, 0), ec);
        if (!ec)
            socket.non_blocking(true, ec);
        if (ec) {
            BOOST_LOG_TRIVIAL(info) << "Fleet: not looking for printers on one adapter: " << ec.message();
            continue;
        }

        std::vector<udp::endpoint> targets;
        targets.emplace_back(asio::ip::address_v4::broadcast(), DISCOVERY_PORT);
        if (adapter.prefix_bits < POINT_TO_POINT_BITS)
            targets.emplace_back(asio::ip::address_v4(flashforge_broadcast(adapter.address.to_uint(), adapter.prefix_bits)), DISCOVERY_PORT);
        socket.set_option(asio::ip::multicast::outbound_interface(adapter.address), ec);
        if (!ec)
            targets.emplace_back(asio::ip::make_address_v4(DISCOVERY_MULTICAST), DISCOVERY_MULTICAST_PORT);
        probes.push_back({std::move(socket), std::move(targets)});
    }
    return probes;
}

void collect_answers(Probe& probe, std::map<std::string, DiscoveredPrinter>& found)
{
    std::array<unsigned char, PACKET_BUFFER> packet;
    for (int count = 0; count < MAX_PACKETS_PER_PASS && found.size() < MAX_FOUND; ++count) {
        udp::endpoint             sender;
        boost::system::error_code ec;
        const std::size_t         size = probe.socket.receive_from(asio::buffer(packet), sender, 0, ec);
        if (ec == asio::error::would_block || ec == asio::error::try_again)
            return;
        // Windows reports "connection reset" here when some other device refused the probe. Real answers can be queued behind it.
        if (ec)
            continue;
        if (auto printer = parse_flashforge_discovery(packet.data(), size, sender.address().to_string())) {
            const std::string key = printer->serial.empty() ? printer->host : printer->serial;
            found.emplace(key, std::move(*printer));
        }
    }
}

} // namespace

FlashforgeDetail parse_flashforge_detail(const std::string& body)
{
    constexpr std::size_t MAX_NOZZLES = 8;
    constexpr std::size_t MAX_SLOTS   = 16;

    FlashforgeDetail result;
    PrinterStatus&   status = result.status;
    const json       reply  = json::parse(body, nullptr, false);
    const json&      detail = member(reply, "detail");
    if (!number(member(reply, "code")) && !detail.is_object())
        return result;

    result.code = integer_or(member(reply, "code"), CODE_OK);
    if (result.code != CODE_OK) {
        result.answered = true;
        status.state    = result.code == CODE_WRONG_CODE || result.code == CODE_LAN_OFF ? PrinterState::NeedsAuth : PrinterState::Busy;
        status.message  = describe_code(result.code, text(member(reply, "message")));
        return result;
    }
    if (!detail.is_object())
        return result;

    result.answered   = true;
    result.raw_state  = text(member(detail, "status"));
    result.camera_url = usable_camera_url(text(member(detail, "cameraStreamUrl")));

    const auto known = std::find_if(std::begin(STATES), std::end(STATES), [&result](const StateName& s) { return result.raw_state == s.raw; });
    if (known != std::end(STATES)) {
        status.state   = known->state;
        status.message = known->message;
    } else {
        status.state   = result.raw_state == "error" ? PrinterState::Error : PrinterState::Busy;
        status.message = result.raw_state.empty() ? "The printer didn't say what it is doing." : "The printer says: " + result.raw_state;
    }
    status.plate_waiting     = waits_for_plate(result.raw_state);
    status.last_print_failed = result.raw_state == "cancel"; // it counts as finished, but nothing got done
    // A clog pauses the print and only shows up here, so the code is kept whatever the state is.
    set_printer_error(status, LinkKind::Flashforge, error_code_text(member(detail, "errorCode")));
    if (status.state == PrinterState::Error || (status.state == PrinterState::Paused && !status.error_code.empty()))
        status.message = describe_printer_error(status);

    if (status.state != PrinterState::Idle) {
        status.job_name = text(member(detail, "printFileName"));
        status.progress = std::clamp(number_or(member(detail, "printProgress"), 0.), 0., 1.);
        // Until the job really runs, the layer is still the last one of the job before it.
        if (number_or(member(detail, "printDuration"), 0.) > 0.) {
            status.layer        = std::max(0, integer_or(member(detail, "printLayer"), 0));
            status.total_layers = std::max(0, integer_or(member(detail, "targetPrintLayer"), 0));
        }
    }
    // Frozen while it heats or is paused, which would make the finish time slide.
    if (status.state == PrinterState::Printing)
        status.seconds_left = std::max(-1, integer_or(member(detail, "estimatedTime"), -1));

    const json& temps   = member(detail, "nozzleTemps");
    const json& targets = member(detail, "nozzleTargetTemps");
    if (temps.is_array()) {
        for (std::size_t i = 0; i < temps.size() && i < MAX_NOZZLES; ++i) {
            Temperature nozzle;
            nozzle.current = number_or(temps[i], 0.);
            if (targets.is_array() && i < targets.size())
                nozzle.target = number_or(targets[i], 0.);
            status.nozzles.push_back(nozzle);
        }
    }
    status.bed.current = number_or(member(detail, "platTemp"), 0.);
    status.bed.target  = number_or(member(detail, "platTargetTemp"), 0.);
    const double chamber = number_or(member(detail, "chamberTemp"), NO_SENSOR_BELOW);
    if (chamber > NO_SENSOR_BELOW)
        status.chamber = Temperature{chamber, std::max(0., number_or(member(detail, "chamberTargetTemp"), 0.))};

    const json& slots = member(member(detail, "matlStationInfo"), "slotInfos");
    if (slots.is_array()) {
        for (const json& entry : slots) {
            if (!entry.is_object() || status.slots.size() >= MAX_SLOTS)
                continue;
            FilamentSlot slot;
            slot.index    = integer_or(member(entry, "slotId"), static_cast<int>(status.slots.size()) + 1);
            slot.label    = "Slot " + std::to_string(slot.index);
            slot.loaded   = number_or(member(entry, "hasFilament"), 0.) != 0.;
            slot.material = text(member(entry, "materialName"));
            slot.name     = slot.material;
            slot.editable = slot.loaded;
            slot.color    = normalize_color(text(member(entry, "materialColor")));
            status.slots.push_back(std::move(slot));
        }
    }
    status.slots_known = !status.slots.empty();

    const std::string light = text(member(detail, "lightStatus"));
    if (light == LIGHT_ON || light == LIGHT_OFF)
        status.light = light == LIGHT_ON;
    status.settings  = read_settings(detail, status);
    return result;
}

json flashforge_setting_payload(const FlashforgeDetail& now, SettingKind kind, int index, double value)
{
    // Repeating what /detail said a moment ago could cool the nozzle a colour change has just started to heat.
    const auto value_of = [&](SettingKind other, int other_index = 0) {
        return other == kind && other_index == index ? value : KEEP_AS_IT_IS;
    };

    // The names are what Flash Studio's own FlashNetwork.dll puts on the wire.
    json payload;
    json args;
    if (kind == SettingKind::Nozzle || kind == SettingKind::Bed || kind == SettingKind::Chamber) {
        json nozzles = json::array();
        for (std::size_t i = 0; i < now.status.nozzles.size(); ++i)
            nozzles.push_back(value_of(SettingKind::Nozzle, static_cast<int>(i)));
        args["platform"]    = value_of(SettingKind::Bed);
        args["chamber"]     = value_of(SettingKind::Chamber);
        args["rightNozzle"] = nozzles.empty() ? KEEP_AS_IT_IS : nozzles[0].get<double>();
        args["leftNozzle"]  = nozzles.size() < 2 ? KEEP_AS_IT_IS : nozzles[1].get<double>();
        args["nozzles"]     = std::move(nozzles);
        payload["cmd"]      = "temperatureCtl_cmd";
    } else {
        args["zAxisCompensation"] = kind == SettingKind::HeightOffset && value == 0 ? NO_HEIGHT_OFFSET : value_of(SettingKind::HeightOffset);
        args["speed"]             = value_of(SettingKind::Speed);
        args["chamberFan"]        = value_of(SettingKind::ChamberFan);
        args["coolingFan"]        = value_of(SettingKind::PartFan);
        args["coolingLeftFan"]    = KEEP_AS_IT_IS;
        payload["cmd"]            = "printerCtl_cmd";
    }
    payload["args"] = std::move(args);
    return payload;
}

std::optional<DiscoveredPrinter> parse_flashforge_discovery(const unsigned char* data, std::size_t size, const std::string& host)
{
    if (data == nullptr || size < MIN_PACKET_SIZE)
        return std::nullopt;

    const auto big_endian = [data](std::size_t offset) { return (data[offset] << 8) | data[offset + 1]; };

    DiscoveredPrinter printer;
    printer.kind       = LinkKind::Flashforge;
    printer.host       = host;
    printer.name       = packet_text(data + NAME_OFFSET, TEXT_SIZE);
    printer.serial     = packet_text(data + SERIAL_OFFSET, std::min(TEXT_SIZE, size - SERIAL_OFFSET));
    printer.needs_code = true;
    if (printer.name.empty() && printer.serial.empty())
        return std::nullopt;

    const int product = big_endian(VENDOR_OFFSET) == FLASHFORGE_VENDOR ? big_endian(PRODUCT_OFFSET) : 0;
    printer.model     = product == CREATOR_5_PRO_PRODUCT ? "Creator 5 Pro" : product == CREATOR_5_PRODUCT ? "Creator 5" : "Flashforge";
    if (printer.name.empty())
        printer.name = printer.model;
    return printer;
}

nlohmann::json flashforge_material_mappings(const std::vector<SlotAssignment>& assignments)
{
    json mappings = json::array();
    for (const SlotAssignment& assignment : assignments) {
        json entry;
        entry["toolId"]            = assignment.filament.index;
        entry["slotId"]            = assignment.slot.index;
        entry["materialName"]      = assignment.slot.material;
        entry["toolMaterialColor"] = assignment.filament.color;
        entry["slotMaterialColor"] = assignment.slot.color;
        mappings.push_back(std::move(entry));
    }
    return mappings;
}

std::uint32_t flashforge_broadcast(std::uint32_t address, unsigned prefix_bits)
{
    constexpr unsigned ADDRESS_BITS = 32;
    return prefix_bits >= ADDRESS_BITS ? address : address | (0xFFFFFFFFu >> prefix_bits);
}

std::vector<DiscoveredPrinter> discover_flashforge(const std::atomic<bool>& cancelled)
{
    using Clock = std::chrono::steady_clock;
    std::map<std::string, DiscoveredPrinter> found; // by serial: one printer can answer on several adapters
    try {
        asio::io_context   io;
        std::vector<Probe> probes = open_probes(io);
        const auto         start  = Clock::now();
        int                rounds = 0;
        while (!probes.empty() && !cancelled && Clock::now() - start < DISCOVERY_TIME) {
            if (rounds < PROBE_ROUNDS && Clock::now() - start >= rounds * PROBE_INTERVAL) {
                ++rounds;
                for (Probe& probe : probes) {
                    for (const udp::endpoint& target : probe.targets) {
                        boost::system::error_code ec; // an adapter that can't send must not stop the others
                        probe.socket.send_to(asio::buffer(DISCOVERY_PROBE), target, 0, ec);
                    }
                }
            }
            for (Probe& probe : probes)
                collect_answers(probe, found);
            std::this_thread::sleep_for(DISCOVERY_IDLE);
        }
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: Flashforge discovery stopped: " << e.what();
    }

    std::vector<DiscoveredPrinter> printers;
    for (auto& entry : found)
        printers.push_back(std::move(entry.second));
    return printers;
}

FlashforgeLink::FlashforgeLink(const PrinterRecord& record, FlashforgeOptions options)
    : m_name(record.name.empty() ? std::string("the printer") : record.name)
    , m_serial(boost::trim_copy(record.serial))
    , m_check_code(boost::trim_copy(record.access_code))
    , m_options(std::move(options))
    , m_host(boost::trim_copy(record.host))
{}

std::string FlashforgeLink::host() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_host;
}

PrinterStatus FlashforgeLink::poll()
{
    try {
        if (Clock::now() < m_hold_until)
            return m_refused;
        return read_detail().status;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: Flashforge poll failed: " << e.what();
        PrinterStatus status;
        status.message = "Couldn't read the printer's status.";
        return status;
    }
}

FlashforgeDetail FlashforgeLink::fetch_detail()
{
    const std::string address = host();
    if (address.empty())
        return {};
    const json request = {{"serialNumber", m_serial}, {"checkCode", m_check_code}};
    return parse_flashforge_detail(post_json(endpoint(address, m_options.port, "/detail"), request, m_stopping).body);
}

FlashforgeDetail FlashforgeLink::read_detail()
{
    FlashforgeDetail detail;
    if (m_serial.empty() || m_check_code.empty()) {
        detail.status.state   = PrinterState::NeedsAuth;
        detail.status.message = "Enter the serial number and check code. Both are on the printer's network settings screen.";
        return detail;
    }

    detail = fetch_detail();
    // A refused code can also mean another Flashforge has the old address now.
    if (!detail.answered || detail.code == CODE_WRONG_CODE) {
        const std::string found = look_up_host();
        // Found where we already asked: worth a second try after silence, but not after a refusal.
        if (!found.empty() && (!detail.answered || found != host())) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_host != found) {
                    BOOST_LOG_TRIVIAL(info) << "Fleet: a Flashforge printer moved from " << m_host << " to " << found;
                    m_host = found;
                    m_camera_url.clear(); // it has the old address in it
                }
            }
            detail = fetch_detail();
        }
    }
    if (!detail.answered) {
        detail.status.state   = PrinterState::Offline;
        detail.status.message = "No answer from " + m_name + ". Check that it is switched on and on the same network as this PC.";
    }
    remember(detail);
    return detail;
}

std::string FlashforgeLink::look_up_host()
{
    if (!m_options.discover || (m_last_lookup && Clock::now() - *m_last_lookup < m_options.lookup_interval))
        return {};
    const std::vector<DiscoveredPrinter> printers = m_options.discover(m_stopping);
    m_last_lookup = Clock::now();
    for (const DiscoveredPrinter& printer : printers)
        if (boost::iequals(printer.serial, m_serial))
            return printer.host;
    return {};
}

void FlashforgeLink::remember(const FlashforgeDetail& detail)
{
    m_hold_until = {};
    if (detail.status.state == PrinterState::NeedsAuth) {
        m_refused = detail.status;
        if (detail.code == CODE_WRONG_CODE)
            m_hold_until = Clock::now() + WRONG_CODE_HOLD;
        else
            m_hold_until = Clock::now() + LAN_OFF_HOLD;
    }

    const bool online = detail.answered && detail.code == CODE_OK;
    if (online) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_camera_url = detail.camera_url;
        }
        if (OPEN_CAMERA_WHEN_ONLINE && !m_online)
            open_camera();
    }
    m_online = online;
}

void FlashforgeLink::open_camera()
{
    const json  request = control_request(m_serial, m_check_code, "streamCtrl_cmd", {{"action", "open"}});
    const Reply reply = post_json(endpoint(host(), m_options.port, "/control"), request, m_stopping);
    if (!reply.answered || reply.code != CODE_OK)
        BOOST_LOG_TRIVIAL(info) << "Fleet: the Flashforge camera didn't confirm opening, code " << reply.code;
}

CameraInfo FlashforgeLink::camera() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    CameraInfo info;
    if (m_host.empty())
        return info;
    info.kind = CameraKind::Mjpeg;
    info.url  = m_camera_url.empty() ? "http://" + m_host + ":8080/?action=stream" : m_camera_url;
    return info;
}

bool FlashforgeLink::wait_a_moment(const std::atomic<bool>& cancelled) const
{
    constexpr std::chrono::milliseconds SLICE{50}; // how long a cancel can go unnoticed
    const auto until = Clock::now() + m_options.poll_interval;
    while (!cancelled && !m_stopping) {
        const auto now = Clock::now();
        if (now >= until)
            return true;
        std::this_thread::sleep_until(std::min<Clock::time_point>(until, now + SLICE));
    }
    return false;
}

Result FlashforgeLink::control(JobAction action)
{
    try {
        const FlashforgeDetail before = read_detail();
        if (!before.answered || before.code != CODE_OK)
            return Result::failure(before.status.message);

        const PrinterState state = before.status.state;
        const char*        word  = "cancel";
        if (action == JobAction::Pause) {
            word = "pause";
            if (before.raw_state == "pause" || before.raw_state == "pausing")
                return Result::success();
            if (state != PrinterState::Printing && state != PrinterState::Preparing)
                return Result::failure("There is no running print to pause.");
        } else if (action == JobAction::Resume) {
            word = "continue";
            if (state != PrinterState::Paused)
                return Result::failure("There is no paused print to resume.");
        } else if (state == PrinterState::Idle || state == PrinterState::Finished) {
            return Result::failure("There is no print to cancel.");
        }

        const json  request = control_request(m_serial, m_check_code, "jobCtl_cmd", {{"jobID", ""}, {"action", word}});
        const Reply reply = post_json(endpoint(host(), m_options.port, "/control"), request, m_stopping);
        if (reply.answered && reply.code != CODE_OK)
            return Result::failure(describe_code(reply.code, reply.message));

        // No answer is not a no: the command may have arrived and only the reply got lost. /detail knows.
        const auto deadline = Clock::now() + m_options.control_timeout;
        while (Clock::now() < deadline) {
            if (!wait_a_moment(m_stopping))
                return Result::failure(CANCELLED_MESSAGE);
            const std::string raw  = fetch_detail().raw_state;
            bool              done = false;
            switch (action) {
            case JobAction::Pause: done = raw == "pause" || raw == "pausing"; break;
            case JobAction::Resume: done = raw == "printing" || raw == "heating" || raw == "calibrate_doing"; break;
            case JobAction::Cancel: done = raw == "canceling" || raw == "cancel" || raw == "ready"; break;
            }
            if (done)
                return Result::success();
        }
        if (action == JobAction::Resume)
            return Result::failure("The printer hasn't resumed yet. It can take minutes to warm the chamber up again, so check its screen.");
        return Result::failure(std::string("The printer didn't react to the ") + word + " command. Check its screen.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: Flashforge control failed: " << e.what();
        return Result::failure("Couldn't send the command to the printer.");
    }
}

Result FlashforgeLink::set_light(bool on)
{
    try {
        const FlashforgeDetail before = read_detail();
        if (!before.answered || before.code != CODE_OK)
            return Result::failure(before.status.message);
        if (!before.status.light)
            return Result::failure("This printer doesn't report a light.");
        if (before.status.light == on)
            return Result::success();

        const json  request = control_request(m_serial, m_check_code, "lightControl_cmd", {{"status", on ? LIGHT_ON : LIGHT_OFF}});
        const Reply reply   = post_json(endpoint(host(), m_options.port, "/control"), request, m_stopping);
        if (reply.answered && reply.code != CODE_OK)
            return Result::failure(describe_code(reply.code, reply.message));

        const auto deadline = Clock::now() + m_options.light_timeout;
        while (Clock::now() < deadline) {
            if (!wait_a_moment(m_stopping))
                return Result::failure(CANCELLED_MESSAGE);
            if (fetch_detail().status.light == on)
                return Result::success();
        }
        return Result::failure("The light didn't react. Try again, or use the printer's screen.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: switching a Flashforge light failed: " << e.what();
        return Result::failure("Couldn't send the command to the printer.");
    }
}

Result FlashforgeLink::confirm_plate_clear()
{
    try {
        const FlashforgeDetail before = read_detail();
        if (!before.answered || before.code != CODE_OK)
            return Result::failure(before.status.message);
        // Someone tapped it on the screen in the meantime.
        if (before.raw_state == "ready")
            return Result::success();
        if (!waits_for_plate(before.raw_state))
            return Result::failure("The printer isn't waiting for its plate to be cleared right now.");

        const json  request = control_request(m_serial, m_check_code, "stateCtrl_cmd", {{"action", "setClearPlatform"}});
        const Reply reply   = post_json(endpoint(host(), m_options.port, "/control"), request, m_stopping);
        if (reply.answered && reply.code != CODE_OK)
            return Result::failure(describe_code(reply.code, reply.message));

        const auto deadline = Clock::now() + m_options.plate_timeout;
        while (Clock::now() < deadline) {
            if (!wait_a_moment(m_stopping))
                return Result::failure(CANCELLED_MESSAGE);
            const FlashforgeDetail now = fetch_detail();
            if (now.answered && now.code == CODE_OK && !waits_for_plate(now.raw_state))
                return Result::success();
        }
        return Result::failure("The printer still says its plate isn't clear. Confirm it on the printer's screen.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: confirming a clear Flashforge plate failed: " << e.what();
        return Result::failure("Couldn't send the command to the printer.");
    }
}

Result FlashforgeLink::adjust(SettingKind kind, int index, double value)
{
    try {
        const FlashforgeDetail before = read_detail();
        if (!before.answered || before.code != CODE_OK)
            return Result::failure(before.status.message);
        if (const Result allowed = check_setting(before.status, kind, index, value); !allowed.ok)
            return allowed;

        json        payload = flashforge_setting_payload(before, kind, index, value);
        const std::string command = payload["cmd"].get<std::string>();
        const json  request = control_request(m_serial, m_check_code, command.c_str(), std::move(payload["args"]));
        const Reply reply   = post_json(endpoint(host(), m_options.port, "/control"), request, m_stopping);
        if (reply.answered && reply.code != CODE_OK)
            return Result::failure(describe_code(reply.code, reply.message));

        // It says OK to anything, so only /detail counts.
        const auto deadline = Clock::now() + m_options.setting_timeout;
        while (Clock::now() < deadline) {
            if (!wait_a_moment(m_stopping))
                return Result::failure(CANCELLED_MESSAGE);
            if (setting_applied(fetch_detail().status, kind, index, value))
                return Result::success();
        }
        return Result::failure("The printer hasn't taken the new value. Check its screen before trying again.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: changing a Flashforge setting failed: " << e.what();
        return Result::failure("Couldn't send the change to the printer.");
    }
}

Result FlashforgeLink::set_spool(const SpoolEdit& edit)
{
    try {
        const FlashforgeDetail before = read_detail();
        if (!before.answered || before.code != CODE_OK)
            return Result::failure(before.status.message);
        if (const Result allowed = check_spool_edit(LinkKind::Flashforge, before.status, edit); !allowed.ok)
            return allowed;

        json args{{"slot", edit.index}, {"mt", edit.type}, {"rgb", normalize_color(edit.color)}};
        const json  request = control_request(m_serial, m_check_code, "msConfig_cmd", std::move(args));
        const Reply reply   = post_json(endpoint(host(), m_options.port, "/control"), request, m_stopping);
        if (reply.answered && reply.code != CODE_OK)
            return Result::failure(describe_code(reply.code, reply.message));

        const auto deadline = Clock::now() + m_options.setting_timeout;
        while (Clock::now() < deadline) {
            if (!wait_a_moment(m_stopping))
                return Result::failure(CANCELLED_MESSAGE);
            if (spool_edit_applied(LinkKind::Flashforge, fetch_detail().status, edit))
                return Result::success();
        }
        return Result::failure("The printer hasn't taken the new filament. Check the slot on its screen before trying again.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: setting a Flashforge slot failed: " << e.what();
        return Result::failure("Couldn't send the change to the printer.");
    }
}

Result FlashforgeLink::send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled)
{
    bool start_sent = false;
    try {
        if (!boost::iends_with(request.file_path, ".3mf"))
            return Result::failure("This printer needs a .gcode.3mf file, it ignores the filament pairing in plain G-code.");

        const FlashforgeDetail before = read_detail();
        if (!before.answered || before.code != CODE_OK)
            return Result::failure(before.status.message);
        if (request.start) {
            if (before.status.state != PrinterState::Idle)
                return Result::failure(before.status.message.empty() ? std::string("The printer already has a job. Nothing was sent.") :
                                                                       before.status.message);
            if (!request.assignments.empty() && !before.status.slots_known)
                return Result::failure("The printer didn't say what filament is loaded. Nothing was sent. Try again in a moment.");
            const std::string problem = pairing_problem(request.assignments, before.status.slots);
            if (!problem.empty())
                return Result::failure(problem);
        }

        const std::string name     = remote_file_name(request.remote_name);
        const Result      uploaded = upload(request, name, progress, cancelled);
        if (!uploaded.ok || !request.start)
            return uploaded;
        return start_print(request, name, cancelled, start_sent);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: sending to a Flashforge printer failed: " << e.what();
        if (start_sent)
            return Result::failure_after_start("The connection failed while the print was being started. Check the printer, it may still begin.");
        return Result::failure("Something went wrong while sending. Check the printer before trying again.");
    }
}

Result FlashforgeLink::upload(const SendRequest& request, const std::string& name, const Progress& progress, const std::atomic<bool>& cancelled)
{
    const boost::filesystem::path path(request.file_path);
    boost::system::error_code     ec;
    const auto                    size = boost::filesystem::file_size(path, ec);
    if (ec || size == 0)
        return Result::failure("The sliced file is missing or empty.");

    Reply             reply;
    unsigned          http_status = 0;
    std::size_t       sent        = 0;
    bool              stalled     = false;
    bool              aborted     = false;
    Clock::time_point moved       = Clock::now();

    auto http = Http::post(endpoint(host(), m_options.port, "/uploadGcode"));
    http.header("serialNumber", m_serial)
        .header("checkCode", m_check_code)
        .header("fileSize", std::to_string(size))
        .header("printNow", "false")
        .header("levelingBeforePrint", "false") // never on this printer, whatever the job asks for
        .header("flowCalibration", "false")
        .header("firstLayerInspection", "false")
        .header("timeLapseVideo", "false")
        .header("useMatlStation", request.assignments.empty() ? "false" : "true")
        .header("gcodeToolCnt", std::to_string(request.assignments.size()))
        // Base64 of "[]". Real mappings on an upload that doesn't start can leak into a later print.
        .header("materialMappings", "W10=")
        .form_add_file("gcodeFile", path, name)
        .timeout_connect(CONNECT_TIMEOUT_S)
        .size_limit(MAX_REPLY_BYTES)
        .on_complete([&](std::string body, unsigned status) {
            http_status = status;
            reply       = read_reply(std::move(body));
        })
        .on_error([&](std::string body, std::string, unsigned status) {
            http_status = status;
            reply       = read_reply(std::move(body));
        })
        .on_progress([&](Http::Progress now, bool& cancel) {
            if (!aborted) { // Http calls this once more, with zeros, after it gave up
                if (now.ulnow != sent) {
                    sent  = now.ulnow;
                    moved = Clock::now();
                    if (progress && now.ultotal > 0)
                        progress(std::min(1., static_cast<double>(now.ulnow) / static_cast<double>(now.ultotal)));
                }
                stalled = Clock::now() - moved > UPLOAD_STALL_LIMIT;
                aborted = stalled || cancelled || m_stopping;
            }
            cancel = aborted;
        })
        .perform_sync();

    if (stalled)
        return Result::failure("The upload got stuck. Check the printer's network connection and try again.");
    if (aborted)
        return Result::failure(CANCELLED_MESSAGE);
    if (!reply.answered && http_status == 0)
        return Result::failure("The connection broke during the upload. Nothing was started.");
    if (!reply.answered)
        return Result::failure("The printer didn't accept the upload (HTTP " + std::to_string(http_status) + ").");
    if (reply.code != CODE_OK)
        return Result::failure(describe_code(reply.code, reply.message));
    return Result::success();
}

Result FlashforgeLink::start_print(const SendRequest& request, const std::string& name, const std::atomic<bool>& cancelled, bool& start_sent)
{
    json order;
    order["serialNumber"]        = m_serial;
    order["checkCode"]           = m_check_code;
    order["fileName"]            = name; // whether the firmware ever renames an upload is not checked on a real printer
    order["levelingBeforePrint"] = false;
    order["flowCalibration"]     = false;
    order["timeLapseVideo"]      = false;
    order["materialMappings"]    = flashforge_material_mappings(request.assignments);

    const auto ready_by = Clock::now() + m_options.ready_timeout;
    for (bool ordered = false; !ordered;) {
        if (Clock::now() >= ready_by)
            return Result::failure("The file is on the printer, but the printer never became ready to start it. Check its screen.");
        if (!wait_a_moment(cancelled))
            return Result::failure(std::string(CANCELLED_MESSAGE) + NOT_STARTED);
        const FlashforgeDetail detail = fetch_detail();
        if (!detail.answered)
            continue;
        if (detail.status.state == PrinterState::NeedsAuth || detail.status.state == PrinterState::Error)
            return Result::failure(detail.status.message + NOT_STARTED);
        if (is_running_job(detail.raw_state))
            return Result::failure(std::string("The printer started another job in the meantime.") + NOT_STARTED);
        // A reply can come without its slots. That is no reason to call a slot missing, the next one has them.
        if (detail.raw_state != "ready" || !detail.status.slots_known)
            continue;
        const std::string problem = pairing_problem(request.assignments, detail.status.slots);
        if (!problem.empty())
            return Result::failure(problem + NOT_STARTED);
        if (cancelled || m_stopping)
            return Result::failure(std::string(CANCELLED_MESSAGE) + NOT_STARTED);

        start_sent        = true;
        const Reply reply = post_json(endpoint(host(), m_options.port, "/printGcode"), order, m_stopping);
        // Any answer but OK is a clear no, so nothing is on its way then.
        start_sent = !reply.answered || reply.code == CODE_OK;
        if (reply.answered && reply.code == CODE_BUSY)
            continue; // still unpacking, even though it said ready
        if (reply.answered && reply.code != CODE_OK)
            return Result::failure(describe_code(reply.code, reply.message));
        // Without an answer the order may still have arrived. Sending it twice is worse than checking.
        ordered = true;
    }

    std::string error;
    const auto  seen_by = Clock::now() + m_options.start_timeout;
    while (Clock::now() < seen_by) {
        if (!wait_a_moment(cancelled))
            return Result::failure_after_start("The printer was already told to start. Check it, and cancel the print there if you don't want it.");
        const FlashforgeDetail detail = fetch_detail();
        if (!detail.answered)
            continue;
        if (is_running_job(detail.raw_state))
            return Result::success();
        if (detail.status.state == PrinterState::Error)
            return Result::failure_after_start(detail.status.message);
        error = detail.status.error_code.empty() ? std::string() : " " + describe_printer_error(detail.status);
    }
    return Result::failure_after_start("The printer never started the print." + error + " The file is on the printer, check its screen.");
}

std::unique_ptr<PrinterLink> make_flashforge_link(const PrinterRecord& record) { return std::make_unique<FlashforgeLink>(record); }

} // namespace Slic3r::Fleet
