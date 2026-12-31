#include "BambuLink.hpp"
#include "NozzleSides.hpp"
#include "PrinterErrors.hpp"
#include "PrinterSettings.hpp"

#include "BambuFtps.hpp"
#include "HostLookup.hpp"
#include "MqttCodec.hpp"
#include "PictureJpeg.hpp"
#include "RtspCamera.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/multicast.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/write.hpp>

#include <openssl/ssl.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/log/trivial.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>

namespace Slic3r::Fleet {

namespace net = boost::asio;
namespace ssl = boost::asio::ssl;
using json    = nlohmann::json;

namespace {

using Clock = std::chrono::steady_clock;
using tcp   = net::ip::tcp;
using udp   = net::ip::udp;
using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr char           PRINTER_USER[]     = "bblp";
constexpr unsigned short MQTT_PORT          = 8883;
constexpr std::uint16_t  KEEP_ALIVE_SECONDS = 120; // long enough for the slow polling while the Fleet page is closed
constexpr seconds        PING_AFTER{20};           // silence in either direction
constexpr seconds        PING_WAIT{5};
constexpr std::size_t    MAX_PACKET     = 256 * 1024; // a full report is some tens of KB
constexpr int            MAX_JSON_DEPTH = 16;

constexpr seconds      CONNECT_TIMEOUT{5};
constexpr seconds      HANDSHAKE_TIMEOUT{8};
constexpr seconds      WRITE_TIMEOUT{5};
constexpr seconds      ANSWER_TIMEOUT{5};
constexpr milliseconds WAIT_SLICE{100}; // how quickly a blocked call notices stop()
constexpr milliseconds DRAIN_QUIET{30}; // nothing for this long = we have read all there was
constexpr seconds      DRAIN_LIMIT{2};

constexpr int     MAX_BACKOFF_SECONDS = 30;
constexpr int     MAX_BACKOFF_STEPS   = 5;
constexpr seconds STABLE_CONNECTION{60};
constexpr seconds REFUSED_RETRY{300}; // a wrong code or serial doesn't fix itself

// P1 printers choke on frequent full reports. We ask once after connecting, and again only if none came.
constexpr seconds PUSHALL_MIN_GAP{3};
constexpr seconds PUSHALL_RETRY{300};
constexpr seconds FULL_REPORT_WAIT{10};
constexpr seconds CONTROL_WAIT{10};
constexpr seconds START_WAIT{90}; // it unpacks the file from slow storage first
constexpr seconds NOZZLE_WAIT{30};

// Sources disagree on this for the P1S: "ftp:///" and "ftp://" are also in use. Not checked on a real printer.
constexpr char START_URL_PREFIX[] = "file:///sdcard/";
// The H2C has no SD card. Bambuddy starts its jobs on one like this.
constexpr char H2_URL_PREFIX[] = "ftp://";

// Silent, standard, sport and ludicrous. The printer has nothing in between.
const std::vector<double> SPEED_LEVELS = {50, 100, 124, 166};
constexpr double          MAX_FAN_STEP = 15;
constexpr double          MAX_NOZZLE = 300, MAX_BED = 100; // P1S
constexpr double          H2_MAX_NOZZLE = 350, H2_MAX_BED = 120;
constexpr int             PART_FAN = 1, SIDE_FAN = 2, CHAMBER_FAN = 3; // M106 P..., as in DevFan

constexpr int AMS_UNITS         = 4;
constexpr int AMS_SLOTS         = 4;
constexpr int AMS_HT_FIRST      = 128; // the units with a single slot count from here
constexpr int AMS_HT_LAST       = 135;
constexpr int EXTERNAL_UNIT     = 255;
constexpr int EXTERNAL_TRAY     = 254;
constexpr int EXTERNAL_LEFT     = 254; // the second spool holder of a printer with two heads, as a unit
constexpr int UNUSED_SLOT       = 255;
constexpr int TRAY_STATE_LOADED = 11;
constexpr int MAX_FILAMENTS     = 256;

constexpr std::size_t MAX_LIST_ENTRIES = 16; // units, slots and warnings we keep at most

constexpr std::uint32_t CANCELLED_CODES[]     = {0x0300400C, 0x0500400E};
constexpr std::uint32_t UNSIGNED_COMMAND_ATTR = 0x05000500;
constexpr std::uint32_t UNSIGNED_COMMAND_CODE = 0x00010007;

constexpr char DEVELOPER_MODE_MESSAGE[] =
    "The printer only lets Bambu's own apps control it. On its screen, open Settings > Network, turn on LAN Only Mode and then "
    "Developer Mode.";

constexpr char CANCELLED_EARLY_MESSAGE[] = "Cancelled. Nothing was sent.";
constexpr char NO_REPORT_MESSAGE[]       = "The printer isn't reporting its status, so nothing was started.";

constexpr char SET_SPOOL_COMMAND[] = "ams_filament_setting";
constexpr char NOZZLE_COMMAND[]    = "get_auto_nozzle_mapping";

// Ids in the H2C's nozzle list: 0 and 1 are on the heads, the parked ones count from 16.
constexpr int RACK_FIRST = 16, RACK_LAST = 31;
constexpr int FIXED_HOTEND = 1; // the left one, it never goes to the rack
constexpr std::size_t NOZZLE_LIST_SIZE = 32; // Bambu Studio always sends this many, however few colours there are

// What the H2C calls the textured plate. The codes of the other plates aren't known.
constexpr char TEXTURED_PLATE[] = "P0102";

constexpr char CHAMBER_LIGHT[] = "chamber_light"; // its name in the report and in the command

constexpr unsigned short CAMERA_PORT = 6000;
constexpr unsigned short VIDEO_PORT  = 322;
constexpr int            VIDEO_WIDTH = 1280; // it sends 1080p, more than the page ever shows
constexpr milliseconds   VIDEO_INTERVAL{200};
constexpr std::size_t    MAX_FRAME   = 1024 * 1024; // the pictures are 1280x720 JPEGs, far below this
constexpr milliseconds   FRAME_INTERVAL{500};
constexpr seconds        CAMERA_STALL{15};
constexpr seconds        SINGLE_FRAME_TIMEOUT{20};
constexpr seconds        STILL_FRESH{5}; // a picture the page already got

constexpr unsigned short SSDP_PORTS[]   = {2021, 1990};
constexpr char           SSDP_GROUP[]   = "239.255.255.250";
constexpr char           SSDP_PRINTER[] = "urn:bambulab-com:device:3dprinter:1";
constexpr seconds        SSDP_LISTEN{10}; // each printer announces itself every few seconds
constexpr std::size_t    MAX_DISCOVERED = 32;
constexpr std::size_t    MAX_NAME       = 64;

constexpr const char* STATUS_KEYS[] = {"gcode_state",       "mc_percent",    "mc_remaining_time",    "layer_num",
                                       "total_layer_num",   "nozzle_temper", "nozzle_target_temper", "bed_temper",
                                       "bed_target_temper", "subtask_name",  "subtask_id",           "gcode_file",
                                       "print_error",       "spd_lvl",       "cooling_fan_speed",    "big_fan1_speed",
                                       "big_fan2_speed"};
constexpr const char* TRAY_KEYS[]   = {"id", "tray_type", "tray_sub_brands", "tray_color", "remain", "tray_info_idx", "tag_uid"};
constexpr const char* AMS_KEYS[]    = {"ams_exist_bits", "tray_exist_bits"};

// Firmware versions disagree on whether a number comes as 3 or "3".
std::optional<long long> as_int(const json& value)
{
    constexpr double MAX_EXACT = 1e15;
    if (value.is_number_integer())
        return value.get<long long>();
    if (value.is_number_float()) {
        const double number = value.get<double>();
        if (std::abs(number) < MAX_EXACT)
            return static_cast<long long>(number);
    }
    if (value.is_string()) {
        const std::string text   = value.get<std::string>();
        char*             end    = nullptr;
        const long long   number = std::strtoll(text.c_str(), &end, 10);
        if (end != text.c_str())
            return number;
    }
    return std::nullopt;
}

std::optional<long long> int_at(const json& object, const char* key)
{
    const auto it = object.find(key);
    return it == object.end() ? std::nullopt : as_int(*it);
}

int small_int_at(const json& object, const char* key, int fallback)
{
    const auto number = int_at(object, key);
    if (!number || *number < std::numeric_limits<int>::min() || *number > std::numeric_limits<int>::max())
        return fallback;
    return static_cast<int>(*number);
}

double number_at(const json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end())
        return 0;
    return it->is_number() ? it->get<double>() : static_cast<double>(as_int(*it).value_or(0));
}

std::string text_at(const json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end())
        return {};
    if (it->is_string())
        return it->get<std::string>();
    return it->is_number_integer() ? std::to_string(it->get<long long>()) : std::string();
}

std::optional<unsigned long long> hex_at(const json& object, const char* key)
{
    const std::string        text = text_at(object, key);
    char*                    end  = nullptr;
    const unsigned long long bits = std::strtoull(text.c_str(), &end, 16);
    if (end == text.c_str())
        return std::nullopt;
    return bits;
}

// The H2 printers put both halves of a temperature in one number.
Temperature unpack_temperature(long long packed)
{
    return Temperature{static_cast<double>(packed & 0xFFFF), static_cast<double>((packed >> 16) & 0xFFFF)};
}

// An object inside another one, or an empty one.
const json& object_at(const json& object, const char* key)
{
    static const json NOTHING = json::object();
    const auto        it      = object.find(key);
    return it != object.end() && it->is_object() ? *it : NOTHING;
}

bool bit_set(unsigned long long bits, int position) { return position >= 0 && position < 64 && ((bits >> position) & 1) != 0; }

template<std::size_t N> void copy_known(json& target, const json& update, const char* const (&keys)[N])
{
    for (const char* key : keys)
        if (const auto it = update.find(key); it != update.end() && !it->is_structured())
            target[key] = *it;
}

bool is_ams_ht(int unit) { return unit >= AMS_HT_FIRST && unit <= AMS_HT_LAST; }

// A pulled out spool arrives in several shapes: only the id, an empty type, or the id and a state.
bool empties_slot(const json& tray, int unit)
{
    if (tray.size() == 1)
        return true;
    if (tray.contains("tray_type"))
        return text_at(tray, "tray_type").empty();
    return unit < AMS_UNITS && tray.size() == 2 && tray.contains("state") && int_at(tray, "state") != TRAY_STATE_LOADED;
}

// Finds the entry with the same id, or adds one. Null when there is no id or the list is full.
json* entry_for(json& list, const json& update)
{
    const auto id = int_at(update, "id");
    if (!id)
        return nullptr;
    for (json& entry : list)
        if (int_at(entry, "id") == id)
            return &entry;
    if (list.size() >= MAX_LIST_ENTRIES)
        return nullptr;
    json entry  = json::object();
    entry["id"] = *id;
    list.push_back(std::move(entry));
    return &list.back();
}

void merge_tray(json& tray, const json& update, int unit)
{
    if (empties_slot(update, unit)) {
        const long long id = int_at(update, "id").value_or(0);
        tray               = json::object();
        tray["id"]         = id;
        return;
    }
    copy_known(tray, update, TRAY_KEYS);
}

// Units and trays have to be matched by id: an update can hold just the one that changed.
void merge_units(json& units, const json& update)
{
    for (const json& changed : update) {
        json* unit = changed.is_object() ? entry_for(units, changed) : nullptr;
        if (unit == nullptr)
            continue;
        if (const std::string info = text_at(changed, "info"); !info.empty())
            (*unit)["info"] = info;
        const auto trays = changed.find("tray");
        if (trays == changed.end() || !trays->is_array())
            continue;
        const int unit_id = small_int_at(*unit, "id", 0);
        json&     known   = (*unit)["tray"];
        if (!known.is_array())
            known = json::array();
        for (const json& changed_tray : *trays) {
            json* tray = changed_tray.is_object() ? entry_for(known, changed_tray) : nullptr;
            if (tray != nullptr)
                merge_tray(*tray, changed_tray, unit_id);
        }
    }
}

std::string slot_label(int unit, int index)
{
    if (is_ams_ht(unit))
        return std::string("HT-") + static_cast<char>('A' + unit - AMS_HT_FIRST);
    if (unit >= 0 && unit < AMS_UNITS)
        return std::string(1, static_cast<char>('A' + unit)) + std::to_string(index + 1);
    return std::to_string(unit) + "-" + std::to_string(index + 1);
}

// Which head an AMS is plugged into. Any other value is one that isn't assigned yet or hangs behind a filament switcher.
int head_of_unit(const json& unit)
{
    const auto info = hex_at(unit, "info");
    if (!info)
        return ANY_HEAD;
    const int head = static_cast<int>((*info >> 8) & 0xF);
    return head == RIGHT_HEAD || head == LEFT_HEAD ? head : ANY_HEAD;
}

bool is_external_unit(int unit) { return unit == EXTERNAL_UNIT || unit == EXTERNAL_LEFT; }

// Bambu's own spools carry a chip, and the AMS goes by that. All zeros for any other spool.
bool has_tag(const json& tray) { return text_at(tray, "tag_uid").find_first_not_of('0') != std::string::npos; }

FilamentSlot read_tray(const json& tray)
{
    FilamentSlot slot;
    slot.material = text_at(tray, "tray_type");
    slot.loaded   = !slot.material.empty();
    if (slot.loaded) {
        slot.name              = text_at(tray, "tray_sub_brands");
        slot.color             = normalize_color(text_at(tray, "tray_color"));
        slot.remaining_percent = std::clamp(small_int_at(tray, "remain", -1), -1, 100); // -1 for a spool without a chip
        slot.filament_id       = text_at(tray, "tray_info_idx");
    }
    slot.editable = !has_tag(tray);
    return slot;
}

bool was_cancelled(std::uint32_t error)
{
    return std::find(std::begin(CANCELLED_CODES), std::end(CANCELLED_CODES), error) != std::end(CANCELLED_CODES);
}

PrinterState read_state(const std::string& state, std::uint32_t error)
{
    if (state == "IDLE")
        return PrinterState::Idle;
    if (state == "PREPARE" || state == "SLICING")
        return PrinterState::Preparing;
    if (state == "RUNNING")
        return PrinterState::Printing;
    if (state == "PAUSE")
        return PrinterState::Paused;
    if (state == "FINISH")
        return PrinterState::Finished;
    // It also says FAILED after the user stopped a print, and stays like that although it is free again.
    if (state == "FAILED")
        return error == 0 || was_cancelled(error) ? PrinterState::Idle : PrinterState::Error;
    return PrinterState::Busy;
}

std::string hex_code(std::uint32_t code)
{
    char text[9];
    std::snprintf(text, sizeof(text), "%08X", static_cast<unsigned>(code));
    return text;
}

std::string file_stem(const std::string& file_name)
{
    constexpr std::string_view ending = ".gcode.3mf";
    return boost::iends_with(file_name, ending) ? file_name.substr(0, file_name.size() - ending.size()) : file_name;
}

std::string model_name(const std::string& code)
{
    static constexpr std::pair<const char*, const char*> MODELS[] = {{"C12", "P1S"},      {"C11", "P1P"},
                                                                     {"N1", "A1 mini"},   {"N2S", "A1"},
                                                                     {"BL-P001", "X1 Carbon"}, {"BL-P002", "X1"},
                                                                     {"C13", "X1E"},       {"O1C", "H2C"},
                                                                     {"O1C2", "H2C"}};
    for (const auto& model : MODELS)
        if (code == model.first)
            return model.second;
    return code;
}

// The first three characters of the serial tell the model.
bool has_jpeg_camera(const std::string& serial)
{
    for (const char* prefix : {"01P", "01S", "030", "039"}) // P1S, P1P, A1 mini, A1
        if (boost::istarts_with(serial, prefix))
            return true;
    return false;
}

// 31B is the H2C, 094 the H2D and the first H2Cs. The X1 may work the same way, but nobody here has one to try.
bool has_video_camera(const std::string& serial) { return boost::istarts_with(serial, "31B") || boost::istarts_with(serial, "094"); }

std::string refusal_text(const BambuReply& reply)
{
    if (reply.needs_developer_mode)
        return DEVELOPER_MODE_MESSAGE;
    return reply.reason.empty() ? "The printer refused the command." : "The printer refused the command: " + reply.reason + ".";
}

PrinterStatus problem_status(PrinterState state, std::string message)
{
    PrinterStatus status;
    status.state   = state;
    status.message = std::move(message);
    return status;
}

std::string random_client_id()
{
    // Two clients with the same id throw each other out, and a second copy of the app may be running.
    std::random_device random;
    return "maelstrom-" + hex_code(static_cast<std::uint32_t>(random()));
}

// One TLS connection with time limits. Everything runs on the thread that calls it. The stop flag is
// looked at all the time, so another thread only has to set it.
class BambuSocket
{
public:
    enum class Read { Data, Quiet, Closed };

    explicit BambuSocket(const std::atomic<bool>& stopping) : m_stopping(stopping) {}
    ~BambuSocket() { close(); }

    BambuSocket(const BambuSocket&)            = delete;
    BambuSocket& operator=(const BambuSocket&) = delete;

    Result connect(const std::string& host, unsigned short port, const std::string& serial);
    bool   write(const std::string& data);

    // data points into our buffer and is good until the next call.
    Read read(std::string_view& data, milliseconds wait);
    void close();

    bool                 is_open() const { return m_connection != nullptr; }
    const BambuIdentity& identity() const { return m_identity; }
    const std::string&   address() const { return m_address; } // numeric, of the last connection

private:
    struct Connection
    {
        net::io_context                           io;
        ssl::context                              context{ssl::context::tls_client};
        std::unique_ptr<ssl::stream<tcp::socket>> stream;
        tcp::resolver                             resolver{io};
        std::array<char, 16 * 1024>               buffer{}; // the most one TLS record can hold
        std::size_t                               read_size = 0;
        boost::system::error_code                 read_error;
        bool                                      reading = false;
        bool                                      arrived = false;

        void pump(Clock::time_point deadline)
        {
            if (io.stopped())
                io.restart();
            const milliseconds left = std::chrono::duration_cast<milliseconds>(deadline - Clock::now());
            const milliseconds slice = std::clamp(left, milliseconds(1), WAIT_SLICE);
            io.run_one_for(slice);
        }

        void run_one()
        {
            if (io.stopped())
                io.restart();
            io.run_one();
        }

        void abort()
        {
            boost::system::error_code ignored;
            resolver.cancel();
            if (stream)
                stream->next_layer().close(ignored);
        }
    };

    // Starts something and waits for it. When time runs out the socket is closed, which makes it end.
    template<class Start> boost::system::error_code run(milliseconds timeout, Start&& start)
    {
        bool                      finished = false;
        boost::system::error_code result;
        start([&finished, &result](const boost::system::error_code& error) {
            result   = error;
            finished = true;
        });
        const auto deadline = Clock::now() + timeout;
        while (!finished && !m_stopping.load() && Clock::now() < deadline)
            m_connection->pump(deadline);
        if (finished)
            return result;
        m_connection->abort();
        while (!finished)
            m_connection->run_one();
        return net::error::make_error_code(net::error::timed_out);
    }

    Result fail(std::string why)
    {
        close();
        return Result::failure(std::move(why));
    }

    const std::atomic<bool>&    m_stopping;
    BambuIdentity               m_identity; // the TLS context points at this, so it has to outlive the connection
    std::unique_ptr<Connection> m_connection;
    std::string                 m_address;
};

Result BambuSocket::connect(const std::string& host, unsigned short port, const std::string& serial)
{
    close();
    m_identity                 = BambuIdentity();
    m_identity.expected_serial = serial;
    m_connection               = std::make_unique<Connection>();
    if (!require_bambu_identity(m_connection->context.native_handle(), m_identity))
        return fail("Bambu's certificate file is missing from this installation.");
    m_connection->stream = std::make_unique<ssl::stream<tcp::socket>>(m_connection->io, m_connection->context);

    const std::string           service = std::to_string(port);
    tcp::resolver::results_type targets;
    boost::system::error_code   not_numeric;
    const net::ip::address      numeric = net::ip::make_address(host, not_numeric);
    if (!not_numeric) {
        targets = tcp::resolver::results_type::create(tcp::endpoint(numeric, port), host, service);
    } else {
        const auto error = run(CONNECT_TIMEOUT, [&](auto done) {
            m_connection->resolver.async_resolve(host, service,
                                                 [&targets, done](const boost::system::error_code& ec, tcp::resolver::results_type found) {
                                                     targets = std::move(found);
                                                     done(ec);
                                                 });
        });
        if (error || targets.empty())
            return fail("The address " + host + " couldn't be found. Try the printer's IP address instead.");
    }

    tcp::socket& socket        = m_connection->stream->next_layer();
    const auto   connect_error = run(CONNECT_TIMEOUT, [&](auto done) {
        net::async_connect(socket, targets, [done](const boost::system::error_code& ec, const tcp::endpoint&) { done(ec); });
    });
    if (connect_error)
        return fail("No answer from " + host + ". Check that the printer is on and in the same network.");
    boost::system::error_code no_remote;
    const tcp::endpoint       remote = socket.remote_endpoint(no_remote);
    if (!no_remote)
        m_address = remote.address().to_string();

    SSL_set_tlsext_host_name(m_connection->stream->native_handle(), serial.c_str());
    const auto handshake_error = run(HANDSHAKE_TIMEOUT, [&](auto done) {
        m_connection->stream->async_handshake(ssl::stream_base::client, [done](const boost::system::error_code& ec) { done(ec); });
    });
    if (handshake_error) {
        const std::string problem = m_identity.problem();
        return fail(problem.empty() ? "The printer didn't accept a secure connection (" + handshake_error.message() + ")." : problem);
    }
    return Result::success();
}

bool BambuSocket::write(const std::string& data)
{
    if (!is_open())
        return false;
    const auto error = run(WRITE_TIMEOUT, [&](auto done) {
        net::async_write(*m_connection->stream, net::buffer(data),
                         [done](const boost::system::error_code& ec, std::size_t) { done(ec); });
    });
    if (error)
        close();
    return !error;
}

BambuSocket::Read BambuSocket::read(std::string_view& data, milliseconds wait)
{
    if (!is_open())
        return Read::Closed;
    Connection& connection = *m_connection;
    if (!connection.reading && !connection.arrived) {
        connection.reading = true;
        connection.stream->async_read_some(net::buffer(connection.buffer),
                                           [&connection](const boost::system::error_code& ec, std::size_t size) {
                                               connection.reading    = false;
                                               connection.arrived    = true;
                                               connection.read_error = ec;
                                               connection.read_size  = size;
                                           });
    }
    const auto deadline = Clock::now() + wait;
    while (!connection.arrived && !m_stopping.load() && Clock::now() < deadline)
        connection.pump(deadline);
    // A read that found nothing stays pending for the next call. Aborting it would break the TLS stream.
    if (!connection.arrived)
        return m_stopping.load() ? Read::Closed : Read::Quiet;
    connection.arrived = false;
    if (connection.read_error) {
        close();
        return Read::Closed;
    }
    data = std::string_view(connection.buffer.data(), connection.read_size);
    return Read::Data;
}

void BambuSocket::close()
{
    if (!m_connection)
        return;
    m_connection->abort();
    // The pending read still writes into our buffer, so let it end before that goes away.
    while (m_connection->reading)
        m_connection->run_one();
    m_connection.reset();
}

class BambuLink final : public PrinterLink
{
public:
    explicit BambuLink(const PrinterRecord& record)
        : m_record(record)
        , m_host(record.host)
        , m_report_topic("device/" + record.serial + "/report")
        , m_request_topic("device/" + record.serial + "/request")
    {}

    ~BambuLink() override { BambuLink::stop(); }

    PrinterStatus poll() override;
    bool          wants_3mf() const override { return true; }
    Result        control(JobAction action) override;
    Result        set_light(bool on) override;
    Result        adjust(SettingKind kind, int index, double value) override;
    Result        set_spool(const SpoolEdit& edit) override;
    Result        send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled) override;

    CameraInfo camera() const override;
    void       start_frames(FrameFn on_frame) override;
    void       stop_frames() override;
    std::string single_frame(const std::atomic<bool>& cancelled) override;
    void       stop() override;

private:
    static constexpr int FIRST_SEQUENCE = 20000; // the range Bambu's own slicer uses

    std::string missing_details() const;
    std::string host() const;
    std::string file_is_there() const { return "The file is on the printer's " + bambu_storage(m_record.serial); }
    Result      cancelled_before_start() const { return Result::failure("Cancelled. " + file_is_there() + "."); }

    bool   find_again(); // after a failed connect(). True when the printer turned up at another address
    bool   connect();
    bool   refuse(PrinterState state, std::string message);
    Result ensure_connected();
    void   disconnect();
    void   request_full_report();

    std::optional<Mqtt::Packet> next_packet(milliseconds wait);
    std::optional<int>          await_code(std::optional<int> (*read_code)(const Mqtt::Packet&));
    void                        handle(const Mqtt::Packet& packet);
    void                        refresh();
    bool                        write(const std::string& packet);
    bool                        publish(const json& command);
    void                        rest(Clock::duration time);

    // Keeps reading until done() or the time is up, and reconnects if the line drops meanwhile.
    template<class Done> bool wait_until(Done&& done, milliseconds timeout, const std::atomic<bool>* cancelled = nullptr);

    Result ready_to_start(const SendRequest& request, const std::atomic<bool>& cancelled);
    Result start_print(const SendRequest& request, const std::string& file_name, const std::atomic<bool>& cancelled, bool& start_sent);

    std::string   next_sequence() { return std::to_string(m_sequence++); }
    std::uint16_t next_packet_id();
    int           next_job_id();

    void camera_loop(const FrameFn& on_frame);
    // True when at least one picture came.
    bool stream_camera(const FrameFn& on_frame, const std::atomic<bool>& stop, bool only_one = false);
    bool stream_video(const FrameFn& on_frame, const std::atomic<bool>& stop, bool only_one);

    // False with `result` filled in when the job can't start.
    bool ask_for_nozzles(const std::string& file_path, int plate, const std::atomic<bool>& cancelled, std::vector<int>& mapping, Result& result);

    const PrinterRecord m_record; // its host is only where we start, see host()
    mutable std::mutex  m_host_mutex; // the camera thread reads the address too
    std::string         m_host;
    HostLookup          m_lookup{discover_bambu};
    const std::string  m_report_topic;
    const std::string   m_request_topic;
    std::atomic<bool>   m_stopping{false};

    BambuSocket        m_socket{m_stopping};
    Mqtt::PacketReader m_reader{MAX_PACKET};
    BambuReport        m_report;
    bool               m_have_full_report = false; // since the last connect

    std::string               m_awaited_command;
    std::string               m_awaited_sequence;
    std::optional<BambuReply> m_reply;

    PrinterStatus                    m_connect_problem;
    int                              m_failures = 0;
    Clock::time_point                m_next_attempt{};
    std::optional<Clock::time_point> m_connected_at;
    std::optional<Clock::time_point> m_last_pushall;
    Clock::time_point                m_last_received{};
    Clock::time_point                m_last_sent{};
    int                              m_sequence    = FIRST_SEQUENCE;
    std::uint16_t                    m_packet_id   = 0;
    int                              m_last_job_id = 0;

    std::mutex        m_camera_mutex;
    std::thread       m_camera_thread;
    std::atomic<bool> m_camera_stop{false};
    std::mutex        m_shown_mutex;
    std::string       m_shown; // the open page's last picture, so the watch needs no second connection
    Clock::time_point m_shown_at{};
};

std::string BambuLink::missing_details() const
{
    if (m_record.host.empty())
        return "Enter the printer's IP address. It is on the printer's screen in the network settings.";
    if (m_record.serial.empty())
        return "Enter the printer's serial number. It is on the printer's screen in the device settings.";
    if (m_record.access_code.empty())
        return "Enter the printer's access code. It is on the printer's screen in the network settings.";
    return {};
}

std::string BambuLink::host() const
{
    std::lock_guard<std::mutex> lock(m_host_mutex);
    return m_host;
}

bool BambuLink::find_again()
{
    const bool somebody_else = !m_socket.identity().problem().empty();
    // A refused access code came from the right printer, and looking for it won't change the code.
    if (m_connect_problem.state == PrinterState::NeedsAuth && !somebody_else)
        return false;
    const std::string found = m_lookup.missed(m_record.serial, host(), somebody_else, m_stopping);
    if (found.empty())
        return false;
    {
        std::lock_guard<std::mutex> lock(m_host_mutex);
        m_host = found;
    }
    m_next_attempt = {};
    m_failures     = 0;
    return true;
}

bool BambuLink::refuse(PrinterState state, std::string message)
{
    m_socket.close();
    if (state == PrinterState::NeedsAuth)
        m_next_attempt = Clock::now() + REFUSED_RETRY;
    m_connect_problem = problem_status(state, std::move(message));
    return false;
}

bool BambuLink::connect()
{
    if (m_connected_at && Clock::now() - *m_connected_at > STABLE_CONNECTION)
        m_failures = 0;
    m_connected_at.reset();
    // Counted before trying, so a printer that lets us in and drops us right away is backed off from too.
    m_next_attempt = Clock::now() + seconds(std::min(MAX_BACKOFF_SECONDS, 1 << m_failures));
    m_failures     = std::min(m_failures + 1, MAX_BACKOFF_STEPS);
    m_reader.reset();
    m_have_full_report = false;

    if (const Result result = m_socket.connect(host(), MQTT_PORT, m_record.serial); !result.ok)
        return refuse(m_socket.identity().problem().empty() ? PrinterState::Offline : PrinterState::NeedsAuth, result.error);

    write(Mqtt::encode_connect(random_client_id(), PRINTER_USER, m_record.access_code, KEEP_ALIVE_SECONDS));
    const std::optional<int> welcome = await_code(Mqtt::read_connack);
    if (welcome == Mqtt::BAD_CREDENTIALS || welcome == Mqtt::NOT_AUTHORIZED)
        return refuse(PrinterState::NeedsAuth, "The printer refused the access code. Compare it with the one on the printer's screen.");
    if (welcome != 0)
        return refuse(PrinterState::Offline, "The printer answered but didn't let us connect. Trying again.");

    // Only the report topic: subscribing to the request topic makes a P1S drop the connection.
    write(Mqtt::encode_subscribe(next_packet_id(), m_report_topic));
    const std::optional<int> granted = await_code(Mqtt::read_suback);
    if (!granted || *granted == Mqtt::SUBSCRIBE_REFUSED)
        return refuse(PrinterState::Offline, "The printer answered but doesn't share its status. Trying again.");

    m_connected_at = Clock::now();
    m_lookup.answered();
    request_full_report();
    return m_socket.is_open() || refuse(PrinterState::Offline, "The printer dropped the connection. Trying again.");
}

Result BambuLink::ensure_connected()
{
    if (const std::string missing = missing_details(); !missing.empty())
        return Result::failure(missing);
    if (m_socket.is_open() || connect())
        return Result::success();
    return Result::failure(m_connect_problem.message);
}

void BambuLink::disconnect()
{
    if (m_socket.is_open())
        write(Mqtt::encode_disconnect()); // the printer has few places for clients, so give ours back properly
    m_socket.close();
}

void BambuLink::request_full_report()
{
    if (m_last_pushall)
        rest(*m_last_pushall + PUSHALL_MIN_GAP - Clock::now());
    m_last_pushall = Clock::now();

    json request;
    request["sequence_id"] = next_sequence();
    request["command"]     = "pushall";
    request["version"]     = 1;
    request["push_target"] = 1;
    json message;
    message["pushing"] = std::move(request);
    publish(message);
}

void BambuLink::rest(Clock::duration time)
{
    const auto until = Clock::now() + time;
    while (!m_stopping.load() && Clock::now() < until)
        std::this_thread::sleep_for(std::min<Clock::duration>(WAIT_SLICE, until - Clock::now()));
}

std::uint16_t BambuLink::next_packet_id()
{
    if (++m_packet_id == 0) // MQTT doesn't allow 0
        m_packet_id = 1;
    return m_packet_id;
}

bool BambuLink::write(const std::string& packet)
{
    m_last_sent = Clock::now();
    return m_socket.write(packet);
}

bool BambuLink::publish(const json& command) { return write(Mqtt::encode_publish(next_packet_id(), m_request_topic, command.dump())); }

std::optional<Mqtt::Packet> BambuLink::next_packet(milliseconds wait)
{
    const auto deadline = Clock::now() + wait;
    for (;;) {
        if (auto packet = m_reader.next())
            return packet;
        if (m_reader.failed()) {
            BOOST_LOG_TRIVIAL(warning) << "Fleet: " << m_record.name << " sent an oversized or broken MQTT packet";
            m_socket.close();
            return std::nullopt;
        }
        std::string_view   data;
        const milliseconds left = std::chrono::duration_cast<milliseconds>(deadline - Clock::now());
        if (m_socket.read(data, std::max(left, milliseconds(1))) != BambuSocket::Read::Data)
            return std::nullopt;
        m_last_received = Clock::now();
        m_reader.feed(data.data(), data.size());
    }
}

std::optional<int> BambuLink::await_code(std::optional<int> (*read_code)(const Mqtt::Packet&))
{
    const auto deadline = Clock::now() + ANSWER_TIMEOUT;
    while (m_socket.is_open() && !m_stopping.load() && Clock::now() < deadline) {
        const auto packet = next_packet(std::chrono::duration_cast<milliseconds>(deadline - Clock::now()));
        if (!packet)
            continue;
        if (const auto code = read_code(*packet))
            return code;
        handle(*packet); // a status can overtake the answer
    }
    return std::nullopt;
}

void BambuLink::handle(const Mqtt::Packet& packet)
{
    const auto message = Mqtt::read_publish(packet);
    if (!message)
        return;
    if (message->qos == 1)
        write(Mqtt::encode_puback(message->packet_id));
    if (message->topic != m_report_topic)
        return;

    const BambuReport::Kind kind = m_report.apply(message->payload);
    if (kind == BambuReport::Kind::Full) {
        m_have_full_report = true;
    } else if (kind == BambuReport::Kind::Reply) {
        // Other programs' commands are answered on the same topic. A refusal may come without our number.
        const BambuReply& reply = m_report.reply();
        if (!m_awaited_command.empty() && reply.command == m_awaited_command &&
            (reply.sequence_id == m_awaited_sequence || reply.needs_developer_mode))
            m_reply = reply;
    }
}

// Takes in whatever arrived since the last time, and finds out whether the printer is still there.
void BambuLink::refresh()
{
    const auto limit = Clock::now() + DRAIN_LIMIT;
    while (Clock::now() < limit) {
        const auto packet = next_packet(DRAIN_QUIET);
        if (!packet)
            break;
        handle(*packet);
    }
    if (!m_socket.is_open())
        return;

    const bool silent = Clock::now() - m_last_received > PING_AFTER;
    if (!silent && Clock::now() - m_last_sent <= PING_AFTER)
        return;
    if (write(Mqtt::encode_ping()) && silent) {
        if (const auto packet = next_packet(PING_WAIT))
            handle(*packet);
        else
            m_socket.close(); // unplugged or out of Wi-Fi, TCP alone wouldn't notice for minutes
    }
}

template<class Done> bool BambuLink::wait_until(Done&& done, milliseconds timeout, const std::atomic<bool>* cancelled)
{
    const auto deadline = Clock::now() + timeout;
    while (!done()) {
        if (m_stopping.load() || (cancelled != nullptr && cancelled->load()) || Clock::now() >= deadline)
            return false;
        if (m_socket.is_open()) {
            if (const auto packet = next_packet(WAIT_SLICE))
                handle(*packet);
        } else if (Clock::now() >= m_next_attempt) {
            connect();
        } else {
            rest(WAIT_SLICE);
        }
    }
    return true;
}

PrinterStatus BambuLink::poll()
{
    try {
        if (std::string missing = missing_details(); !missing.empty())
            return problem_status(PrinterState::NeedsAuth, std::move(missing));
        if (m_socket.is_open())
            refresh();
        if (!m_socket.is_open()) {
            if (Clock::now() < m_next_attempt) {
                if (m_connect_problem.message.empty())
                    return problem_status(PrinterState::Offline, "The printer dropped the connection. Trying again.");
                return m_connect_problem;
            }
            // Looking for it takes seconds, so that only happens here and not in the middle of a send.
            if (!connect() && !(find_again() && connect()))
                return m_connect_problem;
            m_connect_problem = PrinterStatus();
            wait_until([this] { return m_have_full_report; }, FULL_REPORT_WAIT);
        } else if (!m_have_full_report && m_last_pushall && Clock::now() - *m_last_pushall > PUSHALL_RETRY) {
            request_full_report();
        }
        // What an older connection told us may be long over, so it doesn't count until the new one confirms it.
        if (!m_have_full_report)
            return problem_status(PrinterState::Busy, "Connected, but the printer hasn't reported its status yet.");
        return m_report.status();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: polling " << m_record.name << " failed: " << e.what();
        m_socket.close();
        return problem_status(PrinterState::Offline, "The connection to the printer failed. Trying again.");
    }
}

Result BambuLink::control(JobAction action)
{
    try {
        if (m_socket.is_open())
            refresh();
        if (const Result connected = ensure_connected(); !connected.ok)
            return connected;

        PrinterState wanted = PrinterState::Paused;
        m_awaited_command   = "pause";
        if (action == JobAction::Resume) {
            wanted            = PrinterState::Printing;
            m_awaited_command = "resume";
        } else if (action == JobAction::Cancel) {
            wanted            = PrinterState::Idle;
            m_awaited_command = "stop";
        }
        m_awaited_sequence = next_sequence();
        m_reply.reset();

        json request;
        request["command"]     = m_awaited_command;
        request["param"]       = "";
        request["sequence_id"] = m_awaited_sequence;
        json message;
        message["print"] = std::move(request);
        if (!publish(message))
            return Result::failure("The connection dropped. Check on the printer whether it reacted.");

        const bool reacted = wait_until([&] { return m_reply.has_value() || m_report.status().state == wanted; }, CONTROL_WAIT);
        m_awaited_command.clear();
        if (m_reply && m_reply->refused)
            return Result::failure(refusal_text(*m_reply));
        if (reacted)
            return Result::success();
        if (m_report.developer_mode_warning())
            return Result::failure(DEVELOPER_MODE_MESSAGE);
        return Result::failure("The printer didn't react. Check its screen and try again.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: controlling " << m_record.name << " failed: " << e.what();
        m_socket.close();
        return Result::failure("The connection to the printer failed. Check its screen.");
    }
}

Result BambuLink::set_light(bool on)
{
    try {
        if (m_socket.is_open())
            refresh();
        if (const Result connected = ensure_connected(); !connected.ok)
            return connected;
        if (!wait_until([this] { return m_have_full_report; }, FULL_REPORT_WAIT))
            return Result::failure("The printer isn't reporting its status, so the light wasn't switched.");
        if (!m_report.status().light)
            return Result::failure("This printer doesn't report a light.");
        if (!publish(bambu_light_command(on, next_sequence())))
            return Result::failure("The connection dropped. Try again.");
        // The answer comes under "system", which we don't read. The report shows it just as well.
        if (wait_until([this, on] { return m_report.status().light == on; }, CONTROL_WAIT))
            return Result::success();
        return Result::failure("The light didn't react. Try again, or use the printer's screen.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: switching the light of " << m_record.name << " failed: " << e.what();
        m_socket.close();
        return Result::failure("The connection to the printer failed. Check its screen.");
    }
}

Result BambuLink::adjust(SettingKind kind, int index, double value)
{
    try {
        if (m_socket.is_open())
            refresh();
        if (const Result connected = ensure_connected(); !connected.ok)
            return connected;
        if (!wait_until([this] { return m_have_full_report; }, FULL_REPORT_WAIT))
            return Result::failure("The printer isn't reporting its status, so nothing was changed.");
        if (const Result allowed = check_setting(m_report.status(), kind, index, value); !allowed.ok)
            return allowed;
        const int head = m_report.status().nozzles.size() > 1 ? index : ANY_HEAD;
        if (!publish(bambu_setting_command(kind, value, next_sequence(), head)))
            return Result::failure("The connection dropped. Check on the printer whether it took the change.");
        if (wait_until([&] { return setting_applied(m_report.status(), kind, index, value); }, CONTROL_WAIT))
            return Result::success();
        if (m_report.developer_mode_warning())
            return Result::failure(DEVELOPER_MODE_MESSAGE);
        return Result::failure("The printer hasn't taken the new value. Check its screen before trying again.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: changing a setting of " << m_record.name << " failed: " << e.what();
        m_socket.close();
        return Result::failure("The connection to the printer failed. Check its screen.");
    }
}

Result BambuLink::set_spool(const SpoolEdit& edit)
{
    try {
        if (m_socket.is_open())
            refresh();
        if (const Result connected = ensure_connected(); !connected.ok)
            return connected;
        if (!wait_until([this] { return m_have_full_report; }, FULL_REPORT_WAIT))
            return Result::failure("The printer isn't reporting its status, so nothing was changed.");
        if (const Result allowed = check_spool_edit(LinkKind::Bambu, m_report.status(), edit); !allowed.ok)
            return allowed;

        m_awaited_command  = SET_SPOOL_COMMAND;
        m_awaited_sequence = next_sequence();
        m_reply.reset();
        if (!publish(bambu_spool_command(edit, *find_spool_type(LinkKind::Bambu, edit.type), m_awaited_sequence))) {
            m_awaited_command.clear();
            return Result::failure("The connection dropped. Check on the printer whether it took the change.");
        }
        const auto refused = [this] { return m_reply && m_reply->refused; };
        const auto applied = [&] { return spool_edit_applied(LinkKind::Bambu, m_report.status(), edit); };
        wait_until([&] { return refused() || applied(); }, CONTROL_WAIT);
        m_awaited_command.clear();
        if (refused())
            return Result::failure(refusal_text(*m_reply));
        if (applied())
            return Result::success();
        if (m_report.developer_mode_warning())
            return Result::failure(DEVELOPER_MODE_MESSAGE);
        return Result::failure("The printer hasn't taken the new filament. Check the slot on its screen before trying again.");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: setting a slot of " << m_record.name << " failed: " << e.what();
        m_socket.close();
        return Result::failure("The connection to the printer failed. Check its screen.");
    }
}

Result BambuLink::send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled)
{
    const auto should_stop = [&] { return cancelled.load() || m_stopping.load(); };
    bool       start_sent  = false;
    try {
        if (request.start) {
            if (const Result pairing = check_bambu_assignments(request); !pairing.ok)
                return pairing;
        }
        if (should_stop())
            return Result::failure(CANCELLED_EARLY_MESSAGE);
        // Checked before the upload too, that can take minutes.
        const Result ready = request.start ? ready_to_start(request, cancelled) : ensure_connected();
        if (should_stop())
            return Result::failure(CANCELLED_EARLY_MESSAGE);
        if (!ready.ok)
            return ready;

        BambuUpload upload;
        upload.address     = m_socket.address();
        upload.serial      = m_record.serial;
        upload.access_code = m_record.access_code;
        upload.file_path   = request.file_path;
        upload.remote_name = bambu_file_name(request.remote_name);

        // Nobody would read the status during the upload, so leave and come back instead of letting it pile up.
        disconnect();
        if (const Result uploaded = upload_to_bambu(upload, progress, should_stop); !uploaded.ok)
            return uploaded;
        if (!request.start)
            return Result::success();
        if (should_stop())
            return cancelled_before_start();

        const Result still_ready = ready_to_start(request, cancelled);
        // That can take a while, it had to connect again.
        if (should_stop())
            return cancelled_before_start();
        if (!still_ready.ok)
            return Result::failure(still_ready.error + " " + file_is_there() + ".");
        return start_print(request, upload.remote_name, cancelled, start_sent);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: sending to " << m_record.name << " failed: " << e.what();
        m_socket.close();
        if (start_sent)
            return Result::failure_after_start("The connection failed while the print was being started. Check the printer, it may still begin.");
        return Result::failure("Sending failed unexpectedly. Check the printer before trying again.");
    }
}

// Starting a job on a busy printer can end the one it is working on, and a spool may have been swapped during the upload.
Result BambuLink::ready_to_start(const SendRequest& request, const std::atomic<bool>& cancelled)
{
    if (m_socket.is_open())
        refresh();
    if (const Result connected = ensure_connected(); !connected.ok)
        return connected;
    if (!wait_until([this] { return m_have_full_report; }, FULL_REPORT_WAIT, &cancelled))
        return Result::failure(NO_REPORT_MESSAGE);

    const PrinterStatus status = m_report.status();
    if (can_start_job(status.state))
        return check_bambu_slots(request.assignments, status.slots);
    if (status.state == PrinterState::Error)
        return Result::failure(describe_printer_error(status) + " Clear it on the printer first.");
    return Result::failure("The printer is busy.");
}

Result BambuLink::start_print(const SendRequest& request, const std::string& file_name, const std::atomic<bool>& cancelled, bool& start_sent)
{
    const int           job_id       = next_job_id();
    const std::string   job_name     = file_stem(file_name);
    const std::uint32_t error_before = m_report.print_error();

    std::vector<int> nozzles;
    if (Result result; m_report.has_hotend_rack() && !ask_for_nozzles(request.file_path, request.plate, cancelled, nozzles, result))
        return result;

    m_awaited_command  = "project_file";
    m_awaited_sequence = next_sequence();
    m_reply.reset();
    const json command = bambu_start_command(request, file_name, job_id, m_awaited_sequence, nozzles);
    if (cancelled.load() || m_stopping.load())
        return cancelled_before_start();
    start_sent = true;
    // Sent once and never repeated after a reconnect: a second start could end the job the first one began.
    if (!publish(command))
        return Result::failure_after_start("The connection dropped while starting. Check on the printer whether it began.");

    const auto refused   = [&] { return m_reply && m_reply->refused; };
    const auto new_error = [&] { return m_report.has_new_error(error_before); };
    const auto started   = [&] { return m_report.runs_job(job_id, job_name); };
    wait_until([&] { return refused() || new_error() || started(); }, START_WAIT, &cancelled);
    m_awaited_command.clear();

    if (refused())
        return Result::failure(refusal_text(*m_reply)); // a clear no, so nothing is on its way
    if (new_error())
        return Result::failure_after_start("The printer stopped the job. " + describe_printer_error(m_report.status()));
    if (started())
        return Result::success();
    if (m_report.developer_mode_warning())
        return Result::failure_after_start(DEVELOPER_MODE_MESSAGE);
    if (cancelled.load() || m_stopping.load())
        return Result::failure_after_start("Stopped waiting. The start was already sent, so the printer may still begin.");
    return Result::failure_after_start(file_is_there() + ", but it didn't start. Check the printer's screen.");
}

// Never started without an answer: with the wrong hotend it levels with one nozzle and prints with another, in the air.
bool BambuLink::ask_for_nozzles(const std::string& file_path, int plate, const std::atomic<bool>& cancelled, std::vector<int>& mapping, Result& result)
{
    SliceOutput sliced;
    if (!read_slice_info(file_path, plate, sliced) || sliced.nozzle_groups.empty()) {
        result = Result::failure("The sliced file doesn't say which nozzles it needs. Slice it again.");
        return false;
    }
    m_awaited_command  = NOZZLE_COMMAND;
    m_awaited_sequence = next_sequence();
    m_reply.reset();
    if (!publish(bambu_nozzle_request(sliced.nozzle_groups, m_awaited_sequence))) {
        m_awaited_command.clear();
        result = Result::failure("The connection dropped before the start. The file is on the printer, nothing is printing.");
        return false;
    }
    wait_until([this] { return m_reply.has_value(); }, NOZZLE_WAIT, &cancelled);
    m_awaited_command.clear();
    if (cancelled.load() || m_stopping.load())
        result = cancelled_before_start();
    else if (!m_reply)
        result = Result::failure("The printer didn't say which hotends to use, so nothing was started. The file is on it, start it from its screen.");
    else if (m_reply->needs_developer_mode)
        result = Result::failure(DEVELOPER_MODE_MESSAGE);
    else if (m_reply->refused || m_reply->nozzle_mapping.empty())
        result = Result::failure("The hotends in the printer don't fit this print" + (m_reply->reason.empty() ? "" : " (" + m_reply->reason + ")") +
                                 ". Check their size and flow type on its screen. Nothing was started.");
    else {
        if (const auto by_filament = nozzles_by_filament(sliced.filaments, m_reply->nozzle_mapping)) {
            mapping = *by_filament;
            return true;
        }
        result = Result::failure("The printer has no hotend for one of the colours, so nothing was started. Slice it again, or start it from its screen.");
    }
    return false;
}

int BambuLink::next_job_id()
{
    // The P1S cuts larger ids down to this, and then takes every job for a repeat of the last one.
    constexpr long long MAX_JOB_ID = std::numeric_limits<std::int32_t>::max();
    const long long     now = std::chrono::duration_cast<seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    m_last_job_id           = static_cast<int>(std::min(MAX_JOB_ID, std::max(now, m_last_job_id + 1LL)));
    return m_last_job_id;
}

CameraInfo BambuLink::camera() const
{
    CameraInfo info;
    if (has_jpeg_camera(m_record.serial) || has_video_camera(m_record.serial))
        info.kind = CameraKind::Frames;
    return info;
}

void BambuLink::start_frames(FrameFn on_frame)
{
    if (!on_frame || camera().kind != CameraKind::Frames || !missing_details().empty())
        return;
    std::lock_guard<std::mutex> lock(m_camera_mutex);
    if (m_stopping.load())
        return;
    m_camera_stop = true;
    if (m_camera_thread.joinable())
        m_camera_thread.join();
    m_camera_stop   = false;
    m_camera_thread = std::thread([this, on_frame = std::move(on_frame)] { camera_loop(on_frame); });
}

// Waits for the thread, so no picture arrives after this. Must not be called from the frame callback.
void BambuLink::stop_frames()
{
    std::lock_guard<std::mutex> lock(m_camera_mutex);
    m_camera_stop = true;
    if (m_camera_thread.joinable())
        m_camera_thread.join();
}

void BambuLink::stop()
{
    m_stopping = true;
    stop_frames();
}

void BambuLink::camera_loop(const FrameFn& on_frame)
{
    int failures = 0;
    while (!m_camera_stop.load()) {
        bool worked = false;
        try {
            worked = stream_camera([this, &on_frame](const std::string& jpeg) {
                {
                    std::lock_guard<std::mutex> lock(m_shown_mutex);
                    m_shown    = jpeg;
                    m_shown_at = Clock::now();
                }
                on_frame(jpeg);
            }, m_camera_stop);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "Fleet: camera of " << m_record.name << " failed: " << e.what();
        }
        failures         = worked ? 0 : std::min(failures + 1, MAX_BACKOFF_STEPS);
        const auto again = Clock::now() + seconds(std::min(MAX_BACKOFF_SECONDS, 1 << failures));
        while (!m_camera_stop.load() && Clock::now() < again)
            std::this_thread::sleep_for(WAIT_SLICE);
    }
}

// From the open page's stream, or over a connection of its own that is gone again after the picture.
std::string BambuLink::single_frame(const std::atomic<bool>& cancelled)
{
    if (camera().kind != CameraKind::Frames || !missing_details().empty() || cancelled.load() || m_stopping.load())
        return {};
    {
        std::lock_guard<std::mutex> lock(m_shown_mutex);
        if (!m_shown.empty() && Clock::now() - m_shown_at < STILL_FRESH)
            return m_shown;
    }
    std::string picture;
    try {
        stream_camera([&picture](const std::string& jpeg) { picture = jpeg; }, cancelled, true);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: no picture from " << m_record.name << ": " << e.what();
    }
    return picture;
}

bool BambuLink::stream_video(const FrameFn& on_frame, const std::atomic<bool>& stop, bool only_one)
{
    RtspSource source;
    source.host     = host();
    source.port     = VIDEO_PORT;
    source.path     = "/streaming/live/1";
    source.user     = PRINTER_USER;
    source.password = m_record.access_code;
    bool              got_frame = false;
    const std::string problem   = watch_rtsp(source, VIDEO_WIDTH, VIDEO_INTERVAL, stop, [&](const Picture& picture) {
        const std::string jpeg = to_jpeg(picture, VIDEO_WIDTH);
        if (jpeg.empty() || stop.load())
            return !stop.load();
        got_frame = true;
        on_frame(jpeg);
        return !only_one;
    });
    if (!problem.empty() && !stop.load())
        BOOST_LOG_TRIVIAL(info) << "Fleet: no camera from " << m_record.name << ": " << problem;
    return got_frame;
}

bool BambuLink::stream_camera(const FrameFn& on_frame, const std::atomic<bool>& stop, bool only_one)
{
    if (has_video_camera(m_record.serial))
        return stream_video(on_frame, stop, only_one);
    BambuSocket socket(stop);
    if (const Result result = socket.connect(host(), CAMERA_PORT, m_record.serial); !result.ok) {
        if (!stop.load())
            BOOST_LOG_TRIVIAL(info) << "Fleet: no camera from " << m_record.name << ": " << result.error;
        return false;
    }
    if (!socket.write(camera_login(m_record.access_code)))
        return false;

    bool              got_frame = false;
    Clock::time_point last_shown{};
    const FrameFn     limited = [&](const std::string& jpeg) {
        const auto now = Clock::now();
        if (stop.load() || (got_frame && now - last_shown < FRAME_INTERVAL))
            return;
        got_frame  = true;
        last_shown = now;
        on_frame(jpeg);
    };

    // One thread watches all printers. A stream that never brings a whole picture must not hold it up.
    const auto        give_up = Clock::now() + SINGLE_FRAME_TIMEOUT;
    CameraFrameReader reader(MAX_FRAME);
    for (;;) {
        if (only_one && (got_frame || Clock::now() >= give_up))
            return got_frame;
        std::string_view data;
        if (socket.read(data, CAMERA_STALL) != BambuSocket::Read::Data)
            return got_frame;
        if (!reader.feed(data.data(), data.size(), limited)) {
            BOOST_LOG_TRIVIAL(warning) << "Fleet: the camera stream of " << m_record.name << " makes no sense";
            return false;
        }
    }
}

} // namespace

BambuReport::Kind BambuReport::apply(const std::string& payload)
{
    // Anything nested deeper than Bambu's own reports is left out, so copying it can't run out of stack.
    const json::parser_callback_t shallow = [](int depth, json::parse_event_t, json&) { return depth <= MAX_JSON_DEPTH; };
    const json                    root    = json::parse(payload, shallow, false);
    if (!root.is_object())
        return Kind::Ignored;
    const auto print = root.find("print");
    if (print == root.end() || !print->is_object())
        return Kind::Ignored;

    const std::string command = text_at(*print, "command");
    if (command != "push_status") {
        const std::string result = text_at(*print, "result");
        if (result.empty())
            return Kind::Ignored;
        m_reply             = BambuReply();
        m_reply.command     = command;
        m_reply.sequence_id = text_at(*print, "sequence_id");
        m_reply.reason      = text_at(*print, "reason");
        // "FAIL" when the job is bad, "failed" when the command wasn't signed
        m_reply.refused              = boost::istarts_with(result, "fail");
        m_reply.needs_developer_mode = m_reply.refused && boost::icontains(m_reply.reason, "verify failed");
        if (const auto mapping = print->find("mapping"); command == NOZZLE_COMMAND && mapping != print->end() && mapping->is_array())
            for (const json& nozzle : *mapping)
                if (m_reply.nozzle_mapping.size() < std::size_t(MAX_FILAMENTS))
                    m_reply.nozzle_mapping.push_back(static_cast<int>(as_int(nozzle).value_or(-1)));
        return Kind::Reply;
    }

    const std::optional<long long> scope     = int_at(*print, "msg"); // 0 = everything, 1 = changes
    const bool                     has_state = print->contains("gcode_state");
    if (scope == 0 && has_state)
        m_print = json::object();
    merge(*print);
    return has_state && scope != 1 ? Kind::Full : Kind::Update; // some firmware leaves msg out of its full reports
}

void BambuReport::merge(const json& update)
{
    copy_known(m_print, update, STATUS_KEYS);
    if (text_at(m_print, "gcode_state") != "FAILED")
        m_job_broke_off = false;
    else if (print_error() != 0)
        m_job_broke_off = !was_cancelled(print_error());

    if (const auto lights = update.find("lights_report"); lights != update.end() && lights->is_array())
        for (const json& light : *lights)
            if (light.is_object() && text_at(light, "node") == CHAMBER_LIGHT)
                m_print[CHAMBER_LIGHT] = text_at(light, "mode");

    if (const auto ams = update.find("ams"); ams != update.end() && ams->is_object()) {
        json& known = m_print["ams"];
        if (!known.is_object())
            known = json::object();
        copy_known(known, *ams, AMS_KEYS);
        if (const auto units = ams->find("ams"); units != ams->end() && units->is_array()) {
            json& known_units = known["ams"];
            if (!known_units.is_array())
                known_units = json::array();
            merge_units(known_units, *units);
        }
    }

    if (const auto external = update.find("vt_tray"); external != update.end() && external->is_object()) {
        json& known = m_print["vt_tray"];
        if (!known.is_object())
            known = json::object();
        merge_tray(known, *external, EXTERNAL_UNIT);
    }

    // Printers with two heads list both spool holders here instead.
    if (const auto holders = update.find("vir_slot"); holders != update.end() && holders->is_array()) {
        json& known = m_print["vir_slot"];
        if (!known.is_array())
            known = json::array();
        for (const json& holder : *holders)
            if (json* tray = holder.is_object() ? entry_for(known, holder) : nullptr; tray != nullptr)
                merge_tray(*tray, holder, EXTERNAL_UNIT);
    }

    if (const auto device = update.find("device"); device != update.end() && device->is_object())
        merge_device(*device);

    // The warnings always come as the complete list, an empty one clears them.
    if (const auto warnings = update.find("hms"); warnings != update.end() && warnings->is_array()) {
        json known = json::array();
        for (const json& warning : *warnings) {
            if (!warning.is_object() || known.size() >= MAX_LIST_ENTRIES)
                continue;
            json entry;
            entry["attr"] = int_at(warning, "attr").value_or(0);
            entry["code"] = int_at(warning, "code").value_or(0);
            known.push_back(std::move(entry));
        }
        m_print["hms"] = std::move(known);
    }
}

// The H2 printers' part of the report. Field names and bits as in Orca's DeviceCore, and an idle H2C on firmware 01.03 sent
// just that. Kept as one small object: the heads' temperatures by id, the nozzles, the bed and the chamber.
void BambuReport::merge_device(const json& device)
{
    json& known = m_print["device"];
    if (!known.is_object())
        known = json::object();
    if (const json& extruder = object_at(device, "extruder"); extruder.contains("info") && extruder["info"].is_array()) {
        json& heads = known["heads"];
        if (!heads.is_array())
            heads = json::array();
        for (const json& changed : extruder["info"])
            if (json* head = changed.is_object() ? entry_for(heads, changed) : nullptr; head != nullptr)
                if (const auto packed = int_at(changed, "temp"))
                    (*head)["temp"] = *packed;
    }
    // Always the whole list.
    if (const json& nozzle = object_at(device, "nozzle"); nozzle.contains("info") && nozzle["info"].is_array()) {
        json nozzles = json::array();
        for (const json& entry : nozzle["info"]) {
            const auto id = entry.is_object() ? int_at(entry, "id") : std::nullopt;
            if (!id || nozzles.size() >= MAX_LIST_ENTRIES)
                continue;
            json kept;
            kept["id"]       = *id;
            const std::string written = text_at(entry, "diameter");
            kept["diameter"] = written.empty() ? number_at(entry, "diameter") : std::strtod(written.c_str(), nullptr);
            nozzles.push_back(std::move(kept));
        }
        known["nozzles"] = std::move(nozzles);
    }
    // Orca reads the first one, Bambuddy the second.
    for (const auto& packed : {int_at(device, "bed_temp"), int_at(object_at(object_at(device, "bed"), "info"), "temp")})
        if (packed)
            known["bed"] = *packed;
    if (const auto packed = int_at(object_at(object_at(device, "ctc"), "info"), "temp"))
        known["chamber"] = *packed;
    if (const json& plate = object_at(device, "plate"); plate.contains("cur_id"))
        known["plate"] = text_at(plate, "cur_id");
}

// Newer firmware sends the same block from printers with one head.
bool BambuReport::has_two_heads() const { return object_at(m_print, "device").value("heads", json::array()).size() > 1; }

bool BambuReport::has_hotend_rack() const
{
    const json nozzles = object_at(m_print, "device").value("nozzles", json::array());
    return std::any_of(nozzles.begin(), nozzles.end(), [](const json& nozzle) { return small_int_at(nozzle, "id", 0) >= RACK_FIRST; });
}

std::uint32_t BambuReport::print_error() const { return static_cast<std::uint32_t>(int_at(m_print, "print_error").value_or(0)); }

bool BambuReport::has_new_error(std::uint32_t before) const
{
    // Nothing is started on a paused printer. When it pauses now, the error is about this job, also if it is the same
    // one the last try left behind.
    return print_error() != 0 && (print_error() != before || text_at(m_print, "gcode_state") == "PAUSE");
}

bool BambuReport::developer_mode_warning() const
{
    const auto warnings = m_print.find("hms");
    if (warnings == m_print.end())
        return false;
    for (const json& warning : *warnings)
        if (int_at(warning, "attr") == UNSIGNED_COMMAND_ATTR && int_at(warning, "code") == UNSIGNED_COMMAND_CODE)
            return true;
    return false;
}

bool BambuReport::runs_job(int job_id, const std::string& job_name) const
{
    const std::string state = text_at(m_print, "gcode_state");
    if (state != "PREPARE" && state != "SLICING" && state != "RUNNING" && state != "PAUSE")
        return false;
    // The name counts as well, in case a firmware doesn't repeat our id. Not checked on a real printer.
    return text_at(m_print, "subtask_id") == std::to_string(job_id) || text_at(m_print, "subtask_name") == job_name;
}

std::vector<FilamentSlot> BambuReport::slots() const
{
    std::vector<FilamentSlot> result;
    const json                ams           = m_print.value("ams", json::object());
    const auto                units_present = hex_at(ams, "ams_exist_bits");
    const auto                trays_present = hex_at(ams, "tray_exist_bits");
    const bool                two_heads     = has_two_heads();
    for (const json& unit : ams.value("ams", json::array())) {
        const int  unit_id = small_int_at(unit, "id", 0);
        const bool is_ht   = is_ams_ht(unit_id);
        // Same bit positions as in DevFilaSystem. Unplugged units stay in the report.
        if (units_present && !bit_set(*units_present, is_ht ? AMS_UNITS + unit_id - AMS_HT_FIRST : unit_id))
            continue;
        for (const json& tray : unit.value("tray", json::array())) {
            const int    index = small_int_at(tray, "id", 0);
            const int    bit   = is_ht ? AMS_UNITS * AMS_SLOTS + unit_id - AMS_HT_FIRST : unit_id * AMS_SLOTS + index;
            const bool   empty = trays_present && !bit_set(*trays_present, bit);
            FilamentSlot slot  = empty ? FilamentSlot() : read_tray(tray);
            slot.unit          = unit_id;
            slot.index         = index;
            slot.label         = slot_label(unit_id, index);
            slot.head          = two_heads ? head_of_unit(unit) : ANY_HEAD;
            if (slot.head != ANY_HEAD)
                slot.label += " (" + head_name(slot.head) + ")";
            slot.editable      = slot.editable && (slot.loaded || trays_present); // a spool nobody has named yet counts too
            result.push_back(std::move(slot));
        }
    }
    std::sort(result.begin(), result.end(),
              [](const FilamentSlot& a, const FilamentSlot& b) { return std::tie(a.unit, a.index) < std::tie(b.unit, b.index); });

    if (two_heads && m_print.contains("vir_slot")) {
        for (const json& holder : m_print["vir_slot"]) {
            const int unit = small_int_at(holder, "id", 0);
            if (!is_external_unit(unit))
                continue;
            FilamentSlot slot = read_tray(holder);
            slot.unit         = unit;
            slot.head         = unit == EXTERNAL_LEFT ? LEFT_HEAD : RIGHT_HEAD;
            slot.label        = "External (" + head_name(slot.head) + ")";
            slot.external     = true;
            result.push_back(std::move(slot));
        }
    } else if (const auto external = m_print.find("vt_tray"); external != m_print.end()) {
        FilamentSlot slot = read_tray(*external);
        slot.unit         = EXTERNAL_UNIT;
        slot.label        = "External";
        slot.external     = true;
        result.push_back(std::move(slot));
    }
    return result;
}

std::vector<Setting> BambuReport::settings(const PrinterStatus& status) const
{
    std::vector<Setting> found;
    const bool           two_heads = has_two_heads();
    if (two_heads)
        for (std::size_t head = 0; head < status.nozzles.size(); ++head)
            found.push_back({SettingKind::Nozzle, static_cast<int>(head), status.nozzles[head].target, 0, H2_MAX_NOZZLE, {},
                             head == static_cast<std::size_t>(LEFT_HEAD) ? "Left nozzle" : "Right nozzle"});
    else if (m_print.contains("nozzle_target_temper"))
        found.push_back({SettingKind::Nozzle, 0, status.nozzles.front().target, 0, MAX_NOZZLE, {}});
    if (m_print.contains("bed_target_temper") || (two_heads && m_print["device"].contains("bed")))
        found.push_back({SettingKind::Bed, 0, status.bed.target, 0, two_heads ? H2_MAX_BED : MAX_BED, {}});
    const auto level = int_at(m_print, "spd_lvl");
    if (is_job_active(status.state) && level && *level >= 1 && *level <= static_cast<long long>(SPEED_LEVELS.size()))
        found.push_back({SettingKind::Speed, 0, SPEED_LEVELS[static_cast<std::size_t>(*level - 1)], SPEED_LEVELS.front(), SPEED_LEVELS.back(),
                         SPEED_LEVELS});
    // The H2 moves its air through flaps and has other fan numbers. Left out until one could be tried.
    if (two_heads)
        return found;
    const auto add_fan = [this, &found](SettingKind kind, const char* key) {
        if (const auto step = int_at(m_print, key))
            found.push_back({kind, 0, std::round(std::clamp(static_cast<double>(*step), 0.0, MAX_FAN_STEP) / MAX_FAN_STEP * 100), 0, 100, {}});
    };
    add_fan(SettingKind::PartFan, "cooling_fan_speed");
    add_fan(SettingKind::SideFan, "big_fan1_speed");
    add_fan(SettingKind::ChamberFan, "big_fan2_speed");
    return found;
}

PrinterStatus BambuReport::status() const
{
    constexpr long long MAX_MINUTES = 60 * 24 * 365;

    PrinterStatus       status;
    const std::uint32_t error = print_error();
    status.state              = read_state(text_at(m_print, "gcode_state"), error);
    status.job_name           = text_at(m_print, "subtask_name");
    if (status.job_name.empty())
        status.job_name = text_at(m_print, "gcode_file");
    status.progress     = std::clamp(number_at(m_print, "mc_percent") / 100.0, 0.0, 1.0);
    status.layer        = small_int_at(m_print, "layer_num", 0);
    status.total_layers = small_int_at(m_print, "total_layer_num", 0);
    // chamber_temper is left out: as far as we know the P1S has no sensor there.
    status.bed = Temperature{number_at(m_print, "bed_temper"), number_at(m_print, "bed_target_temper")};
    if (has_two_heads()) {
        const json& device = object_at(m_print, "device");
        status.nozzles.resize(2);
        for (const json& head : device["heads"])
            if (const int id = small_int_at(head, "id", ANY_HEAD); id == RIGHT_HEAD || id == LEFT_HEAD)
                status.nozzles[static_cast<std::size_t>(id)] = unpack_temperature(int_at(head, "temp").value_or(0));
        if (const auto packed = int_at(device, "bed"))
            status.bed = unpack_temperature(*packed);
        if (const auto packed = int_at(device, "chamber"))
            status.chamber = unpack_temperature(*packed);
        if (text_at(device, "plate") == TEXTURED_PLATE)
            status.bed_type = "Textured PEI Plate";
        if (has_hotend_rack())
            for (const json& nozzle : device["nozzles"]) {
                // The hotend that is on the right head right now is missing from the rack's list, so nothing counts twice.
                const int    id       = small_int_at(nozzle, "id", -1);
                const double diameter = number_at(nozzle, "diameter");
                if (diameter > 0 && (id == RIGHT_HEAD || id == LEFT_HEAD || (id >= RACK_FIRST && id <= RACK_LAST)))
                    status.hotends.push_back({id == LEFT_HEAD ? LEFT_HEAD : RIGHT_HEAD, diameter});
            }
    } else
        status.nozzles.push_back(Temperature{number_at(m_print, "nozzle_temper"), number_at(m_print, "nozzle_target_temper")});
    status.slots = slots();
    status.settings    = settings(status);
    status.slots_known = !status.slots.empty(); // even without an AMS it lists the external spool
    if (const std::string light = text_at(m_print, CHAMBER_LIGHT); !light.empty())
        status.light = light != "off"; // "on" or "flashing"
    status.last_print_failed = status.state == PrinterState::Idle && m_job_broke_off;

    const bool working = status.state == PrinterState::Preparing || status.state == PrinterState::Printing ||
                         status.state == PrinterState::Paused;
    const auto minutes = int_at(m_print, "mc_remaining_time");
    if (working && minutes && *minutes >= 0 && *minutes <= MAX_MINUTES)
        status.seconds_left = static_cast<int>(*minutes * 60);

    if (error != 0 && !was_cancelled(error)) {
        set_printer_error(status, LinkKind::Bambu, hex_code(error));
        if (status.state == PrinterState::Error || status.state == PrinterState::Paused)
            status.message = describe_printer_error(status);
    }
    if (status.message.empty() && developer_mode_warning())
        status.message = DEVELOPER_MODE_MESSAGE;
    if (status.state == PrinterState::Busy)
        status.message = "The printer reports a state this app doesn't know.";
    return status;
}

Result check_bambu_assignments(const SendRequest& request)
{
    if (request.assignments.empty())
        return Result::failure("No filament was paired with a slot.");

    std::size_t external = 0;
    bool        two_heads = false; // then each head has a spool holder of its own, and those mix with the AMS
    for (const SlotAssignment& assignment : request.assignments) {
        const FilamentSlot& slot = assignment.slot;
        if (assignment.filament.index < 0 || assignment.filament.index >= MAX_FILAMENTS)
            return Result::failure("The project's filament list is broken. Slice it again.");
        if (!can_feed(slot, assignment.filament))
            return Result::failure("Slot " + slot.label + " feeds the other head than the one its colour was sliced for. Slice it again.");
        two_heads = two_heads || slot.head != ANY_HEAD;
        if (slot.external) {
            ++external;
            continue;
        }
        const bool in_ams = slot.unit >= 0 && slot.unit < AMS_UNITS && slot.index >= 0 && slot.index < AMS_SLOTS;
        const bool in_ht  = is_ams_ht(slot.unit) && slot.index == 0;
        if (!in_ams && !in_ht)
            return Result::failure("The printer has no slot " + slot.label + ". Pair the filaments again.");
    }
    if (two_heads)
        return Result::success();
    if (external > 1)
        return Result::failure("Only one filament can come from the external spool.");
    if (external == 1 && request.assignments.size() > 1)
        return Result::failure("This printer can't mix the external spool with the AMS in one print.");
    return Result::success();
}

Result check_bambu_slots(const std::vector<SlotAssignment>& assignments, const std::vector<FilamentSlot>& slots)
{
    const bool two_heads = std::any_of(slots.begin(), slots.end(), [](const FilamentSlot& slot) { return slot.head != ANY_HEAD; });
    for (const SlotAssignment& assignment : assignments) {
        const FilamentSlot& picked = assignment.slot;
        const auto          now    = std::find_if(slots.begin(), slots.end(), [&picked](const FilamentSlot& slot) {
            return slot.unit == picked.unit && slot.index == picked.index && slot.external == picked.external;
        });
        const std::string name = picked.external ? "The external spool" : "Slot " + picked.label;
        if (now == slots.end())
            return Result::failure(name + " isn't there any more. Pair the filaments again.");
        if (!now->loaded)
            return Result::failure(name + " is empty now. Load it or pick another slot.");
        // An AMS can be plugged into the other head after slicing. While the printer hasn't assigned one yet, the start
        // command would also come out as the one for a printer with a single head.
        if (two_heads && now->head == ANY_HEAD)
            return Result::failure("The printer doesn't say which head slot " + picked.label + " feeds. Check the AMS on its screen.");
        if (now->head != picked.head)
            return Result::failure(name + " isn't on the head it was paired for. Slice it again.");
        if (!boost::iequals(now->material, picked.material) || normalize_color(now->color) != normalize_color(picked.color))
            return Result::failure(name + " holds a different filament now. Pair the filaments again.");
    }
    return Result::success();
}

// The same fields and times as DevLamp::command_set_chamber_light().
json bambu_light_command(bool on, const std::string& sequence_id)
{
    json system;
    system["command"]       = "ledctrl";
    system["led_node"]      = CHAMBER_LIGHT;
    system["sequence_id"]   = sequence_id;
    system["led_mode"]      = on ? "on" : "off";
    system["led_on_time"]   = 500;
    system["led_off_time"]  = 500;
    system["loop_times"]    = 1;
    system["interval_time"] = 1000;
    json message;
    message["system"] = std::move(system);
    return message;
}

json bambu_setting_command(SettingKind kind, double value, const std::string& sequence_id, int head)
{
    if (kind == SettingKind::Nozzle && head != ANY_HEAD) {
        json print;
        print["sequence_id"]    = sequence_id;
        print["command"]        = "set_nozzle_temp";
        print["extruder_index"] = head;
        print["target_temp"]    = std::lround(value);
        json message;
        message["print"] = std::move(print);
        return message;
    }
    const std::string whole = std::to_string(std::lround(value));
    std::string       gcode;
    switch (kind) {
    case SettingKind::Nozzle: gcode = "M104 S" + whole; break;
    case SettingKind::Bed: gcode = "M140 S" + whole; break;
    case SettingKind::PartFan: gcode = fan_gcode(PART_FAN, value); break;
    case SettingKind::SideFan: gcode = fan_gcode(SIDE_FAN, value); break;
    case SettingKind::ChamberFan: gcode = fan_gcode(CHAMBER_FAN, value); break;
    default: break;
    }

    json print;
    print["sequence_id"] = sequence_id;
    if (kind == SettingKind::Speed) {
        const auto level = std::find(SPEED_LEVELS.begin(), SPEED_LEVELS.end(), value);
        print["command"] = "print_speed";
        print["param"]   = std::to_string(std::distance(SPEED_LEVELS.begin(), level) + 1);
    } else {
        print["command"] = "gcode_line";
        print["param"]   = gcode + "\n";
    }
    json message;
    message["print"] = std::move(print);
    return message;
}

json bambu_spool_command(const SpoolEdit& edit, const SpoolType& type, const std::string& sequence_id)
{
    json print;
    print["command"]         = SET_SPOOL_COMMAND;
    print["sequence_id"]     = sequence_id;
    print["ams_id"]          = edit.unit;
    print["slot_id"]         = edit.index;
    print["tray_id"]         = is_external_unit(edit.unit) ? EXTERNAL_TRAY : edit.index;
    print["tray_info_idx"]   = type.id;
    print["setting_id"]      = "";
    print["tray_color"]      = normalize_color(edit.color).substr(1) + "FF"; // with alpha, no #
    print["nozzle_temp_min"] = type.min_nozzle;
    print["nozzle_temp_max"] = type.max_nozzle;
    print["tray_type"]       = type.material;
    json message;
    message["print"] = std::move(print);
    return message;
}

// The short form Orca uses when it leaves the choice to the printer.
json bambu_nozzle_request(const std::vector<NozzleGroup>& groups, const std::string& sequence_id)
{
    json list = json::array();
    for (const NozzleGroup& group : groups) {
        json entry;
        entry["id"]  = group.id;
        entry["ext"] = group.extruder;
        entry["dia"] = std::strtod(group.diameter.c_str(), nullptr);
        entry["vol"] = group.flow == "TPU High Flow" ? "TPU Flow" : group.flow;
        list.push_back(std::move(entry));
    }
    json print;
    print["command"]     = NOZZLE_COMMAND;
    print["sequence_id"] = sequence_id;
    print["version"]     = 1;
    print["group_info"]  = std::move(list);
    json message;
    message["print"] = std::move(print);
    return message;
}

std::optional<std::vector<int>> nozzles_by_filament(const std::vector<ProjectFilament>& filaments, const std::vector<int>& by_group)
{
    std::vector<int> nozzles(NOZZLE_LIST_SIZE, -1);
    bool             uses_rack = false;
    for (const ProjectFilament& filament : filaments) {
        if (filament.index < 0 || std::size_t(filament.index) >= nozzles.size() || filament.nozzle_group < 0 ||
            std::size_t(filament.nozzle_group) >= by_group.size() || by_group[std::size_t(filament.nozzle_group)] < 0)
            return std::nullopt;
        const int nozzle = by_group[std::size_t(filament.nozzle_group)];
        nozzles[std::size_t(filament.index)] = nozzle;
        uses_rack                            = uses_rack || nozzle != FIXED_HOTEND;
    }
    if (filaments.empty())
        return std::nullopt;
    return uses_rack ? nozzles : std::vector<int>();
}

json bambu_start_command(const SendRequest& request, const std::string& file_name, int job_id, const std::string& sequence_id,
                         const std::vector<int>& nozzle_mapping)
{
    // One entry per filament of the project, also for those this plate doesn't use.
    int filaments = std::clamp(request.project_filament_count, 0, MAX_FILAMENTS);
    for (const SlotAssignment& assignment : request.assignments)
        filaments = std::max(filaments, assignment.filament.index + 1);

    const auto detail = [](int unit, int slot) {
        json entry;
        entry["ams_id"]  = unit;
        entry["slot_id"] = slot;
        return entry;
    };
    std::vector<int>  flat(static_cast<std::size_t>(filaments), -1);
    std::vector<json> detailed(static_cast<std::size_t>(filaments), detail(EXTERNAL_UNIT, UNUSED_SLOT));
    bool              use_ams = false, two_heads = false;
    for (const SlotAssignment& assignment : request.assignments) {
        const std::size_t   at   = static_cast<std::size_t>(assignment.filament.index);
        const FilamentSlot& slot = assignment.slot;
        two_heads                = two_heads || slot.head != ANY_HEAD;
        if (slot.external) {
            detailed[at] = detail(slot.head == LEFT_HEAD ? EXTERNAL_LEFT : EXTERNAL_UNIT, 0);
            continue;
        }
        use_ams      = true;
        flat[at]     = is_ams_ht(slot.unit) ? slot.unit + slot.index : slot.unit * AMS_SLOTS + slot.index;
        detailed[at] = detail(slot.unit, slot.index);
    }

    const std::string id = std::to_string(job_id);
    json              print;
    print["command"]           = "project_file";
    print["sequence_id"]       = sequence_id;
    print["param"]             = "Metadata/plate_" + std::to_string(request.plate) + ".gcode";
    print["url"]               = (two_heads ? H2_URL_PREFIX : START_URL_PREFIX) + file_name;
    print["file"]              = file_name;
    print["md5"]               = "";
    print["subtask_name"]      = file_stem(file_name);
    print["bed_type"]          = "auto";
    print["project_id"]        = id;
    print["profile_id"]        = "0";
    print["task_id"]           = id;
    print["subtask_id"]        = id;
    print["timelapse"]         = false;
    print["bed_leveling"]      = request.level_bed;
    print["auto_bed_leveling"] = request.level_bed ? 1 : 0;
    print["flow_cali"]         = false;
    print["extrude_cali_flag"] = 0;
    print["vibration_cali"]    = true;
    print["layer_inspect"]     = false;
    print["use_ams"]           = use_ams; // true without an AMS makes the printer stop with 07FF_8012
    print["ams_mapping"]       = flat;
    print["ams_mapping2"]      = detailed;
    if (two_heads) {
        // 2 = only when it wasn't done lately. The heads have to agree on where they are.
        print["nozzle_offset_cali"] = 2;
        print["extrude_cali_flag"]  = 2;
        print["extrude_cali_manual_mode"] = 0; // Orca and Bambuddy both send it along with the flag
    }
    if (!nozzle_mapping.empty())
        print["nozzle_mapping"] = nozzle_mapping;
    json message;
    message["print"] = std::move(print);
    return message;
}

std::optional<DiscoveredPrinter> parse_bambu_ssdp(const std::string& packet, const std::string& sender)
{
    DiscoveredPrinter  printer;
    bool               is_printer = false;
    std::string        location;
    std::istringstream lines(packet);
    for (std::string line; std::getline(lines, line);) {
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        const std::string key   = boost::trim_copy(line.substr(0, colon));
        const std::string value = boost::trim_copy(line.substr(colon + 1)).substr(0, MAX_NAME);
        if (boost::iequals(key, "NT"))
            is_printer = value == SSDP_PRINTER;
        else if (boost::iequals(key, "Location"))
            location = value;
        else if (boost::iequals(key, "USN"))
            printer.serial = value;
        else if (boost::istarts_with(key, "DevName"))
            printer.name = value;
        else if (boost::istarts_with(key, "DevModel"))
            printer.model = model_name(value);
    }
    const auto is_plain = [](unsigned char c) { return std::isalnum(c) != 0; };
    if (!is_printer || printer.serial.empty() || !std::all_of(printer.serial.begin(), printer.serial.end(), is_plain))
        return std::nullopt;

    boost::system::error_code not_an_address;
    net::ip::make_address(location, not_an_address);
    printer.host       = not_an_address ? sender : location;
    printer.kind       = LinkKind::Bambu;
    printer.needs_code = true;
    if (printer.name.empty())
        printer.name = printer.model.empty() ? "Bambu Lab printer" : "Bambu Lab " + printer.model;
    return printer;
}

// Layout from OpenBambuAPI's video.md, all numbers little endian. Not checked on a real printer.
std::string camera_login(const std::string& access_code)
{
    constexpr std::size_t LOGIN_SIZE      = 80;
    constexpr std::size_t FIELD_SIZE      = 32;
    constexpr std::size_t USER_OFFSET     = 16;
    constexpr std::size_t PASSWORD_OFFSET = 48;

    std::string packet(LOGIN_SIZE, '\0');
    packet[0] = 0x40; // 64 bytes of user and code follow the 16 byte header
    packet[5] = 0x30; // packet type 0x3000
    packet.replace(USER_OFFSET, sizeof(PRINTER_USER) - 1, PRINTER_USER);
    const std::string password = access_code.substr(0, FIELD_SIZE);
    packet.replace(PASSWORD_OFFSET, password.size(), password);
    return packet;
}

bool CameraFrameReader::feed(const char* data, std::size_t size, const PrinterLink::FrameFn& on_frame)
{
    constexpr std::size_t FRAME_HEADER_SIZE = 16;
    constexpr char        JPEG_START[] = "\xFF\xD8";
    constexpr char        JPEG_END[]   = "\xFF\xD9";
    while (size > 0) {
        const bool        in_header = m_expected == 0;
        std::string&      target    = in_header ? m_header : m_jpeg;
        const std::size_t wanted    = in_header ? FRAME_HEADER_SIZE : m_expected;
        const std::size_t taken     = std::min(size, wanted - target.size());
        target.append(data, taken);
        data += taken;
        size -= taken;
        if (target.size() < wanted)
            return true;

        if (in_header) {
            // Only the first four bytes matter, they hold the size of the picture. The rest never changes.
            for (int i = 3; i >= 0; --i)
                m_expected = (m_expected << 8) | static_cast<unsigned char>(m_header[static_cast<std::size_t>(i)]);
            m_header.clear();
            if (m_expected == 0 || m_expected > m_max_frame)
                return false;
        } else {
            if (boost::starts_with(m_jpeg, JPEG_START) && boost::ends_with(m_jpeg, JPEG_END))
                on_frame(m_jpeg);
            m_jpeg.clear(); // keeps its memory, the next picture is about as big
            m_expected = 0;
        }
    }
    return true;
}

std::unique_ptr<PrinterLink> make_bambu_link(const PrinterRecord& record) { return std::make_unique<BambuLink>(record); }

std::vector<DiscoveredPrinter> discover_bambu(const std::atomic<bool>& cancelled)
{
    std::vector<DiscoveredPrinter> found;
    try {
        net::io_context          io;
        std::vector<udp::socket> sockets;
        for (const unsigned short port : SSDP_PORTS) {
            boost::system::error_code ec;
            udp::socket               socket(io);
            socket.open(udp::v4(), ec);
            if (!ec)
                socket.set_option(udp::socket::reuse_address(true), ec); // Bambu Studio may be listening too
            if (!ec)
                socket.bind(udp::endpoint(udp::v4(), port), ec);
            if (!ec)
                socket.non_blocking(true, ec);
            if (ec) {
                BOOST_LOG_TRIVIAL(warning) << "Fleet: can't listen for Bambu printers on port " << port << ": " << ec.message();
                continue;
            }
            // Without the group we still hear the ones that broadcast, so a failure here is fine.
            socket.set_option(net::ip::multicast::join_group(net::ip::make_address_v4(SSDP_GROUP)), ec);
            sockets.push_back(std::move(socket));
        }

        std::array<char, 2048> buffer{};
        const auto             deadline = Clock::now() + SSDP_LISTEN;
        while (!sockets.empty() && !cancelled.load() && Clock::now() < deadline && found.size() < MAX_DISCOVERED) {
            for (udp::socket& socket : sockets) {
                boost::system::error_code ec;
                udp::endpoint             sender;
                const std::size_t         size = socket.receive_from(net::buffer(buffer), sender, 0, ec);
                if (ec)
                    continue; // nothing there
                const auto printer = parse_bambu_ssdp(std::string(buffer.data(), size), sender.address().to_string());
                if (printer && std::none_of(found.begin(), found.end(),
                                            [&](const DiscoveredPrinter& other) { return printer->serial == other.serial; }))
                    found.push_back(*printer);
            }
            std::this_thread::sleep_for(WAIT_SLICE);
        }
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: looking for Bambu printers failed: " << e.what();
    }
    return found;
}

} // namespace Slic3r::Fleet
