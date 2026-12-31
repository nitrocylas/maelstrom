#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <nlohmann/json.hpp>

#include "slic3r/Fleet/FlashforgeLink.hpp"
#include "test_utils.hpp"

using namespace Slic3r::Fleet;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace {

namespace beast = boost::beast;
namespace http  = beast::http;
namespace net   = boost::asio;
using tcp       = net::ip::tcp;
using json      = nlohmann::json;
using namespace std::chrono_literals;

const std::string SERIAL     = "SNTEST0001";
const std::string CHECK_CODE = "aB3dE6";

struct Request
{
    std::string path;
    std::string body;
    std::string print_now;         // only /uploadGcode sends these two
    std::string material_mappings;
};

// Behaves like the printer's HTTP API as far as the brief describes it, one request per connection.
class FakeFlashforge
{
public:
    // What differs between the tests. Set it before the first request.
    struct Setup
    {
        bool        lan_mode      = true;
        bool        starts_prints = true;
        bool        obeys_control = true;
        bool        knows_colors  = true; // false: a colour it doesn't know becomes white, with a Success
        int         busy_replies  = 0; // how often /printGcode says busy first
        std::string state         = "ready";
        std::string light         = "close";
        std::string first_color   = "#2E54DD"; // what is in slot 1, before and after an upload
        std::string later_color   = "#2E54DD";
        json        extra            = json::object(); // more fields for /detail
        int         slotless_replies = 0; // how many looks after an upload come without the slots
    };

    explicit FakeFlashforge(Setup setup) : m_setup(std::move(setup))
    {
        m_thread = std::thread([this] { serve(); });
    }

    ~FakeFlashforge()
    {
        m_stopping = true;
        tcp::socket       wake{m_ioc}; // gets the blocking accept to return
        beast::error_code ec;
        wake.connect(tcp::endpoint(net::ip::address_v4::loopback(), m_port), ec);
        m_thread.join();
    }

    unsigned short port() const { return m_port; }

    std::vector<Request> requests(const std::string& path)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<Request>        matching;
        for (const Request& request : m_requests)
            if (request.path == path)
                matching.push_back(request);
        return matching;
    }

private:
    void serve()
    {
        while (!m_stopping) {
            tcp::socket       socket{m_ioc};
            beast::error_code ec;
            m_acceptor.accept(socket, ec);
            if (ec || m_stopping)
                return;

            beast::flat_buffer                buffer;
            http::request<http::string_body>  request;
            http::read(socket, buffer, request, ec);
            if (ec)
                continue;
            http::response<http::string_body> response{http::status::ok, request.version()};
            response.set(http::field::content_type, "appliation/json"); // the firmware's own typo
            response.keep_alive(false);
            response.body() = answer(request).dump();
            response.prepare_payload();
            http::write(socket, response, ec);
            socket.shutdown(tcp::socket::shutdown_both, ec);
        }
    }

    json answer(const http::request<http::string_body>& request)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::string path(request.target().data(), request.target().size());
        const bool        is_upload = path == "/uploadGcode";
        m_requests.push_back({path, request.body(), header(request, "printNow"), header(request, "materialMappings")});

        const json  body   = is_upload ? json::object() : json::parse(request.body(), nullptr, false);
        std::string serial = is_upload ? header(request, "serialNumber") : std::string();
        std::string code   = is_upload ? header(request, "checkCode") : std::string();
        if (body.is_object() && !is_upload) {
            serial = body.value("serialNumber", "");
            code   = body.value("checkCode", "");
        }
        if (!m_setup.lan_mode)
            return {{"code", -2}, {"message", "lan mode off"}};
        if (serial != SERIAL || code != CHECK_CODE)
            return {{"code", 1}, {"message", "Access code is different"}};

        if (path == "/detail")
            return detail();
        if (is_upload) {
            m_setup.state       = "unzipping";
            m_setup.first_color = m_setup.later_color;
            m_uploaded          = true;
        }
        if (path == "/printGcode") {
            if (m_setup.busy_replies > 0) {
                --m_setup.busy_replies;
                return {{"code", 2}, {"message", "busy"}};
            }
            if (m_setup.starts_prints)
                m_setup.state = "heating";
        }
        if (path == "/control" && m_setup.obeys_control && body["payload"]["cmd"] == "jobCtl_cmd") {
            const std::string action = body["payload"]["args"]["action"];
            m_setup.state = action == "pause" ? "pausing" : action == "continue" ? "printing" : "canceling";
        }
        if (path == "/control" && m_setup.obeys_control && body["payload"]["cmd"] == "lightControl_cmd")
            m_setup.light = body["payload"]["args"]["status"].get<std::string>();
        if (path == "/control" && m_setup.obeys_control && body["payload"]["cmd"] == "stateCtrl_cmd" &&
            body["payload"]["args"]["action"] == "setClearPlatform")
            m_setup.state = "ready";
        if (path == "/control" && m_setup.obeys_control && body["payload"]["cmd"] == "temperatureCtl_cmd") {
            const json& args = body["payload"]["args"];
            if (args["platform"] >= 0)
                m_setup.extra["platTargetTemp"] = args["platform"];
            for (std::size_t i = 0; i < args["nozzles"].size(); ++i)
                if (args["nozzles"][i] >= 0)
                    m_setup.extra["nozzleTargetTemps"][i] = args["nozzles"][i];
        }
        if (path == "/control" && m_setup.obeys_control && body["payload"]["cmd"] == "msConfig_cmd")
            m_slot_edits[body["payload"]["args"]["slot"].get<int>()] = body["payload"]["args"];
        return {{"code", 0}, {"message", "Success"}};
    }

    // Each look moves the short-lived states on, like the real ones that last a second or two.
    json detail()
    {
        json reply;
        reply["code"]                                     = 0;
        reply["detail"]                                   = m_setup.extra;
        reply["detail"]["status"]                         = m_setup.state;
        reply["detail"]["lightStatus"]                    = m_setup.light;
        reply["detail"]["matlStationInfo"]["slotInfos"]   = json::array();
        const bool slotless = m_uploaded && m_setup.state == "ready" && m_setup.slotless_replies > 0;
        if (slotless)
            --m_setup.slotless_replies;
        for (int slot = 1; slot <= 4 && !slotless; ++slot) {
            json info;
            info["slotId"]        = slot;
            info["hasFilament"]   = slot != 4;
            info["materialName"]  = slot == 4 ? "" : "PLA";
            info["materialColor"] = slot == 4 ? std::string() : slot == 1 ? m_setup.first_color : std::string("#2E54DD");
            if (const auto edit = m_slot_edits.find(slot); edit != m_slot_edits.end()) {
                info["materialName"]  = edit->second["mt"];
                info["materialColor"] = m_setup.knows_colors ? edit->second["rgb"].get<std::string>() : "#FFFFFF";
            }
            reply["detail"]["matlStationInfo"]["slotInfos"].push_back(info);
        }
        if (m_setup.state == "unzipping")
            m_setup.state = "ready";
        else if (m_setup.state == "pausing")
            m_setup.state = "pause";
        return reply;
    }

    static std::string header(const http::request<http::string_body>& request, const char* name)
    {
        const auto it = request.find(name);
        return it == request.end() ? std::string() : std::string(it->value().data(), it->value().size());
    }

    std::mutex           m_mutex;
    Setup                m_setup;
    std::vector<Request> m_requests;
    bool                 m_uploaded = false;
    std::map<int, json>  m_slot_edits;
    std::atomic<bool>    m_stopping{false};
    net::io_context      m_ioc;
    tcp::acceptor        m_acceptor{m_ioc, tcp::endpoint(net::ip::address_v4::loopback(), 0)};
    const unsigned short m_port{m_acceptor.local_endpoint().port()};
    std::thread          m_thread;
};

PrinterRecord record(const std::string& code = CHECK_CODE)
{
    PrinterRecord result;
    result.kind        = LinkKind::Flashforge;
    result.name        = "Creator";
    result.host        = "127.0.0.1";
    result.serial      = SERIAL;
    result.access_code = code;
    return result;
}

// The real discovery would broadcast on whatever network the tests run in.
FlashforgeOptions quick_options(unsigned short port)
{
    FlashforgeOptions options;
    options.port            = port;
    options.discover        = [](const std::atomic<bool>&) { return std::vector<DiscoveredPrinter>(); };
    options.poll_interval   = 5ms;
    options.control_timeout = 300ms;
    options.ready_timeout   = 5s;
    options.start_timeout   = 300ms;
    options.light_timeout   = 300ms;
    options.plate_timeout   = 300ms;
    options.setting_timeout = 300ms;
    return options;
}

SlotAssignment pairing(int filament, int slot)
{
    SlotAssignment assignment;
    assignment.filament.index    = filament;
    assignment.filament.material = "PLA";
    assignment.filament.color    = "#FF0000";
    assignment.slot.index        = slot;
    assignment.slot.loaded       = true;
    assignment.slot.material     = "PLA";
    assignment.slot.color        = "#2E54DD";
    return assignment;
}

struct SlicedFile
{
    ScopedTemporaryFile file{".gcode.3mf"};

    SlicedFile() { std::ofstream(file.string(), std::ios::binary) << "not really a zip"; }

    SendRequest request() const
    {
        SendRequest result;
        result.file_path              = file.string();
        result.remote_name            = "benchy.gcode.3mf";
        result.start                  = true;
        result.project_filament_count = 3;
        result.assignments            = {pairing(0, 3), pairing(2, 1)};
        return result;
    }
};

Result send_to(FlashforgeLink& link, const SendRequest& request)
{
    const std::atomic<bool> cancelled{false};
    return link.send(request, {}, cancelled);
}

std::string detail_with(const json& fields)
{
    json reply;
    reply["code"]   = 0;
    reply["detail"] = fields;
    return reply.dump();
}

std::vector<unsigned char> discovery_packet(const std::string& name, const std::string& serial, int vendor, int product)
{
    std::vector<unsigned char> packet(276, 0);
    std::copy(name.begin(), name.end(), packet.begin());
    packet[0x86] = static_cast<unsigned char>(vendor >> 8);
    packet[0x87] = static_cast<unsigned char>(vendor & 0xFF);
    packet[0x88] = static_cast<unsigned char>(product >> 8);
    packet[0x89] = static_cast<unsigned char>(product & 0xFF);
    std::copy(serial.begin(), serial.end(), packet.begin() + 0x92);
    return packet;
}

} // namespace

TEST_CASE("A printing Flashforge reports its job, temperatures and slots", "[FleetFlashforge]")
{
    const FlashforgeDetail detail = parse_flashforge_detail(R"({"code":0,"message":"Success","detail":{
        "status":"printing","printFileName":"benchy.gcode.3mf","printProgress":0.25,"printDuration":600,"estimatedTime":1800.7,
        "printLayer":12,"targetPrintLayer":48,
        "nozzleTemps":[220.5,30,"31",29],"nozzleTargetTemps":[220,0,0,0],
        "platTemp":60,"platTargetTemp":65,"chamberTemp":41,"chamberTargetTemp":45,
        "cameraStreamUrl":"http://10.0.0.5:8080/?action=stream",
        "matlStationInfo":{"slotCnt":4,"slotInfos":[
            {"slotId":1,"hasFilament":true,"materialName":"PLA","materialColor":"#2E54DD"},
            {"slotId":"2","hasFilament":0,"materialName":null,"materialColor":""}]}}})");

    REQUIRE(detail.answered);
    CHECK(detail.code == 0);
    CHECK(detail.camera_url == "http://10.0.0.5:8080/?action=stream");
    const PrinterStatus& status = detail.status;
    CHECK(status.state == PrinterState::Printing);
    CHECK(status.job_name == "benchy.gcode.3mf");
    CHECK_THAT(status.progress, WithinAbs(0.25, 1e-9));
    CHECK(status.seconds_left == 1800);
    CHECK(status.layer == 12);
    CHECK(status.total_layers == 48);
    REQUIRE(status.nozzles.size() == 4);
    CHECK_THAT(status.nozzles[0].current, WithinAbs(220.5, 1e-9));
    CHECK_THAT(status.nozzles[0].target, WithinAbs(220, 1e-9));
    CHECK_THAT(status.nozzles[2].current, WithinAbs(31, 1e-9));
    CHECK_THAT(status.bed.target, WithinAbs(65, 1e-9));
    REQUIRE(status.chamber.has_value());
    CHECK_THAT(status.chamber->current, WithinAbs(41, 1e-9));
    REQUIRE(status.slots.size() == 2);
    CHECK(status.slots[0].index == 1);
    CHECK(status.slots[0].loaded);
    CHECK(status.slots[0].material == "PLA");
    CHECK(status.slots[0].color == "#2E54DD");
    CHECK(status.slots[1].index == 2);
    CHECK_FALSE(status.slots[1].loaded);
}

TEST_CASE("Flashforge states map to fleet states and unknown ones count as busy", "[FleetFlashforge]")
{
    const auto [raw, expected] = GENERATE(table<std::string, PrinterState>({
        {"ready", PrinterState::Idle},
        {"heating", PrinterState::Preparing},
        {"unzipping", PrinterState::Preparing},
        {"printing", PrinterState::Printing},
        {"pausing", PrinterState::Busy},
        {"pause", PrinterState::Paused},
        {"completed", PrinterState::Finished},
        {"error", PrinterState::Error},
        {"dancing", PrinterState::Busy},
        {"", PrinterState::Busy},
    }));
    CAPTURE(raw);
    const FlashforgeDetail detail = parse_flashforge_detail(detail_with({{"status", raw}, {"printProgress", 0}}));
    REQUIRE(detail.answered);
    CHECK(detail.status.state == expected);
}

TEST_CASE("A Flashforge job that is still heating shows no finish time and no stale layer", "[FleetFlashforge]")
{
    const FlashforgeDetail detail = parse_flashforge_detail(
        detail_with({{"status", "heating"}, {"estimatedTime", 900}, {"printLayer", 80}, {"targetPrintLayer", 80}, {"printDuration", 0}}));
    CHECK(detail.status.seconds_left == -1);
    CHECK(detail.status.layer == 0);
}

TEST_CASE("A Flashforge error code is shown while the print is only paused", "[FleetFlashforge]")
{
    const FlashforgeDetail detail = parse_flashforge_detail(detail_with({{"status", "pause"}, {"errorCode", "E0105"}}));
    CHECK(detail.status.state == PrinterState::Paused);
    CHECK(detail.status.error_code == "E0105");
    CHECK_THAT(detail.status.message, ContainsSubstring("E0105"));
}

TEST_CASE("A Flashforge without a chamber sensor reports no chamber temperature", "[FleetFlashforge]")
{
    CHECK_FALSE(parse_flashforge_detail(detail_with({{"status", "ready"}, {"chamberTemp", -108}})).status.chamber.has_value());
    CHECK_FALSE(parse_flashforge_detail(detail_with({{"status", "ready"}, {"platTemp", 20}})).status.chamber.has_value());
}

TEST_CASE("Flashforge refusals that need the user become needs_auth", "[FleetFlashforge]")
{
    const FlashforgeDetail wrong_code = parse_flashforge_detail(R"({"code":1,"message":"nope"})");
    CHECK(wrong_code.code == 1);
    CHECK(wrong_code.status.state == PrinterState::NeedsAuth);
    CHECK_THAT(wrong_code.status.message, ContainsSubstring("check code"));

    const FlashforgeDetail lan_off = parse_flashforge_detail(R"({"code":"-2"})");
    CHECK(lan_off.code == -2);
    CHECK(lan_off.status.state == PrinterState::NeedsAuth);
    CHECK_THAT(lan_off.status.message, ContainsSubstring("LAN"));

    CHECK(parse_flashforge_detail(R"({"code":2})").status.state == PrinterState::Busy);
}

TEST_CASE("A reply that isn't from a Flashforge doesn't count as an answer", "[FleetFlashforge]")
{
    const std::string body = GENERATE(as<std::string>{}, "", "<html>router login</html>", "[1,2]", "{}", "null",
                                      R"({"code":0})", R"({"code":0,"detail":"offline"})");
    CAPTURE(body);
    CHECK_FALSE(parse_flashforge_detail(body).answered);
}

TEST_CASE("A camera address that isn't plain http is ignored", "[FleetFlashforge]")
{
    const std::string url = GENERATE(as<std::string>{}, "javascript:alert(1)", "http://a/\" onerror=\"x", "", "rtsp://10.0.0.5/live");
    CAPTURE(url);
    CHECK(parse_flashforge_detail(detail_with({{"status", "ready"}, {"cameraStreamUrl", url}})).camera_url.empty());
}

TEST_CASE("A Flashforge discovery packet gives the name, serial and model", "[FleetFlashforge]")
{
    // 40 characters, the stock discovery cuts serials off at 32
    const std::string serial = "SN0123456789012345678901234567890123456X";
    const auto        packet = discovery_packet("Workshop", serial, 0x2B71, 41);

    const auto printer = parse_flashforge_discovery(packet.data(), packet.size(), "10.0.0.7");
    REQUIRE(printer.has_value());
    CHECK(printer->kind == LinkKind::Flashforge);
    CHECK(printer->name == "Workshop");
    CHECK(printer->serial == serial);
    CHECK(printer->model == "Creator 5 Pro");
    CHECK(printer->host == "10.0.0.7");
    CHECK(printer->needs_code);
}

TEST_CASE("Discovery packets that are short, empty or garbled don't break anything", "[FleetFlashforge]")
{
    const auto full = discovery_packet("Workshop", SERIAL, 0x2B71, 41);
    CHECK_FALSE(parse_flashforge_discovery(full.data(), 0xC3, "10.0.0.7").has_value());
    CHECK(parse_flashforge_discovery(full.data(), 0xC4, "10.0.0.7").has_value());

    const std::vector<unsigned char> zeros(276, 0);
    CHECK_FALSE(parse_flashforge_discovery(zeros.data(), zeros.size(), "10.0.0.7").has_value());

    const std::vector<unsigned char> noise(276, 0xFF); // not valid UTF-8 and never terminated
    const auto printer = parse_flashforge_discovery(noise.data(), noise.size(), "10.0.0.7");
    REQUIRE(printer.has_value());
    CHECK(printer->model == "Flashforge");
    CHECK_NOTHROW(json(printer->name).dump());
}

TEST_CASE("The discovery broadcast follows the adapter's real subnet size", "[FleetFlashforge]")
{
    const auto broadcast = [](const char* address, unsigned bits) {
        return net::ip::address_v4(flashforge_broadcast(net::ip::make_address_v4(address).to_uint(), bits)).to_string();
    };
    CHECK(broadcast("192.168.1.20", 24) == "192.168.1.255");
    CHECK(broadcast("192.168.5.20", 22) == "192.168.7.255");
    CHECK(broadcast("172.20.96.1", 20) == "172.20.111.255");
    CHECK(broadcast("10.0.0.5", 32) == "10.0.0.5");
    CHECK(broadcast("10.0.0.5", 0) == "255.255.255.255");
}

TEST_CASE("Filament mappings use the project's filament number and the printer's slot number", "[FleetFlashforge]")
{
    const json mappings = flashforge_material_mappings({pairing(0, 3), pairing(2, 1)});
    REQUIRE(mappings.size() == 2);
    CHECK(mappings[0]["toolId"] == 0);
    CHECK(mappings[0]["slotId"] == 3);
    CHECK(mappings[1]["toolId"] == 2);
    CHECK(mappings[1]["slotId"] == 1);
    CHECK(mappings[1]["materialName"] == "PLA");
    CHECK(mappings[1]["toolMaterialColor"] == "#FF0000");
    CHECK(mappings[1]["slotMaterialColor"] == "#2E54DD");
}

TEST_CASE("A cancelled Flashforge print counts as one that failed", "[FleetFlashforge]")
{
    CHECK(parse_flashforge_detail(detail_with({{"status", "cancel"}})).status.last_print_failed);
    CHECK_FALSE(parse_flashforge_detail(detail_with({{"status", "completed"}})).status.last_print_failed);
}

TEST_CASE("Sending to a Flashforge uploads first and starts with the mappings", "[FleetFlashforge]")
{
    FakeFlashforge::Setup setup;
    setup.busy_replies = 1; // says ready a moment too early
    FakeFlashforge   printer(setup);
    FlashforgeLink   link(record(), quick_options(printer.port()));
    const SlicedFile sliced;

    const Result result = send_to(link, sliced.request());
    INFO(result.error);
    REQUIRE(result.ok);

    const auto uploads = printer.requests("/uploadGcode");
    REQUIRE(uploads.size() == 1);
    CHECK(uploads[0].print_now == "false");
    CHECK(uploads[0].material_mappings == "W10="); // "[]"
    CHECK_THAT(uploads[0].body, ContainsSubstring("benchy.gcode.3mf"));
    CHECK_THAT(uploads[0].body, ContainsSubstring("not really a zip"));

    const auto starts = printer.requests("/printGcode");
    REQUIRE(starts.size() == 2);
    const json order = json::parse(starts.back().body);
    CHECK(order["fileName"] == "benchy.gcode.3mf");
    REQUIRE(sliced.request().level_bed);
    CHECK(order["levelingBeforePrint"] == false); // never on this printer
    CHECK(order["materialMappings"] == flashforge_material_mappings(sliced.request().assignments));
}

TEST_CASE("An upload without starting leaves the Flashforge alone", "[FleetFlashforge]")
{
    FakeFlashforge   printer({});
    FlashforgeLink   link(record(), quick_options(printer.port()));
    const SlicedFile sliced;
    SendRequest      request = sliced.request();
    request.start = false;

    CHECK(send_to(link, request).ok);
    CHECK(printer.requests("/uploadGcode").size() == 1);
    CHECK(printer.requests("/printGcode").empty());
}

TEST_CASE("A Flashforge that says OK but never starts is a failed send", "[FleetFlashforge]")
{
    FakeFlashforge::Setup setup;
    setup.starts_prints = false;
    FakeFlashforge   printer(setup);
    FlashforgeLink   link(record(), quick_options(printer.port()));
    const SlicedFile sliced;

    const Result result = send_to(link, sliced.request());
    CHECK_FALSE(result.ok);
    CHECK(result.start_sent); // it may still begin, so sending it again isn't safe
    CHECK_THAT(result.error, ContainsSubstring("never started"));
    CHECK(printer.requests("/printGcode").size() == 1);
}

TEST_CASE("A spool swapped during the upload keeps the Flashforge from starting", "[FleetFlashforge]")
{
    FakeFlashforge::Setup setup;
    setup.later_color = "#000000";
    FakeFlashforge   printer(setup);
    FlashforgeLink   link(record(), quick_options(printer.port()));
    const SlicedFile sliced;

    const Result result = send_to(link, sliced.request());
    CHECK_FALSE(result.ok);
    CHECK_FALSE(result.start_sent);
    CHECK_THAT(result.error, ContainsSubstring("Slot 1"));
    CHECK_THAT(result.error, ContainsSubstring("wasn't started"));
    CHECK(printer.requests("/uploadGcode").size() == 1);
    CHECK(printer.requests("/printGcode").empty());
}

TEST_CASE("A Flashforge answer without its slots is asked for again", "[FleetFlashforge]")
{
    FakeFlashforge::Setup setup;
    setup.slotless_replies = 2;
    FakeFlashforge   printer(setup);
    FlashforgeLink   link(record(), quick_options(printer.port()));
    const SlicedFile sliced;

    const Result result = send_to(link, sliced.request());
    CHECK(result.error == "");
    CHECK(result.ok);
    CHECK(printer.requests("/printGcode").size() == 1);
}

TEST_CASE("An empty slot list from a Flashforge isn't an empty printer", "[FleetFlashforge]")
{
    const json no_slots{{"slotInfos", json::array()}};
    CHECK_FALSE(parse_flashforge_detail(detail_with({{"status", "ready"}, {"matlStationInfo", no_slots}})).status.slots_known);
    CHECK_FALSE(parse_flashforge_detail(detail_with({{"status", "ready"}, {"platTemp", 20}})).status.slots_known);

    FakeFlashforge printer({});
    FlashforgeLink link(record(), quick_options(printer.port()));
    CHECK(link.poll().slots_known);
}

TEST_CASE("The Flashforge light is read and only counts as switched once it shows", "[FleetFlashforge]")
{
    const bool obeys = GENERATE(true, false);
    CAPTURE(obeys);
    FakeFlashforge::Setup setup;
    setup.obeys_control = obeys;
    FakeFlashforge printer(setup);
    FlashforgeLink link(record(), quick_options(printer.port()));

    CHECK(link.poll().light == false);
    const Result result = link.set_light(true);
    CHECK(result.ok == obeys);
    CHECK(link.poll().light == obeys);
}

TEST_CASE("A Flashforge takes jobs again once its plate is confirmed clear", "[FleetFlashforge]")
{
    const std::string state = GENERATE(as<std::string>{}, "completed", "cancel");
    const bool        obeys = GENERATE(true, false);
    CAPTURE(state, obeys);
    FakeFlashforge::Setup setup;
    setup.state         = state;
    setup.obeys_control = obeys;
    FakeFlashforge printer(setup);
    FlashforgeLink link(record(), quick_options(printer.port()));

    CHECK(link.poll().plate_waiting);
    const Result result = link.confirm_plate_clear();
    CHECK(result.ok == obeys);
    CHECK(result.error.empty() == obeys);
    const PrinterStatus after = link.poll();
    CHECK(after.plate_waiting != obeys);
    CHECK((after.state == PrinterState::Idle) == obeys);
}

TEST_CASE("A Flashforge in the middle of something is never told its plate is clear", "[FleetFlashforge]")
{
    const std::string state = GENERATE(as<std::string>{}, "printing", "heating", "pause", "pausing", "canceling", "busy", "error");
    CAPTURE(state);
    FakeFlashforge::Setup setup;
    setup.state = state;
    FakeFlashforge printer(setup);
    FlashforgeLink link(record(), quick_options(printer.port()));

    CHECK_FALSE(link.poll().plate_waiting);
    CHECK_FALSE(link.confirm_plate_clear().ok);
    for (const Request& request : printer.requests("/control")) // opening the camera is fine
        CHECK_THAT(request.body, !ContainsSubstring("stateCtrl_cmd"));
}

TEST_CASE("A plate already confirmed on the Flashforge's screen needs no command", "[FleetFlashforge]")
{
    FakeFlashforge printer({});
    FlashforgeLink link(record(), quick_options(printer.port()));

    CHECK(link.confirm_plate_clear().ok);
    for (const Request& request : printer.requests("/control")) // opening the camera is fine
        CHECK_THAT(request.body, !ContainsSubstring("stateCtrl_cmd"));
}

TEST_CASE("Changing one Flashforge nozzle repeats every other temperature", "[FleetFlashforge]")
{
    FakeFlashforge::Setup setup;
    setup.state         = "printing";
    setup.obeys_control = GENERATE(true, false);
    setup.extra         = json::parse(R"({"pid":41,"platTemp":60,"platTargetTemp":60,"chamberTemp":38,"chamberTargetTemp":40,
        "nozzleTemps":[220,30,150,30],"nozzleTargetTemps":[220,0,150,0]})");
    const bool     obeys = setup.obeys_control;
    FakeFlashforge printer(setup);
    FlashforgeLink link(record(), quick_options(printer.port()));

    CHECK(link.adjust(SettingKind::Nozzle, 2, 200).ok == obeys);
    // The link also asks for the camera on its own.
    const auto temperature_commands = [&printer] {
        std::vector<Request> sent = printer.requests("/control");
        sent.erase(std::remove_if(sent.begin(), sent.end(), [](const Request& r) { return r.body.find("temperatureCtl_cmd") == std::string::npos; }),
                   sent.end());
        return sent;
    };
    const std::vector<Request> sent = temperature_commands();
    REQUIRE(sent.size() == 1);
    const json payload = json::parse(sent[0].body)["payload"];
    CHECK(payload["cmd"] == "temperatureCtl_cmd");
    CHECK(payload["args"]["nozzles"].get<std::vector<double>>() == std::vector<double>{-200, -200, 200, -200}); // a colour change may be heating another one
    CHECK(payload["args"]["platform"].get<double>() == -200);
    CHECK(payload["args"]["chamber"].get<double>() == -200);

    CHECK_FALSE(link.adjust(SettingKind::Nozzle, 0, 100).ok); // it is printing with that one
    CHECK(temperature_commands().size() == 1);
}

TEST_CASE("Changing the Flashforge speed keeps fans and height as they are", "[FleetFlashforge]")
{
    const FlashforgeDetail now = parse_flashforge_detail(detail_with({{"status", "printing"}, {"printSpeedAdjust", 100}, {"coolingFanSpeed", 80},
        {"coolingFanLeftSpeed", 10}, {"chamberFanSpeed", 30}, {"zAxisCompensation", 0.05}}));
    const json payload = flashforge_setting_payload(now, SettingKind::Speed, 0, 120);
    CHECK(payload["cmd"] == "printerCtl_cmd");
    CHECK(payload["args"]["speed"].get<double>() == 120);
    for (const char* other : {"coolingFan", "coolingLeftFan", "chamberFan", "zAxisCompensation"})
        CHECK(payload["args"][other].get<double>() == -200);

    const json raised = flashforge_setting_payload(now, SettingKind::HeightOffset, 0, 0.1);
    CHECK_THAT(raised["args"]["zAxisCompensation"].get<double>(), WithinAbs(0.1, 1e-9));
    CHECK(raised["args"]["speed"].get<double>() == -200);
    CHECK(flashforge_setting_payload(now, SettingKind::HeightOffset, 0, 0)["args"]["zAxisCompensation"].get<double>() == -100);
}

TEST_CASE("Only the Pro offers chamber heat and only a print offers speed", "[FleetFlashforge]")
{
    const auto offers = [](const json& detail, SettingKind kind) {
        const std::vector<Setting> settings = parse_flashforge_detail(detail_with(detail)).status.settings;
        return std::any_of(settings.begin(), settings.end(), [kind](const Setting& s) { return s.kind == kind; });
    };
    json detail = {{"status", "ready"}, {"pid", 41}, {"chamberTemp", 30}, {"chamberTargetTemp", 0}, {"printSpeedAdjust", 0}};
    CHECK(offers(detail, SettingKind::Chamber));
    CHECK_FALSE(offers(detail, SettingKind::Speed));
    detail["pid"]    = 40;
    detail["status"] = "printing";
    CHECK_FALSE(offers(detail, SettingKind::Chamber));
    CHECK(offers(detail, SettingKind::Speed));
}

TEST_CASE("A Flashforge that says nothing about a light has none to switch", "[FleetFlashforge]")
{
    CHECK_FALSE(parse_flashforge_detail(detail_with({{"status", "ready"}, {"platTemp", 20}})).status.light.has_value());
}

TEST_CASE("Nothing is uploaded to a Flashforge that isn't free to start", "[FleetFlashforge]")
{
    FakeFlashforge::Setup setup;
    setup.state = GENERATE(as<std::string>{}, "printing", "pause", "busy", "completed", "error", "dancing");
    CAPTURE(setup.state);
    FakeFlashforge   printer(setup);
    FlashforgeLink   link(record(), quick_options(printer.port()));
    const SlicedFile sliced;

    const Result result = send_to(link, sliced.request());
    CHECK_FALSE(result.ok);
    CHECK_FALSE(result.error.empty());
    CHECK(printer.requests("/uploadGcode").empty());
}

TEST_CASE("A pairing the Flashforge can't print is refused before the upload", "[FleetFlashforge]")
{
    FakeFlashforge   printer({});
    FlashforgeLink   link(record(), quick_options(printer.port()));
    const SlicedFile sliced;
    SendRequest      request = sliced.request();

    SECTION("no pairing at all") { request.assignments.clear(); }
    SECTION("the slot is empty") { request.assignments = {pairing(0, 4)}; }
    SECTION("the slot doesn't exist") { request.assignments = {pairing(0, 5)}; }
    SECTION("two filaments share a slot") { request.assignments = {pairing(0, 1), pairing(1, 1)}; }
    SECTION("the spool was swapped for another material")
    {
        request.assignments                  = {pairing(0, 1)};
        request.assignments[0].slot.material = "PETG";
    }
    SECTION("the spool was swapped for another colour")
    {
        request.assignments               = {pairing(0, 1)};
        request.assignments[0].slot.color = "#00FF00";
    }
    SECTION("plain G-code, which loses the pairing") { request.file_path = "benchy.gcode"; }

    const Result result = send_to(link, request);
    CHECK_FALSE(result.ok);
    CHECK_FALSE(result.error.empty());
    CHECK(printer.requests("/uploadGcode").empty());
}

TEST_CASE("A cancelled send never starts the Flashforge", "[FleetFlashforge]")
{
    FakeFlashforge          printer({});
    FlashforgeLink          link(record(), quick_options(printer.port()));
    const SlicedFile        sliced;
    const std::atomic<bool> cancelled{true};

    CHECK_FALSE(link.send(sliced.request(), {}, cancelled).ok);
    CHECK(printer.requests("/printGcode").empty());
}

TEST_CASE("A refused check code is not tried again on every poll", "[FleetFlashforge]")
{
    FakeFlashforge printer({});
    FlashforgeLink link(record("wrong"), quick_options(printer.port()));

    CHECK(link.poll().state == PrinterState::NeedsAuth);
    const PrinterStatus again = link.poll();
    CHECK(again.state == PrinterState::NeedsAuth);
    CHECK_THAT(again.message, ContainsSubstring("check code"));
    CHECK(printer.requests("/detail").size() == 1);
}

TEST_CASE("A Flashforge with LAN mode off asks for LAN mode and takes no print", "[FleetFlashforge]")
{
    FakeFlashforge::Setup setup;
    setup.lan_mode = false;
    FakeFlashforge   printer(setup);
    FlashforgeLink   link(record(), quick_options(printer.port()));
    const SlicedFile sliced;

    const PrinterStatus status = link.poll();
    CHECK(status.state == PrinterState::NeedsAuth);
    CHECK_THAT(status.message, ContainsSubstring("LAN"));

    const Result result = send_to(link, sliced.request());
    CHECK_FALSE(result.ok);
    CHECK_THAT(result.error, ContainsSubstring("LAN"));
    CHECK(printer.requests("/uploadGcode").empty());
}

TEST_CASE("Flashforge controls count only once the printer's state changes", "[FleetFlashforge]")
{
    using Case = std::tuple<JobAction, std::string>;
    const auto [action, state] = GENERATE(Case{JobAction::Pause, "printing"}, Case{JobAction::Resume, "pause"}, Case{JobAction::Cancel, "printing"});
    const bool obeys = GENERATE(true, false);
    CAPTURE(state, obeys);

    FakeFlashforge::Setup setup;
    setup.state         = state;
    setup.obeys_control = obeys;
    FakeFlashforge printer(setup);
    FlashforgeLink link(record(), quick_options(printer.port()));

    const Result result = link.control(action);
    CHECK(result.ok == obeys);
    CHECK(result.error.empty() == obeys);
}

TEST_CASE("A Flashforge with nothing to control gets no command", "[FleetFlashforge]")
{
    const JobAction action = GENERATE(JobAction::Pause, JobAction::Resume, JobAction::Cancel);
    FakeFlashforge  printer({});
    FlashforgeLink  link(record(), quick_options(printer.port()));

    CHECK_FALSE(link.control(action).ok);
    for (const Request& request : printer.requests("/control"))
        CHECK_THAT(request.body, !ContainsSubstring("jobCtl_cmd"));
}

TEST_CASE("A Flashforge that got a new IP is found again by its serial", "[FleetFlashforge]")
{
    FakeFlashforge printer({});
    PrinterRecord  moved = record();
    moved.host = "127.0.0.2"; // nobody listens there

    int               lookups = 0;
    FlashforgeOptions options = quick_options(printer.port());
    options.discover = [&lookups](const std::atomic<bool>&) {
        ++lookups;
        DiscoveredPrinter neighbour;
        neighbour.serial = "SNOTHER";
        neighbour.host   = "127.0.0.3";
        DiscoveredPrinter ours;
        ours.serial = SERIAL;
        ours.host   = "127.0.0.1";
        return std::vector<DiscoveredPrinter>{neighbour, ours};
    };
    FlashforgeLink link(moved, options);

    CHECK(link.poll().state == PrinterState::Idle);
    CHECK(link.camera().url == "http://127.0.0.1:8080/?action=stream");
    CHECK(link.poll().state == PrinterState::Idle);
    CHECK(lookups == 1);
}

TEST_CASE("A Flashforge that is switched off is offline and isn't searched for on every poll", "[FleetFlashforge]")
{
    PrinterRecord nowhere = record();
    nowhere.host.clear(); // keeps the test from waiting for a connect timeout

    int               lookups = 0;
    FlashforgeOptions options = quick_options(1);
    options.discover = [&lookups](const std::atomic<bool>&) {
        ++lookups;
        return std::vector<DiscoveredPrinter>();
    };
    FlashforgeLink link(nowhere, options);

    const PrinterStatus status = link.poll();
    CHECK(status.state == PrinterState::Offline);
    CHECK_THAT(status.message, ContainsSubstring("Creator"));
    CHECK(link.poll().state == PrinterState::Offline);
    CHECK(lookups == 1);
}

TEST_CASE("A Flashforge slot only counts as set once the printer shows it", "[FleetFlashforge][SpoolEdit]")
{
    FakeFlashforge::Setup setup;
    setup.obeys_control = GENERATE(true, false);
    setup.knows_colors  = GENERATE(true, false);
    const bool works    = setup.obeys_control && setup.knows_colors;
    FakeFlashforge printer(setup);
    FlashforgeLink link(record(), quick_options(printer.port()));

    CHECK(link.set_spool({0, 2, "PETG", "#F82D29"}).ok == works);
    json sent;
    for (const Request& request : printer.requests("/control"))
        if (request.body.find("msConfig_cmd") != std::string::npos)
            sent = json::parse(request.body)["payload"]["args"];
    CHECK(sent == json{{"slot", 2}, {"mt", "PETG"}, {"rgb", "#F82D29"}});
    if (works)
        CHECK(link.poll().slots[1].material == "PETG");
}

TEST_CASE("A Flashforge isn't asked for a colour it would turn white", "[FleetFlashforge][SpoolEdit]")
{
    FakeFlashforge printer({});
    FlashforgeLink link(record(), quick_options(printer.port()));
    CHECK_FALSE(link.set_spool({0, 2, "PLA", "#112233"}).ok);
    CHECK_FALSE(link.set_spool({0, 2, "Generic PLA", "#FFFFFF"}).ok); // not one of its names
    CHECK_FALSE(link.set_spool({0, 4, "PLA", "#FFFFFF"}).ok);         // empty
    for (const Request& request : printer.requests("/control"))
        CHECK(request.body.find("msConfig_cmd") == std::string::npos);
}
