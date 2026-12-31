#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>
#include <nlohmann/json.hpp>

#include "slic3r/Fleet/MoonrakerLink.hpp"
#include "test_utils.hpp"

using namespace Slic3r;
using namespace Slic3r::Fleet;
using Catch::Matchers::WithinAbs;
using namespace std::chrono_literals;

namespace {

namespace beast = boost::beast;
namespace http  = beast::http;
namespace net   = boost::asio;
using tcp       = net::ip::tcp;

std::string status_body(const std::string& state, const std::string& filename = "")
{
    return R"({"result":{"status":{"webhooks":{"state":"ready"},"print_stats":{"state":")" + state + R"(","filename":")" + filename +
           R"("}}}})";
}

// Answers one request per connection, like a Klipper printer that starts whatever it is told to.
class FakeMoonraker
{
public:
    explicit FakeMoonraker(std::string state = "standby") : m_state(std::move(state))
    {
        m_thread = std::thread([this] { serve(); });
    }

    ~FakeMoonraker()
    {
        m_stopping = true;
        net::io_context   ioc;
        tcp::socket       wake{ioc};
        beast::error_code ec;
        wake.connect(m_acceptor.local_endpoint(), ec);
        m_thread.join();
    }

    PrinterRecord record() const
    {
        PrinterRecord record;
        record.kind        = LinkKind::Moonraker;
        record.host        = "127.0.0.1:" + std::to_string(m_acceptor.local_endpoint().port());
        record.access_code = "sesame";
        return record;
    }

    // "POST /printer/print/pause" and so on, without the status queries.
    std::vector<std::string> commands()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_commands;
    }

    std::string upload_body()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_upload_body;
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
            beast::flat_buffer               buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request, ec);
            if (ec)
                continue;
            http::response<http::string_body> response{http::status::ok, request.version()};
            if (request["X-Api-Key"] != "sesame")
                response.result(http::status::unauthorized);
            else
                response.body() = answer(std::string(request.method_string()) + " " + std::string(request.target()), request.body());
            response.keep_alive(false);
            response.prepare_payload();
            http::write(socket, response, ec);
        }
    }

    std::string answer(const std::string& call, const std::string& body)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (call.rfind("GET /printer/objects/query", 0) == 0)
            return status_body(m_state, m_filename);
        if (call == "GET /server/webcams/list")
            return R"({"result":{"webcams":[{"service":"mjpegstreamer","stream_url":"/webcam/?action=stream","enabled":true}]}})";
        m_commands.push_back(call);
        if (call == "POST /server/files/upload") {
            m_upload_body = body;
            return R"({"item":{"path":"stored.gcode","root":"gcodes"},"print_started":false})";
        }
        if (call == "POST /printer/print/start") {
            m_filename = nlohmann::json::parse(body, nullptr, false).value("filename", "");
            m_state    = "printing";
        }
        return R"({"result":"ok"})";
    }

    net::io_context          m_ioc;
    tcp::acceptor            m_acceptor{m_ioc, {net::ip::make_address("127.0.0.1"), 0}};
    std::atomic<bool>        m_stopping{false};
    std::mutex               m_mutex;
    std::string              m_state;
    std::string              m_filename;
    std::vector<std::string> m_commands;
    std::string              m_upload_body;
    std::thread              m_thread;
};

PrinterStatus status_of(PrinterState state, const std::string& job_name = "")
{
    PrinterStatus status;
    status.state    = state;
    status.job_name = job_name;
    return status;
}

SendRequest cube_request(const ScopedTemporaryFile& gcode)
{
    std::ofstream(gcode.string()) << "G28 ; cube\n";
    SendRequest request;
    request.file_path   = gcode.string();
    request.remote_name = "cube.gcode";
    request.start       = true;
    return request;
}

} // namespace

TEST_CASE("A Moonraker status reads progress, temperatures and time left", "[FleetMoonraker]")
{
    const PrinterStatus status = parse_moonraker_status(R"({"result":{"status":{
        "webhooks":{"state":"ready"},
        "print_stats":{"state":"printing","filename":"toys/cube.gcode","print_duration":300,"info":{"current_layer":7,"total_layer":null}},
        "virtual_sdcard":{"progress":0.25},
        "extruder":{"temperature":209.8,"target":210},
        "extruder1":{},
        "heater_bed":{"temperature":60,"target":60}}}})");

    CHECK(status.state == PrinterState::Printing);
    CHECK(status.job_name == "cube.gcode");
    CHECK_THAT(status.progress, WithinAbs(0.25, 1e-9));
    CHECK(status.seconds_left == 900); // 300 s for the first quarter
    CHECK(status.layer == 7);
    CHECK(status.total_layers == 0);
    REQUIRE(status.nozzles.size() == 1);
    CHECK_THAT(status.nozzles[0].current, WithinAbs(209.8, 1e-9));
    CHECK_THAT(status.bed.target, WithinAbs(60.0, 1e-9));
}

TEST_CASE("Only Klipper states that are known to be free count as free", "[FleetMoonraker]")
{
    const auto [state, expected] = GENERATE(table<std::string, PrinterState>({
        {"standby", PrinterState::Idle},
        {"cancelled", PrinterState::Idle},
        {"complete", PrinterState::Finished},
        {"paused", PrinterState::Paused},
        {"error", PrinterState::Idle}, // the last job broke off, Klipper itself is ready
        {"", PrinterState::Busy},
        {"teleporting", PrinterState::Busy},
    }));
    CAPTURE(state);

    CHECK(parse_moonraker_status(status_body(state)).state == expected);
}

TEST_CASE("A print that broke off leaves Klipper free but is still named", "[FleetMoonraker]")
{
    const PrinterStatus status = parse_moonraker_status(status_body("error", "cube.gcode"));

    CHECK(status.state == PrinterState::Idle);
    CHECK(status.last_print_failed);
    CHECK(status.job_name == "cube.gcode");
    CHECK_FALSE(status.message.empty());
    CHECK_FALSE(parse_moonraker_status(status_body("standby", "cube.gcode")).last_print_failed);
}

TEST_CASE("A Klipper that doesn't say it is ready is not free", "[FleetMoonraker]")
{
    CHECK(parse_moonraker_status(R"({"result":{"status":{"print_stats":{"state":"standby"}}}})").state == PrinterState::Busy);
    CHECK(parse_moonraker_status(R"({"result":{"status":{"print_stats":{"state":"error"}}}})").state == PrinterState::Error);
}

TEST_CASE("An unreadable Moonraker answer is never an idle printer", "[FleetMoonraker]")
{
    const std::string body = GENERATE(as<std::string>{}, "", "<html>", "[]", R"({"result":null})");
    CAPTURE(body);

    CHECK(parse_moonraker_status(body).state == PrinterState::Busy);
}

TEST_CASE("A Klipper shutdown shows Klipper's own explanation", "[FleetMoonraker]")
{
    const PrinterStatus status = parse_moonraker_status(
        R"({"result":{"status":{"webhooks":{"state":"shutdown","state_message":"MCU lost"},"print_stats":{"state":"standby"}}}})");

    CHECK(status.state == PrinterState::Error);
    CHECK(status.message == "MCU lost");
}

TEST_CASE("HTTP failures tell a missing key, a stopped Klipper and a missing printer apart", "[FleetMoonraker]")
{
    CHECK(moonraker_status_from({0, ""}).state == PrinterState::Offline);
    CHECK(moonraker_status_from({401, ""}).state == PrinterState::NeedsAuth);
    const PrinterStatus stopped = moonraker_status_from({503, R"({"error":{"code":503,"message":"Klippy Host not connected"}})"});
    CHECK(stopped.state == PrinterState::Error);
    CHECK(stopped.message.find("Klippy Host not connected") != std::string::npos);
}

TEST_CASE("A typed printer address becomes a Moonraker address", "[FleetMoonraker]")
{
    CHECK(moonraker_base_url("10.0.0.5", 7125) == "http://10.0.0.5:7125");
    CHECK(moonraker_base_url(" http://10.0.0.5:80/ ", 7125) == "http://10.0.0.5:80");
    CHECK(moonraker_base_url("https://voron.home", 7125) == "https://voron.home");
    CHECK(moonraker_web_root("10.0.0.5:7125") == "http://10.0.0.5");
    CHECK(plain_host("http://10.0.0.5:80/x") == "10.0.0.5");
}

TEST_CASE("The first enabled MJPEG webcam is used", "[FleetMoonraker]")
{
    const std::string body = R"({"result":{"webcams":[
        {"service":"webrtc-camerastreamer","stream_url":"/webrtc","enabled":true},
        {"service":"mjpegstreamer","stream_url":"/off","enabled":false},
        {"service":"uv4l-mjpeg","stream_url":"javascript://x"},
        {"service":"mjpegstreamer-adaptive","stream_url":"/webcam/?action=stream","enabled":true}]}})";

    CHECK(find_mjpeg_webcam(body, "http://10.0.0.5") == "http://10.0.0.5/webcam/?action=stream");
    CHECK(find_mjpeg_webcam("{}", "http://10.0.0.5").empty());
}

TEST_CASE("The stored name comes from the upload answer when it has one", "[FleetMoonraker]")
{
    CHECK(uploaded_gcode_path(R"({"item":{"path":"a/b.gcode"}})", "x.gcode") == "a/b.gcode");
    CHECK(uploaded_gcode_path("{}", "x.gcode") == "x.gcode");
}

TEST_CASE("Job names match whatever the firmware did to them", "[FleetMoonraker]")
{
    CHECK(same_job_name("/mnt/UDISK/printer_data/gcodes/My_part_2.gcode", "My part #2.gcode"));
    CHECK_FALSE(same_job_name("a.gcode", "b.gcode"));
    CHECK_FALSE(same_job_name("", ""));
}

TEST_CASE("A job counts as started only when the printer is on that job", "[FleetMoonraker]")
{
    const PrinterStatus idle     = status_of(PrinterState::Idle);
    const PrinterStatus finished = status_of(PrinterState::Finished, "a.gcode");

    CHECK(check_started(idle, status_of(PrinterState::Printing, "a.gcode"), "a.gcode") == StartCheck::Taken);
    CHECK(check_started(idle, status_of(PrinterState::Printing, "b.gcode"), "a.gcode") == StartCheck::Waiting);
    CHECK(check_started(idle, idle, "a.gcode") == StartCheck::Waiting);
    CHECK(check_started(idle, finished, "a.gcode") == StartCheck::Taken);
    CHECK(check_started(finished, finished, "a.gcode") == StartCheck::Waiting); // the same job from last time
    CHECK(check_started(idle, status_of(PrinterState::Error), "a.gcode") == StartCheck::Refused);
}

TEST_CASE("A job that breaks off at once is a refused start, an older failure isn't", "[FleetMoonraker]")
{
    const PrinterStatus idle   = status_of(PrinterState::Idle);
    PrinterStatus       failed = status_of(PrinterState::Idle, "a.gcode");
    failed.last_print_failed   = true;

    CHECK(check_started(idle, failed, "a.gcode") == StartCheck::Refused);
    CHECK(check_started(failed, failed, "a.gcode") == StartCheck::Waiting);
    CHECK(check_started(idle, failed, "b.gcode") == StartCheck::Waiting);
}

TEST_CASE("Waiting for a start gives up after its limit and says that the start went out", "[FleetMoonraker]")
{
    const std::atomic<bool> never{false};
    const std::atomic<bool> cancelled{true};
    const PrinterStatus     idle   = status_of(PrinterState::Idle);
    const auto              waited = wait_until_started([&idle] { return idle; }, idle, "a.gcode", 50ms, never, never);
    const auto              left   = wait_until_started([&idle] { return idle; }, idle, "a.gcode", 50ms, cancelled, never);

    CHECK_FALSE(waited.ok);
    CHECK(waited.start_sent);
    CHECK_FALSE(left.ok);
    CHECK(left.start_sent);
}

TEST_CASE("An upload only counts as stuck when no bytes move", "[FleetMoonraker]")
{
    UploadWatch watch(50ms);

    CHECK_FALSE(watch.stalled(10));
    std::this_thread::sleep_for(80ms);
    CHECK_FALSE(watch.stalled(20));
    std::this_thread::sleep_for(80ms);
    CHECK(watch.stalled(20));
}

TEST_CASE("A Klipper printer is polled together with its webcam", "[FleetMoonraker]")
{
    FakeMoonraker printer;
    MoonrakerLink link(printer.record());

    CHECK(link.poll().state == PrinterState::Idle);
    CHECK(link.camera().kind == CameraKind::Mjpeg);
    CHECK(link.camera().url == "http://" + printer.record().host + "/webcam/?action=stream");
}

TEST_CASE("A wrong Moonraker key asks for a new one", "[FleetMoonraker]")
{
    FakeMoonraker printer;
    PrinterRecord record = printer.record();
    record.access_code   = "wrong";
    MoonrakerLink link(record);

    CHECK(link.poll().state == PrinterState::NeedsAuth);
}

TEST_CASE("Fleet buttons call Moonraker's print endpoints", "[FleetMoonraker]")
{
    FakeMoonraker printer("printing");
    MoonrakerLink link(printer.record());

    CHECK(link.control(JobAction::Pause).ok);
    CHECK(link.control(JobAction::Resume).ok);
    CHECK(link.control(JobAction::Cancel).ok);
    CHECK(printer.commands() ==
          std::vector<std::string>{"POST /printer/print/pause", "POST /printer/print/resume", "POST /printer/print/cancel"});
}

TEST_CASE("Sending to Moonraker uploads, starts the stored file and sees it print", "[FleetMoonraker]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeMoonraker             printer;
    MoonrakerLink             link(printer.record());
    const std::atomic<bool>   cancelled{false};

    const Result result = link.send(cube_request(gcode), [](double) {}, cancelled);

    CHECK(result.error == "");
    CHECK(result.ok);
    CHECK(printer.commands() == std::vector<std::string>{"POST /server/files/upload", "POST /printer/print/start"});
    CHECK(printer.upload_body().find("filename=\"cube.gcode\"") != std::string::npos);
    CHECK(printer.upload_body().find("G28 ; cube") != std::string::npos);
    CHECK(link.poll().job_name == "stored.gcode");
}

TEST_CASE("A busy Klipper printer gets nothing", "[FleetMoonraker]")
{
    const ScopedTemporaryFile gcode(".gcode");
    FakeMoonraker             printer("printing");
    MoonrakerLink             link(printer.record());
    const std::atomic<bool>   cancelled{false};

    CHECK_FALSE(link.send(cube_request(gcode), [](double) {}, cancelled).ok);
    CHECK(printer.commands().empty());
}
