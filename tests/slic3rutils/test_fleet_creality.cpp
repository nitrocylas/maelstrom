#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <nlohmann/json.hpp>

#include "slic3r/Fleet/CrealityLink.hpp"
#include "slic3r/Utils/CrealityPrint.hpp"
#include "test_utils.hpp"

using namespace Slic3r;
using namespace Slic3r::Fleet;
using Catch::Matchers::WithinAbs;

namespace {

namespace beast     = boost::beast;
namespace http      = beast::http;
namespace websocket = beast::websocket;
namespace net       = boost::asio;
using tcp           = net::ip::tcp;
using json          = nlohmann::json;

const char* const IDLE_STATUS     = R"({"state":0,"deviceState":0,"nozzleTemp":"25.500000","printFileName":""})";
const char* const PRINTING_STATUS = R"({"state":1,"printProgress":0,"printFileName":"/mnt/UDISK/printer_data/gcodes/benchy.gcode"})";
const char* const CFS_WITH_WHITE_PLA = R"({"boxsInfo":{"materialBoxs":[
    {"id":0,"type":1,"state":0,"materials":[{"id":0,"type":"PLA","color":"#01b04ae","state":1}]},
    {"id":1,"type":0,"state":1,"materials":[
        {"id":0,"type":"PLA","name":"Hyper PLA","color":"#0ffffff","percent":95,"state":2},
        {"id":1,"type":"","name":"","color":"","state":0}]},
    {"id":2,"type":0,"state":0,"materials":[{"id":0,"type":"ABS","color":"#0000000","state":1}]}]}})";

std::string to_base64(const std::string& text)
{
    std::string encoded(beast::detail::base64::encoded_size(text.size()), '\0');
    encoded.resize(beast::detail::base64::encode(encoded.data(), text.data(), text.size()));
    return encoded;
}

std::string from_base64(const std::string& encoded)
{
    std::string text(beast::detail::base64::decoded_size(encoded.size()) + 1, '\0');
    text.resize(beast::detail::base64::decode(text.data(), encoded.data(), encoded.size()).first);
    return text;
}

// A K2 that answers on one port for everything: upload, websocket and camera.
class FakeK2
{
public:
    explicit FakeK2(bool takes_jobs = true) : m_takes_jobs(takes_jobs)
    {
        m_accept_thread = std::thread([this] { accept_loop(); });
    }

    // Links have to be gone by now, their connections are what the threads are reading from.
    ~FakeK2()
    {
        m_stopping = true;
        net::io_context   ioc;
        tcp::socket       wake{ioc};
        beast::error_code ec;
        wake.connect(m_acceptor.local_endpoint(), ec);
        m_accept_thread.join();
        for (std::thread& connection : m_connections)
            connection.join();
    }

    CrealityPorts ports() const
    {
        const int port = m_acceptor.local_endpoint().port();
        return {port, port, port, port};
    }

    void set_status(const std::string& status)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status = status;
    }

    // An empty list means that it never answers the question.
    void set_boxes(const std::string& boxes)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_boxes = boxes;
    }

    void set_info(const std::string& info)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info = info;
    }

    // For what happens at the printer meanwhile. Set them before the link connects, they run on the printer's threads.
    std::function<void()> on_upload;
    std::function<void()> on_file_list;

    std::vector<std::string> received(const std::string& key)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<std::string>    found;
        for (const std::string& message : m_messages)
            if (message.find(key) != std::string::npos)
                found.push_back(message);
        return found;
    }

    int uploads()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_uploads;
    }

    std::string camera_offer()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_camera_offer;
    }

private:
    void accept_loop()
    {
        for (;;) {
            auto              ioc = std::make_unique<net::io_context>();
            tcp::socket       socket{*ioc};
            beast::error_code ec;
            m_acceptor.accept(socket, ec);
            if (ec || m_stopping)
                return;
            m_connections.emplace_back([this, ioc = std::move(ioc), socket = std::move(socket)]() mutable { serve(std::move(socket)); });
        }
    }

    void serve(tcp::socket socket)
    {
        beast::flat_buffer               buffer;
        http::request<http::string_body> request;
        beast::error_code                ec;
        http::read(socket, buffer, request, ec);
        if (ec)
            return;
        if (websocket::is_upgrade(request))
            serve_websocket(std::move(socket), request);
        else
            serve_http(socket, request);
    }

    void serve_http(tcp::socket& socket, const http::request<http::string_body>& request)
    {
        http::response<http::string_body> response{http::status::ok, request.version()};
        const std::string                 target(request.target());
        response.body() = "{}";
        if (target == "/info") {
            std::lock_guard<std::mutex> lock(m_mutex);
            response.body() = m_info;
        } else if (target.rfind("/upload/", 0) == 0) {
            if (on_upload)
                on_upload();
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_uploads;
        } else if (target == "/call/webrtc_local") {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_camera_offer  = request.body();
            response.body() = to_base64(R"({"type":"answer","sdp":"v=0\r\nprinter\r\n"})");
        } else
            response.result(http::status::not_found);
        response.keep_alive(false);
        response.prepare_payload();
        beast::error_code ec;
        http::write(socket, response, ec);
    }

    void serve_websocket(tcp::socket socket, const http::request<http::string_body>& request)
    {
        websocket::stream<tcp::socket> ws{std::move(socket)};
        beast::error_code              ec;
        ws.accept(request, ec);
        ws.text(true);
        if (!ec)
            ws.write(net::buffer(std::string(R"({"ModeCode":"heart_beat"})")), ec);
        while (!ec) {
            beast::flat_buffer buffer;
            ws.read(buffer, ec);
            if (ec)
                return;
            const std::string reply = reply_to(beast::buffers_to_string(buffer.data()));
            if (!reply.empty())
                ws.write(net::buffer(reply), ec);
        }
    }

    std::string reply_to(const std::string& message)
    {
        const bool wants_file_list = message.find("reqGcodeFile") != std::string::npos;
        if (wants_file_list && on_file_list)
            on_file_list();
        std::lock_guard<std::mutex> lock(m_mutex);
        m_messages.push_back(message);
        if (wants_file_list)
            return R"({"retGcodeFileInfo2":[{"name":"benchy.gcode","path":"/mnt/UDISK/printer_data/gcodes/benchy.gcode"}]})";
        if (message.find("boxsInfo") != std::string::npos)
            return m_boxes;
        if (message.find("modifyMaterial") != std::string::npos && !ignores_settings) {
            const json wanted = json::parse(message)["params"]["modifyMaterial"];
            json       boxes  = json::parse(m_boxes);
            for (json& box : boxes["boxsInfo"]["materialBoxs"])
                for (json& material : box["materials"])
                    if (box["id"] == wanted["boxId"] && material["id"] == wanted["id"])
                        material.update(wanted);
            m_boxes = boxes.dump();
        }
        if (message.find("lightSw") != std::string::npos) {
            json status       = json::parse(m_status);
            status["lightSw"] = json::parse(message)["params"]["lightSw"];
            m_status          = status.dump();
        }
        if (message.find("bedTempControl") != std::string::npos && !ignores_settings) {
            json status              = json::parse(m_status);
            status["targetBedTemp0"] = json::parse(message)["params"]["bedTempControl"]["val"];
            m_status                 = status.dump();
        }
        const bool pauses = message.find(R"("pause":1)") != std::string::npos;
        if (pauses && state_after_pause >= 0)
            set_state(state_after_pause);
        if (message.find(R"("pause":0)") != std::string::npos)
            set_state(1);
        if (message.find(R"("stop":1)") != std::string::npos)
            set_state(4);
        if (message.find("multiColorPrint") != std::string::npos || message.find("opGcodeFile") != std::string::npos)
            m_status = m_takes_jobs ? PRINTING_STATUS : R"({"state":0,"err":{"errcode":2564,"key":2564}})";
        return message == "ok" ? std::string() : m_status;
    }

    void set_state(int state)
    {
        json status     = json::parse(m_status);
        status["state"] = state;
        m_status        = status.dump();
    }

public:
    std::atomic<bool> ignores_settings{false};
    std::atomic<int>  state_after_pause{5}; // -1 = it takes the message and prints on

private:
    const bool               m_takes_jobs;
    net::io_context          m_accept_ioc;
    tcp::acceptor            m_acceptor{m_accept_ioc, {net::ip::make_address("127.0.0.1"), 0}};
    std::atomic<bool>        m_stopping{false};
    std::thread              m_accept_thread;
    std::vector<std::thread> m_connections;
    std::mutex               m_mutex;
    std::string              m_status = IDLE_STATUS;
    std::string              m_boxes  = CFS_WITH_WHITE_PLA;
    std::string              m_info   = R"({"model":"F021"})";
    std::vector<std::string> m_messages;
    std::string              m_camera_offer;
    int                      m_uploads = 0;
};

PrinterRecord local_record()
{
    PrinterRecord record;
    record.kind = LinkKind::Creality;
    record.host = "127.0.0.1";
    return record;
}

SlotAssignment assign(int filament, int unit, int slot_index)
{
    SlotAssignment assignment;
    assignment.filament.index    = filament;
    assignment.filament.material = "PLA";
    assignment.filament.color    = "#FEFEFE";
    assignment.slot.unit         = unit;
    assignment.slot.index        = slot_index;
    assignment.slot.label        = "1A";
    assignment.slot.loaded       = true;
    assignment.slot.material     = "PLA";
    assignment.slot.color        = "#FFFFFF";
    return assignment;
}

SendRequest benchy_request(const ScopedTemporaryFile& gcode)
{
    std::ofstream(gcode.string()) << "G28\n";
    SendRequest request;
    request.file_path   = gcode.string();
    request.remote_name = "benchy.gcode";
    request.start       = true;
    request.level_bed   = false;
    request.assignments = {assign(0, 1, 0)};
    return request;
}

} // namespace

TEST_CASE("CFS slots keep the printer's own box and slot ids", "[FleetCreality]")
{
    const std::vector<FilamentSlot> slots = parse_creality_boxes(json::parse(CFS_WITH_WHITE_PLA)["boxsInfo"]);

    REQUIRE(slots.size() == 3); // the unplugged CFS is left out
    CHECK(slots[0].external);
    CHECK(slots[0].unit == 0);
    CHECK(slots[0].color == "#1B04AE");
    CHECK(slots[1].unit == 1);
    CHECK(slots[1].index == 0);
    CHECK(slots[1].label == "1A");
    CHECK(slots[1].loaded);
    CHECK(slots[1].name == "Hyper PLA");
    CHECK(slots[1].color == "#FFFFFF");
    CHECK(slots[1].remaining_percent == 95);
    CHECK(slots[2].label == "1B");
    CHECK_FALSE(slots[2].loaded);
}

TEST_CASE("A two-tone spool is matched by its first colour", "[FleetCreality]")
{
    const json boxes = json::parse(
        R"({"materialBoxs":[{"id":1,"type":0,"state":1,"materials":[{"id":2,"type":"PLA","color":"#0ffa800,#0ff97e1","state":1}]}]})");

    const std::vector<FilamentSlot> slots = parse_creality_boxes(boxes);

    REQUIRE(slots.size() == 1);
    CHECK(slots[0].color == "#FFA800");
}

TEST_CASE("Moonraker's box object gives the same slot ids as the websocket", "[FleetCreality]")
{
    const std::vector<FilamentSlot> slots = parse_creality_moonraker_boxes(
        R"({"result":{"status":{"box":{"same_material":[["005001","0ffffff",["T2B"],"PLA"]],
            "T2":{"state":"connect","material_type":["-1","005001","-1","-1"],"color_value":["-1","0ffffff","-1","-1"]}}}}})");

    REQUIRE(slots.size() == 1);
    CHECK(slots[0].unit == 2);
    CHECK(slots[0].index == 1);
    CHECK(slots[0].label == "2B");
    CHECK(slots[0].color == "#FFFFFF");
}

TEST_CASE("The time left on a K2 follows the print, not the slicer's guess", "[Fleet]")
{
    // The Kirby body of December 13: the slicer said 65635 s, at 80% it had taken 65713 already.
    constexpr double SLICED = 65635, REAL = 65713 / 0.8035;
    const auto shown_at = [&](int percent) {
        const double elapsed = REAL * percent / 100;
        const double printer = elapsed < SLICED ? SLICED - elapsed : REAL - elapsed; // what the K2 does
        return creality_seconds_left({elapsed, percent, printer, elapsed});
    };

    SECTION("It never jumps back up, and is right from the middle on") {
        for (int percent = 1; percent < 100; ++percent) {
            CAPTURE(percent);
            CHECK(shown_at(percent + 1) < shown_at(percent));
            if (percent >= 50)
                CHECK_THAT(shown_at(percent), WithinAbs(REAL * (100 - percent) / 100, 60));
        }
        CHECK(SLICED - REAL * 0.79 < 3600); // where the printer said less than an hour
        CHECK(shown_at(79) > 4 * 3600);
    }
    SECTION("It counts down inside a percent, but not past the next one") {
        const double start = creality_seconds_left({50000, 70, 15000, 50000});
        CHECK_THAT(creality_seconds_left({50060, 70, 14940, 50000}), WithinAbs(start - 60, 1e-6));
        CHECK_THAT(creality_seconds_left({53000, 70, 12000, 50000}), WithinAbs(53000 * 0.29 / 0.71, 1e-6));
    }
    SECTION("Before the first percent, or without the time printed, it is the printer's number") {
        CHECK(creality_seconds_left({30, 0, 7200, std::nullopt}) == 7200);
        CHECK(creality_seconds_left({0, 40, 7200, std::nullopt}) == 7200);
    }
    SECTION("A new job doesn't start from the percent of the old one") {
        CrealityTelemetry telemetry;
        telemetry.merge(R"({"state":1,"printProgress":98,"printJobTime":9800,"printLeftTime":200})");
        telemetry.merge(R"({"printProgress":99})"); // seen to start, at 9800 s
        telemetry.merge(R"({"printProgress":10,"printJobTime":1000,"printLeftTime":9000})");
        CHECK(telemetry.status().seconds_left == static_cast<int>(creality_seconds_left({1000, 10, 9000, std::nullopt})));
    }
    SECTION("Finished printing") {
        CHECK(creality_seconds_left({9000, 100, 0, 9000}) == 0);
    }
}

TEST_CASE("Partial Creality messages add up to one status", "[FleetCreality]")
{
    CrealityTelemetry telemetry;
    CHECK(telemetry.merge(R"({"state":1,"printProgress":10,"printFileName":"/mnt/UDISK/printer_data/gcodes/benchy.gcode"})"));
    CHECK(telemetry.merge(R"({"nozzleTemp":"219.500000","targetNozzleTemp":220,"boxTemp":38})"));
    CHECK(telemetry.merge(R"({"printProgress":42,"layer":12,"TotalLayer":80,"printLeftTime":600})"));
    CHECK_FALSE(telemetry.merge(R"({"connectionCount":2})"));
    CHECK_FALSE(telemetry.merge("not json"));

    const PrinterStatus status = telemetry.status();

    CHECK(status.state == PrinterState::Printing);
    CHECK(status.job_name == "benchy.gcode");
    CHECK_THAT(status.progress, WithinAbs(0.42, 1e-9));
    CHECK(status.layer == 12);
    CHECK(status.total_layers == 80);
    CHECK(status.seconds_left == 600);
    REQUIRE(status.nozzles.size() == 1);
    CHECK_THAT(status.nozzles[0].current, WithinAbs(219.5, 1e-9));
    CHECK_THAT(status.nozzles[0].target, WithinAbs(220.0, 1e-9));
    CHECK(status.chamber.has_value());
}

TEST_CASE("Creality job states map to what Fleet may start on", "[FleetCreality]")
{
    const auto [message, expected] = GENERATE(table<std::string, PrinterState>({
        {R"({"state":0})", PrinterState::Idle},
        {R"({"state":1})", PrinterState::Printing},
        {R"({"state":2})", PrinterState::Finished},
        {R"({"state":4})", PrinterState::Idle},
        {R"({"state":5})", PrinterState::Paused},
        {R"({"state":6})", PrinterState::Busy},
        {R"({"state":7})", PrinterState::Busy},
        {R"({"state":8})", PrinterState::Preparing},
        {R"({"state":42})", PrinterState::Busy},
        {R"({"nozzleTemp":25})", PrinterState::Busy},
        {R"({"state":0,"deviceState":2})", PrinterState::Busy},
        {R"({"state":0,"withSelfTest":30})", PrinterState::Preparing},
        {R"({"state":0,"withSelfTest":100})", PrinterState::Idle},
        {R"({"state":0,"err":{"errcode":2564,"key":0}})", PrinterState::Error},
        {R"({"state":0,"repoPlrStatus":1})", PrinterState::Paused},
    }));
    CAPTURE(message);
    CrealityTelemetry telemetry;
    telemetry.merge(message);

    CHECK(telemetry.status().state == expected);
}

TEST_CASE("A leftover Creality error doesn't hide a running print", "[FleetCreality]")
{
    CrealityTelemetry telemetry;
    telemetry.merge(R"({"state":1,"err":{"errcode":2564,"key":2564}})");

    CHECK(telemetry.status().state == PrinterState::Printing);
    CHECK(telemetry.status().error_code == "2564");
    CHECK(telemetry.status().message.empty());
}

TEST_CASE("A K2 printing with an old CFS error says that it may miss the next jam", "[FleetCreality]")
{
    CrealityTelemetry telemetry;
    telemetry.merge(R"({"state":1,"err":{"errcode":2849,"key":2849,"value":"[1,\"D\"]"}})");

    CHECK(telemetry.status().state == PrinterState::Printing);
    CHECK(telemetry.status().message.find("may not report") != std::string::npos);
    CHECK(telemetry.status().message.find("slot 1D") != std::string::npos);

    telemetry.merge(R"({"err":{"errcode":2853,"key":2853,"value":""}})"); // only the humidity sensor
    CHECK(telemetry.status().message.empty());
}

TEST_CASE("Filaments past the fourth get the next CFS letter group", "[FleetCreality]")
{
    CHECK(creality_tool_id(0) == "T1A");
    CHECK(creality_tool_id(3) == "T1D");
    CHECK(creality_tool_id(4) == "T2A");
}

TEST_CASE("The start commands carry the G-code tool and the raw slot ids", "[FleetCreality]")
{
    // Filament 2 is not on this plate.
    const auto options  = creality_start_options({assign(0, 1, 3), assign(2, 2, 0)}, true);
    const auto commands = CrealityPrint::start_print_commands(true, "/gcodes/x.gcode", options);

    REQUIRE(commands.size() == 2);
    const json list = json::parse(commands[0])["params"]["colorMatch"]["list"];
    REQUIRE(list.size() == 2);
    CHECK(list[0]["id"] == "T1A");
    CHECK(list[0]["boxId"] == 1);
    CHECK(list[0]["materialId"] == 3);
    CHECK(list[0]["color"] == "#FFFFFF");
    CHECK(list[1]["id"] == "T1C");
    CHECK(list[1]["boxId"] == 2);
    CHECK(json::parse(commands[1])["params"]["multiColorPrint"]["enableSelfTest"] == 1);
}

TEST_CASE("A slot mapping the CFS can't follow is refused", "[FleetCreality]")
{
    std::vector<FilamentSlot> slots = {assign(0, 1, 0).slot, assign(0, 1, 1).slot};

    CHECK(check_creality_mapping({assign(0, 1, 0), assign(1, 1, 1)}, slots).ok);
    CHECK_FALSE(check_creality_mapping({}, slots).ok);
    CHECK_FALSE(check_creality_mapping({assign(0, 1, 2)}, slots).ok);
    CHECK_FALSE(check_creality_mapping({assign(0, 0, 0), assign(1, 1, 1)}, slots).ok);

    slots[0].color = "#000000";
    CHECK_FALSE(check_creality_mapping({assign(0, 1, 0)}, slots).ok);
    slots[1].loaded = false;
    CHECK_FALSE(check_creality_mapping({assign(1, 1, 1)}, slots).ok);
    CHECK(check_creality_mapping({}, {}).ok); // no CFS at all
}

TEST_CASE("Creality buttons answer the power loss question when there is one", "[FleetCreality]")
{
    CHECK(json::parse(creality_control_command(JobAction::Pause, false))["params"] == json::parse(R"({"pause":1})"));
    CHECK(json::parse(creality_control_command(JobAction::Resume, false))["params"] == json::parse(R"({"pause":0})"));
    CHECK(json::parse(creality_control_command(JobAction::Cancel, false))["params"] == json::parse(R"({"stop":1})"));
    CHECK(json::parse(creality_control_command(JobAction::Resume, true))["params"] == json::parse(R"({"repoPlrStatus":1})"));
    CHECK(json::parse(creality_control_command(JobAction::Cancel, true))["params"] == json::parse(R"({"repoPlrStatus":0})"));
}

TEST_CASE("Characters Creality firmware drops are gone before the upload", "[FleetCreality]")
{
    CHECK(creality_file_name("My part #2 (K&R).gcode") == "My_part_2_(KR).gcode");
    CHECK(creality_file_name("../x.gcode") == "x.gcode");
    CHECK(creality_file_name("#.gcode") == "job.gcode");
}

TEST_CASE("A camera offer keeps H264 and shows the PC's real address", "[FleetCreality]")
{
    const std::string offer = prepare_creality_offer("v=0\r\n"
                                                     "m=video 5000 UDP/TLS/RTP/SAVPF 96 102 103\r\n"
                                                     "a=candidate:1 1 udp 2113937151 0a1b-2c3d.local 5000 typ host\r\n"
                                                     "a=candidate:2 1 udp 2113937151 10.0.0.9 5001 typ host\r\n"
                                                     "a=rtpmap:96 VP8/90000\r\n"
                                                     "a=rtcp-fb:96 nack\r\n"
                                                     "a=rtpmap:102 H264/90000\r\n"
                                                     "a=fmtp:102 packetization-mode=1\r\n"
                                                     "a=rtpmap:103 rtx/90000\r\n"
                                                     "a=ssrc:1 cname:x\r\n",
                                                     "192.168.1.5");

    // The K2 only reads an address that has something behind its type.
    CHECK(offer.find("2113937151 192.168.1.5 5000 typ host generation 0\r\n") != std::string::npos);
    CHECK(offer.find(".local") == std::string::npos);
    CHECK(offer.find("10.0.0.9 5001") != std::string::npos);
    CHECK(offer.find("VP8") == std::string::npos);
    CHECK(offer.find("rtcp-fb:96") == std::string::npos);
    CHECK(offer.find("a=rtpmap:102 H264/90000\r\na=fmtp:102 packetization-mode=1\r\n") != std::string::npos);
    CHECK(offer.find("a=ssrc:1 cname:x\r\n") != std::string::npos);
}

TEST_CASE("A camera offer without H264 keeps its codecs", "[FleetCreality]")
{
    const std::string offer = "v=0\r\na=rtpmap:96 VP8/90000\r\n";

    CHECK(prepare_creality_offer(offer, "192.168.1.5") == offer);
}

TEST_CASE("A broken camera answer is an error", "[FleetCreality]")
{
    const std::string body = GENERATE(as<std::string>{}, "", "<html>", to_base64("{}"), to_base64(R"({"type":"offer","sdp":"v=0"})"));
    CAPTURE(body);
    std::string sdp;

    CHECK_FALSE(decode_creality_answer(body, sdp).ok);
    CHECK(sdp.empty());
}

TEST_CASE("A K2 is read over one websocket that stays open", "[FleetCreality]")
{
    FakeK2              printer;
    CrealityLink        link(local_record(), printer.ports());
    const PrinterStatus first = link.poll();
    printer.set_status(R"({"state":1,"printProgress":5})");
    const PrinterStatus second = link.poll();

    CHECK(first.state == PrinterState::Idle);
    CHECK(first.slots.size() == 3);
    CHECK(second.state == PrinterState::Printing);
    CHECK(second.slots.size() == 3);
    // Slots are asked for once per connection, so a second question would mean a second connection.
    CHECK(printer.received("boxsInfo").size() == 1);
    CHECK(printer.received("ok").size() == 1);
}

TEST_CASE("A K2 that isn't there is offline", "[FleetCreality]")
{
    CrealityPorts closed_ports;
    {
        const FakeK2 printer;
        closed_ports = printer.ports();
    }
    CrealityLink link(local_record(), closed_ports);

    const PrinterStatus status = link.poll();

    CHECK(status.state == PrinterState::Offline);
    CHECK_FALSE(status.message.empty());
}

TEST_CASE("The pause button reaches the K2", "[FleetCreality]")
{
    FakeK2 printer;
    printer.set_status(PRINTING_STATUS);
    printer.state_after_pause = GENERATE(5, 6); // it can say "pausing" for a while
    {
        CrealityLink link(local_record(), printer.ports());
        CHECK(link.control(JobAction::Pause).ok);
        link.poll(); // answered after the command, so the command has been read by now
    }

    CHECK(printer.received(R"("pause":1)").size() == 1);
}

TEST_CASE("A K2 that prints on after a pause command isn't reported as paused", "[FleetCreality]")
{
    FakeK2 printer;
    printer.set_status(PRINTING_STATUS);
    printer.state_after_pause = -1;
    CrealityLink link(local_record(), printer.ports());

    const Result paused = link.control(JobAction::Pause);

    CHECK_FALSE(paused.ok);
    CHECK(paused.error.find("hasn't confirmed") != std::string::npos);
    CHECK(printer.received(R"("pause":1)").size() == 1); // never pressed twice
}

TEST_CASE("Resume and cancel wait until the K2 does it", "[FleetCreality]")
{
    FakeK2 printer;
    printer.set_status(R"({"state":5,"printFileName":"benchy.gcode"})");
    CrealityLink link(local_record(), printer.ports());

    CHECK(link.control(JobAction::Resume).ok);
    CHECK(link.poll().state == PrinterState::Printing);
    CHECK(link.control(JobAction::Cancel).ok);
    CHECK(link.poll().state == PrinterState::Idle);
}

TEST_CASE("A finished K2 with an error that was never cleared gets no job", "[FleetCreality]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeK2                    printer;
    printer.set_status(R"({"state":2,"err":{"errcode":2865,"key":2865,"value":"[1,\"D\"]"}})");
    CrealityLink            link(local_record(), printer.ports());
    const std::atomic<bool> cancelled{false};

    CHECK(link.poll().state == PrinterState::Finished); // or its end would be told as a failure
    SendRequest  request = benchy_request(gcode);
    const Result refused = link.send(request, [](double) {}, cancelled);
    CHECK_FALSE(refused.ok);
    CHECK(refused.error.find("Clear it on the printer") != std::string::npos);
    CHECK(printer.uploads() == 0);
    CHECK(printer.received("multiColorPrint").empty());

    request.start = false; // just storing the file is fine
    CHECK(link.send(request, [](double) {}, cancelled).ok);
    CHECK(printer.uploads() == 1);
}

TEST_CASE("A job counts as sent once the K2 prints it", "[FleetCreality]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeK2                    printer;
    CrealityLink              link(local_record(), printer.ports());
    const std::atomic<bool>   cancelled{false};

    const Result result = link.send(benchy_request(gcode), [](double) {}, cancelled);

    CHECK(result.error == "");
    CHECK(result.ok);
    CHECK(printer.uploads() == 1);
    REQUIRE(printer.received("colorMatch").size() == 1);
    CHECK(json::parse(printer.received("colorMatch")[0])["params"]["colorMatch"]["list"][0]["boxId"] == 1);
}

TEST_CASE("A job the K2 rejects is a failed send", "[FleetCreality]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeK2                    printer(false);
    CrealityLink              link(local_record(), printer.ports());
    const std::atomic<bool>   cancelled{false};

    const Result result = link.send(benchy_request(gcode), [](double) {}, cancelled);

    CHECK_FALSE(result.ok);
    CHECK(result.start_sent);
    CHECK(result.error.find("2564") != std::string::npos);
}

TEST_CASE("The picked slot is sent even when the K2's model is unknown", "[FleetCreality]")
{
    const std::string info = GENERATE(as<std::string>{}, "{}", R"({"model":"F999"})");
    CAPTURE(info);
    const ScopedTemporaryFile gcode(".gcode");
    FakeK2                    printer;
    printer.set_info(info);
    CrealityLink            link(local_record(), printer.ports());
    const std::atomic<bool> cancelled{false};

    const Result result = link.send(benchy_request(gcode), [](double) {}, cancelled);

    CHECK(result.error == "");
    CHECK(printer.received("colorMatch").size() == 1);
    CHECK(printer.received("multiColorPrint").size() == 1);
}

TEST_CASE("What happens at the K2 during the upload can stop the start", "[FleetCreality]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeK2                    printer;

    SECTION("somebody started a print") { printer.on_upload = [&printer] { printer.set_status(R"({"state":1,"printFileName":"other.gcode"})"); }; }
    SECTION("the spool was swapped")
    {
        printer.on_upload = [&printer] {
            printer.set_boxes(R"({"boxsInfo":{"materialBoxs":[{"id":1,"type":0,"state":1,"materials":[
                {"id":0,"type":"PLA","color":"#0ff0000","state":1}]}]}})");
        };
    }
    CrealityLink            link(local_record(), printer.ports());
    const std::atomic<bool> cancelled{false};

    const Result result = link.send(benchy_request(gcode), [](double) {}, cancelled);

    CHECK_FALSE(result.ok);
    CHECK_FALSE(result.start_sent);
    CHECK(result.error.find("wasn't started") != std::string::npos);
    CHECK(printer.uploads() == 1);
    CHECK(printer.received("colorMatch").empty());
    CHECK(printer.received("multiColorPrint").empty());
}

TEST_CASE("Cancel still works between the upload and the start command", "[FleetCreality]")
{
    const ScopedTemporaryFile gcode(".gcode");
    std::atomic<bool>         cancelled{false};
    FakeK2                    printer;
    printer.on_file_list = [&cancelled] { cancelled = true; };
    CrealityLink link(local_record(), printer.ports());

    const Result result = link.send(benchy_request(gcode), [](double) {}, cancelled);

    CHECK_FALSE(result.ok);
    CHECK_FALSE(result.start_sent);
    CHECK(result.error.find("Cancelled") != std::string::npos);
    CHECK(printer.uploads() == 1);
    CHECK(printer.received("colorMatch").empty());
    CHECK(printer.received("multiColorPrint").empty());
}

TEST_CASE("A K2 that never lists its slots gets no job", "[FleetCreality]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeK2                    printer;
    printer.set_boxes("");
    CrealityLink            link(local_record(), printer.ports());
    const std::atomic<bool> cancelled{true}; // saves the waits between its further looks

    CHECK_FALSE(link.poll().slots_known);
    const Result result = link.send(benchy_request(gcode), [](double) {}, cancelled);

    CHECK_FALSE(result.ok);
    CHECK(result.error.find("what filament is loaded") != std::string::npos);
    CHECK(printer.uploads() == 0);
}

TEST_CASE("Another K2 at the saved address gets neither buttons nor jobs", "[FleetCreality]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeK2                    printer;
    printer.set_info(R"({"model":"F021","mac":"FC:EE:28:00:00:02"})");
    PrinterRecord record = local_record();
    record.serial        = "FCEE28000001";
    CrealityLink            link(record, printer.ports(), HostLookup(nullptr));
    const std::atomic<bool> cancelled{false};
    std::string             answer;

    const PrinterStatus status = link.poll();
    CHECK(status.state == PrinterState::Offline);
    CHECK(status.message.find("Another printer") != std::string::npos);
    CHECK_FALSE(link.control(JobAction::Cancel).ok);
    CHECK_FALSE(link.send(benchy_request(gcode), [](double) {}, cancelled).ok);
    CHECK_FALSE(link.camera_answer("v=0\r\n", answer, cancelled).ok);
    CHECK(printer.received(R"("stop")").empty());
    CHECK(printer.uploads() == 0);
}

TEST_CASE("The first MAC seen counts when none was saved", "[FleetCreality]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeK2                    printer;
    printer.set_info(R"({"model":"F021","mac":"FC:EE:28:00:00:01"})");
    CrealityLink            link(local_record(), printer.ports(), HostLookup(nullptr));
    const std::atomic<bool> cancelled{false};

    CHECK(link.poll().state == PrinterState::Idle);
    printer.set_info(R"({"model":"F021","mac":"FC:EE:28:00:00:02"})");
    CHECK_FALSE(link.send(benchy_request(gcode), [](double) {}, cancelled).ok);
    CHECK(printer.uploads() == 0);
}

TEST_CASE("A K2 that got a new IP is found again by its MAC", "[FleetCreality]")
{
    FakeK2 printer;
    printer.set_info(R"({"model":"F021","mac":"FC:EE:28:00:00:01"})");
    PrinterRecord moved = local_record();
    moved.host          = "127.0.0.2"; // nobody listens there
    moved.serial        = "fc:ee:28:00:00:01";
    HostLookup lookup(
        [](const std::atomic<bool>&) {
            DiscoveredPrinter ours;
            ours.serial = "FCEE28000001";
            ours.host   = "127.0.0.1";
            return std::vector<DiscoveredPrinter>{ours};
        },
        {1, std::chrono::minutes(5)});
    CrealityLink link(moved, printer.ports(), std::move(lookup));

    CHECK(link.poll().state == PrinterState::Idle);
}

TEST_CASE("The K2 light is read and switched over the websocket", "[FleetCreality]")
{
    FakeK2       printer;
    CrealityLink link(local_record(), printer.ports());

    CHECK_FALSE(link.poll().light.has_value());
    CHECK_FALSE(link.set_light(true).ok); // it never mentioned one

    printer.set_status(R"({"state":0,"lightSw":0})");
    CHECK(link.poll().light == false);
    CHECK(link.set_light(true).ok);
    CHECK(link.poll().light == true);
}

TEST_CASE("The K2 bed is changed during a print once the printer reports it", "[FleetCreality]")
{
    FakeK2 printer;
    printer.set_status(R"({"state":1,"printProgress":40,"printFileName":"/a/benchy.gcode","targetBedTemp0":60,"maxBedTemp":100,
        "targetNozzleTemp":"220.0","maxNozzleTemp":300,"curFeedratePct":100,"modelFanPct":80})");
    CrealityLink link(local_record(), printer.ports());

    const PrinterStatus status = link.poll();
    REQUIRE(status.settings.size() == 4); // no chamber, flow or other fans: it didn't mention them
    CHECK(status.settings[0].value == 220);
    CHECK(status.settings[0].max == 300);

    CHECK(link.adjust(SettingKind::Bed, 0, 65).ok);
    CHECK_FALSE(link.adjust(SettingKind::Bed, 0, 110).ok);
    CHECK_FALSE(link.adjust(SettingKind::Chamber, 0, 40).ok);

    printer.ignores_settings = true;
    CHECK_FALSE(link.adjust(SettingKind::Bed, 0, 70).ok);
}

TEST_CASE("An idle K2 has no speed to change, and no limit means no heater", "[FleetCreality]")
{
    CrealityTelemetry telemetry;
    telemetry.merge(R"({"state":0,"deviceState":0,"targetNozzleTemp":0,"curFeedratePct":100,"caseFanPct":0})");
    const std::vector<Setting> settings = telemetry.status().settings;
    REQUIRE(settings.size() == 1);
    CHECK(settings[0].kind == SettingKind::ChamberFan);
}

TEST_CASE("K2 settings use the messages of Creality Print", "[FleetCreality]")
{
    const auto params = [](SettingKind kind, double value) {
        return json::parse(creality_setting_commands(kind, value, false).at(0)).at("params").dump();
    };
    CHECK(params(SettingKind::Nozzle, 215) == R"({"nozzleTempControl":215})");
    CHECK(params(SettingKind::Bed, 65) == R"({"bedTempControl":{"num":0,"val":65}})");
    CHECK(params(SettingKind::SideFan, 100) == R"({"gcodeCmd":"M106 P2 S255"})");
    CHECK(params(SettingKind::ChamberFan, 0) == R"({"gcodeCmd":"M106 P1 S0"})");

    // Quiet mode has to end first, it would win over the new speed.
    const std::vector<std::string> loud = creality_setting_commands(SettingKind::Speed, 120, true);
    REQUIRE(loud.size() == 2);
    CHECK(json::parse(loud[0]).at("params").dump() == R"({"speedMode":0})");
    CHECK(json::parse(loud[1]).at("params").dump() == R"({"setFeedratePct":120})");
}

TEST_CASE("Only a print that broke off is reported as failed", "[FleetCreality]")
{
    CrealityTelemetry telemetry;
    telemetry.merge(R"({"state":3,"printFileName":"/mnt/UDISK/printer_data/gcodes/benchy.gcode"})");
    CHECK(telemetry.status().state == PrinterState::Idle);
    CHECK(telemetry.status().last_print_failed);
    CHECK(telemetry.status().job_name == "benchy.gcode");

    telemetry.merge(R"({"state":4})"); // cancelled by hand
    CHECK_FALSE(telemetry.status().last_print_failed);
    CHECK(telemetry.status().job_name.empty());
}

TEST_CASE("Only printers that should know their slots are blocked by silence", "[FleetCreality]")
{
    CHECK(creality_must_know_slots("F021", 1));
    CHECK(creality_must_know_slots("K1", 2));
    CHECK_FALSE(creality_must_know_slots("K1", 1));
    CHECK_FALSE(creality_must_know_slots("", 1));

    CrealityTelemetry telemetry;
    telemetry.merge(R"({"state":0})");
    CHECK(telemetry.silent_about_cfs());
    CHECK_FALSE(telemetry.status().slots_known);
    telemetry.merge(R"({"cfsConnect":0})");
    CHECK_FALSE(telemetry.silent_about_cfs());
    telemetry.merge(CFS_WITH_WHITE_PLA);
    CHECK(telemetry.status().slots_known);
}

TEST_CASE("A busy K2 gets neither the file nor the start command", "[FleetCreality]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeK2                    printer;
    printer.set_status(R"({"state":1,"printFileName":"other.gcode"})");
    CrealityLink            link(local_record(), printer.ports());
    const std::atomic<bool> cancelled{false};

    CHECK_FALSE(link.send(benchy_request(gcode), [](double) {}, cancelled).ok);
    CHECK(printer.uploads() == 0);
    CHECK(printer.received("multiColorPrint").empty());
}

TEST_CASE("The K2 camera gets a base64 offer and gives its answer back", "[FleetCreality]")
{
    FakeK2       printer;
    CrealityLink link(local_record(), printer.ports());
    std::string  answer;

    const std::atomic<bool> never{false};
    const Result result = link.camera_answer("v=0\r\na=candidate:1 1 udp 1 hidden.local 5000 typ host\r\n", answer, never);

    CHECK(result.ok);
    CHECK(answer == "v=0\r\nprinter\r\n");
    const json offer = json::parse(from_base64(printer.camera_offer()), nullptr, false);
    REQUIRE(offer.is_object());
    CHECK(offer["type"] == "offer");
    CHECK(offer["sdp"] == "v=0\r\na=candidate:1 1 udp 1 127.0.0.1 5000 typ host generation 0\r\n");
}

namespace {

// Slot 1A was set by hand, 1B carries Creality's tag, 1C is empty.
const char* const CFS_TO_CHANGE = R"({"boxsInfo":{"materialBoxs":[{"id":1,"type":0,"state":1,"materials":[
    {"id":0,"type":"PLA","name":"Generic PLA","rfid":"00001","color":"#0ffffff","percent":100,"state":1},
    {"id":1,"type":"PLA","name":"Hyper PLA","rfid":"01001","color":"#0000000","percent":20,"state":2},
    {"id":2,"type":"","name":"","rfid":"","color":"","state":0}]}]}})";

} // namespace

TEST_CASE("A K2 slot is set once the printer lists the new filament", "[FleetCreality][SpoolEdit]")
{
    FakeK2 printer;
    printer.set_boxes(CFS_TO_CHANGE);
    CrealityLink link(local_record(), printer.ports());

    const SpoolEdit blue{1, 0, "Generic PLA-Silk", "#1E57C8"};
    const Result    result = link.set_spool(blue);
    CHECK(result.error == "");
    CHECK(result.ok);
    const std::vector<FilamentSlot> slots = link.poll().slots;
    REQUIRE(slots.size() == 3);
    CHECK(slots[0].color == "#1E57C8");
    CHECK(slots[0].name == "Generic PLA-Silk");
    CHECK(slots[1].color == "#000000"); // the others stay

    printer.ignores_settings = true;
    CHECK_FALSE(link.set_spool({1, 0, "Generic PETG", "#1E57C8"}).ok);
}

TEST_CASE("A K2 slot with a tag, an empty one and a running print are left alone", "[FleetCreality][SpoolEdit]")
{
    FakeK2 printer;
    printer.set_boxes(CFS_TO_CHANGE);
    CrealityLink link(local_record(), printer.ports());
    CHECK_FALSE(link.set_spool({1, 1, "Generic PLA", "#FFFFFF"}).ok);
    CHECK_FALSE(link.set_spool({1, 2, "Generic PLA", "#FFFFFF"}).ok);
    CHECK_FALSE(link.set_spool({3, 0, "Generic PLA", "#FFFFFF"}).ok);
    printer.set_status(R"({"state":1,"printProgress":40,"printFileName":"/a/benchy.gcode"})");
    CHECK_FALSE(link.set_spool({1, 0, "Generic PLA", "#FF0000"}).ok);
    CHECK(printer.received("modifyMaterial").empty());

    printer.set_status(R"({"state":5,"printProgress":40,"printFileName":"/a/benchy.gcode"})"); // paused for a new spool
    CHECK(link.set_spool({1, 0, "Generic PLA", "#FF0000"}).ok);
}

TEST_CASE("The K2 gets a slot the way Creality Print sends it", "[FleetCreality][SpoolEdit]")
{
    const SpoolEdit edit{1, 2, "Generic PLA", "#1E57C8"};
    const json      sent = json::parse(creality_spool_command(edit, *find_spool_type(LinkKind::Creality, edit.type)));
    CHECK(sent["method"] == "set");
    const json& spool = sent["params"]["modifyMaterial"];
    CHECK(spool["boxId"] == 1);
    CHECK(spool["boxType"] == 0);
    CHECK(spool["id"] == 2);
    CHECK(spool["rfid"] == "00001");
    CHECK(spool["vendor"] == "Generic");
    CHECK(spool["type"] == "PLA");
    CHECK(spool["color"] == "#01e57c8");
    CHECK(spool["minTemp"].is_number_float());
    CHECK(spool["maxTemp"] == 240.0);
}
