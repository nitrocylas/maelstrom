#include <catch2/catch_all.hpp>

#include "slic3r/Fleet/FleetTypes.hpp"
#include "slic3r/GUI/Phone/PhoneAccess.hpp"
#include "slic3r/GUI/Phone/PhoneAlerts.hpp"
#include "slic3r/GUI/Phone/PhoneFiles.hpp"
#include "slic3r/GUI/Phone/PhoneHost.hpp"
#include "slic3r/GUI/Phone/PhoneServer.hpp"
#include "slic3r/GUI/Phone/PhoneSharing.hpp"

#include <boost/asio.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <sstream>
#include <thread>

using namespace Slic3r::GUI::Phone;
namespace fs    = boost::filesystem;
namespace Fleet = Slic3r::Fleet;
using nlohmann::json;

namespace {

constexpr int TEST_PORT = 13699;

struct TestFolder
{
    fs::path path = fs::canonical(fs::temp_directory_path()) / fs::unique_path("maelstrom-phone-%%%%%%");
    TestFolder() { fs::create_directories(path); }
    ~TestFolder()
    {
        boost::system::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path file(const std::string& name) const
    {
        const fs::path at = path / name;
        fs::create_directories(at.parent_path());
        boost::nowide::ofstream(at.string()) << "x";
        return at;
    }
};

std::string wrong_code(const std::string& code) { return code == "000000" ? "000001" : "000000"; }

std::string ask(const std::string& request)
{
    boost::asio::ip::tcp::iostream wire("127.0.0.1", std::to_string(TEST_PORT));
    wire << request << std::flush;
    std::ostringstream answer;
    answer << wire.rdbuf();
    return answer.str();
}

std::vector<std::string> names(const json& files)
{
    std::vector<std::string> found;
    for (const json& file : files)
        found.push_back(file.at("name").get<std::string>());
    std::sort(found.begin(), found.end());
    return found;
}

} // namespace

TEST_CASE("A phone gets in with the code and only with its own key", "[Phone]")
{
    TestFolder        folder;
    const std::string file = (folder.path / "phones.json").string();
    PhoneAccess       access(file);
    std::string       error;
    REQUIRE(access.load(error));
    CHECK(access.pair("", "Phone", error).empty()); // no code was shown, so nothing is right

    const std::string code = access.new_code();
    REQUIRE(code.size() == 6);
    CHECK(access.pair(wrong_code(code), "Phone", error).empty());
    const std::string key = access.pair(code, "Phone", error);
    REQUIRE(key.size() == 64);
    CHECK(access.allows(key));
    CHECK_FALSE(access.allows(""));
    CHECK_FALSE(access.allows(std::string(64, '0')));
    CHECK(access.pair(code, "Second", error).empty()); // one code, one phone

    // The key isn't in the file, and Maelstrom still knows the phone after a restart.
    boost::nowide::ifstream in(file);
    std::stringstream       saved;
    saved << in.rdbuf();
    in.close();
    CHECK(saved.str().find(key) == std::string::npos);
    PhoneAccess again(file);
    REQUIRE(again.load(error));
    CHECK(again.allows(key));
    REQUIRE(again.phones().size() == 1);
    REQUIRE(again.forget(again.phones().front().id, error));
    CHECK_FALSE(again.allows(key));
}

TEST_CASE("A pairing code runs out", "[Phone]")
{
    TestFolder  folder;
    PhoneAccess access((folder.path / "phones.json").string());
    std::string error;
    const auto  now = PhoneAccess::Clock::now();

    std::string code = access.new_code(now);
    CHECK(access.pair(code, "Late", error, now + PhoneAccess::CODE_LASTS + std::chrono::seconds(1)).empty());

    code = access.new_code(now);
    for (int i = 0; i < PhoneAccess::MAX_TRIES; ++i)
        CHECK(access.pair(wrong_code(code), "Guessing", error, now).empty());
    CHECK(access.pair(code, "Guessing", error, now).empty());

    code = access.new_code(now);
    access.drop_code();
    CHECK(access.pair(code, "Closed", error, now).empty());
}

TEST_CASE("A broken list of phones lets nobody in", "[Phone]")
{
    TestFolder folder;
    folder.file("phones.json");
    PhoneAccess access((folder.path / "phones.json").string());
    std::string error;
    CHECK_FALSE(access.load(error));
    CHECK_FALSE(error.empty());
    CHECK(access.phones().empty());
}

TEST_CASE("The phone only sees project files in his folders", "[Phone]")
{
    TestFolder     folder;
    const fs::path desk = folder.path / "Desktop";
    folder.file("Desktop/Halo.3mf");
    folder.file("Desktop/sell/Gears Left Frame.3mf");
    folder.file("Desktop/sell/Gears.gcode.3mf");
    folder.file("Desktop/passwords.txt");
    folder.file("Desktop/.hidden/Gears.3mf");
    const fs::path outside = folder.file("Private/Gears secret.3mf");
    PhoneFiles     files({desk});

    const json roots = files.list("");
    CHECK(names(roots["folders"]) == std::vector<std::string>{"Desktop"});
    const json top = files.list(desk.string());
    CHECK(names(top["files"]) == std::vector<std::string>{"Halo.3mf"});
    CHECK(names(top["folders"]) == std::vector<std::string>{"sell"});
    CHECK(top["up"] == "");
    CHECK(names(files.list((desk / "sell").string())["files"]) == std::vector<std::string>{"Gears Left Frame.3mf"});

    CHECK_THROWS_AS(files.list((folder.path / "Private").string()), std::invalid_argument);
    CHECK_THROWS_AS(files.list((desk / ".." / "Private").string()), std::invalid_argument);
    CHECK_THROWS_AS(files.list(folder.path.string()), std::invalid_argument);

    CHECK(names(files.find("gears")["files"]) == std::vector<std::string>{"Gears Left Frame.3mf"});
    CHECK(names(files.find("SELL left")["files"]) == std::vector<std::string>{"Gears Left Frame.3mf"}); // the folder counts too
    CHECK(files.find("  ")["files"].empty());

    CHECK(files.checked_file((desk / "Halo.3mf").string(), {}) == desk / "Halo.3mf");
    CHECK_THROWS_AS(files.checked_file((desk / "passwords.txt").string(), {}), std::invalid_argument);
    CHECK_THROWS_AS(files.checked_file((desk / "gone.3mf").string(), {}), std::invalid_argument);
    CHECK_THROWS_AS(files.checked_file(outside.string(), {}), std::invalid_argument);
    CHECK_THROWS_AS(files.checked_file((desk / ".." / "Private" / "Gears secret.3mf").string(), {}), std::invalid_argument);
    CHECK(files.checked_file(outside.string(), {outside.string()}) == outside); // he opened that one himself
}

TEST_CASE("A folder whose name only starts the same isn't his folder", "[Phone]")
{
    TestFolder folder;
    folder.file("Desktop/a.3mf");
    const fs::path other = folder.file("Desktop2/b.3mf");
    CHECK_THROWS_AS(PhoneFiles({folder.path / "Desktop"}).checked_file(other.string(), {}), std::invalid_argument);
}

TEST_CASE("Alerts reach a phone once and keep their order", "[Phone]")
{
    PhoneAlerts        alerts;
    const std::int64_t first  = alerts.add({0, "k2", "Finished", "", false}, 1000);
    const std::int64_t second = alerts.add({0, "k2", "Paused", "", true}, 1000); // the same millisecond
    const std::int64_t third  = alerts.add({0, "h2c", "Failed", "", true}, 500);  // the clock was set back
    CHECK(first < second);
    CHECK(second < third);
    REQUIRE(alerts.after(first).size() == 2);
    CHECK(alerts.after(first).front().title == "Paused");
    CHECK(alerts.after(third).empty());
    CHECK(alerts.after(0).empty()); // just paired, old news is no news

    for (std::size_t i = 0; i < PhoneAlerts::KEPT * 2; ++i)
        alerts.add({}, 2000);
    CHECK(alerts.after(1).size() == PhoneAlerts::KEPT);
}

TEST_CASE("A tap on an old page does nothing", "[Phone]")
{
    Fleet::PrinterStatus now;
    now.state    = Fleet::PrinterState::Printing;
    now.job_name = "Halo";
    now.progress = 0.5;
    CHECK(late_tap_problem("Halo", 0.49, "printing", now, Fleet::JobAction::Pause).empty());
    CHECK_FALSE(late_tap_problem("Gears", 0.49, "printing", now, Fleet::JobAction::Cancel).empty()); // the next print
    CHECK_FALSE(late_tap_problem("Halo", 0.95, "printing", now, Fleet::JobAction::Cancel).empty());  // the same file again
    CHECK_FALSE(late_tap_problem("Halo", 0.49, "paused", now, Fleet::JobAction::Resume).empty());
    CHECK(late_tap_problem("Halo", 0.49, "paused", now, Fleet::JobAction::Cancel).empty());
    now.state = Fleet::PrinterState::Idle;
    CHECK_FALSE(late_tap_problem("Halo", 0.49, "printing", now, Fleet::JobAction::Cancel).empty());
}

TEST_CASE("An address is taken apart", "[Phone]")
{
    std::string                        path;
    std::map<std::string, std::string> query;
    REQUIRE(read_target("/api/files?folder=C%3A%5CMy+Files%20%26%20more&x", path, query));
    CHECK(path == "/api/files");
    CHECK(query["folder"] == "C:\\My Files & more");
    CHECK(query.count("x") == 1);
    CHECK_FALSE(read_target("api", path, query));
    CHECK_FALSE(read_target("/a%2", path, query));
    CHECK_FALSE(read_target("/a%zz", path, query));
    CHECK_FALSE(read_target("/a%00b", path, query));
}

TEST_CASE("The phone server answers once, now or later", "[Phone]")
{
    PhoneServer* running = nullptr;
    PhoneServer  server([&running](PhoneRequest request, PhoneReply reply) {
        if (request.path == "/later") {
            running->after(std::chrono::milliseconds(50), [reply] { reply({200, "text/plain", "at last"}); });
            return;
        }
        if (request.path == "/throws")
            throw std::runtime_error("secret detail");
        reply({200, "text/plain", request.method + request.path + "|" + request.key + "|" + request.body});
        reply({200, "text/plain", "second"});
    });
    running = &server;
    std::string error;
    REQUIRE(server.start(TEST_PORT, error));

    const std::string answer = ask("POST /x HTTP/1.1\r\nHost: a\r\nAuthorization: Bearer abc\r\nContent-Length: 2\r\n\r\nhi");
    CHECK(answer.find("POST/x|abc|hi") != std::string::npos);
    CHECK(answer.find("second") == std::string::npos);
    CHECK(ask("GET /later HTTP/1.1\r\nHost: a\r\n\r\n").find("at last") != std::string::npos);
    const std::string failed = ask("GET /throws HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK(failed.find("500") != std::string::npos);
    CHECK(failed.find("secret") == std::string::npos);

    PhoneServer second([](PhoneRequest, PhoneReply) {});
    CHECK_FALSE(second.start(TEST_PORT, error)); // and doesn't quietly share the port
}

TEST_CASE("Stopping the phone server leaves nobody hanging", "[Phone]")
{
    PhoneReply kept;
    {
        PhoneServer server([&kept](PhoneRequest, PhoneReply reply) { kept = std::move(reply); });
        std::string error;
        REQUIRE(server.start(TEST_PORT, error));
        std::thread asking([] { ask("GET / HTTP/1.1\r\nHost: a\r\n\r\n"); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        server.stop();
        asking.detach(); // still waits for its answer, until the server lets go of the connection
    }
    REQUIRE(kept);
    kept({200, "text/plain", "too late"}); // goes nowhere, and doesn't crash
    kept = nullptr;
}

TEST_CASE("Tailscale's own name for this PC", "[Phone]")
{
    std::string error;
    CHECK(tailscale_name(R"({"BackendState":"Running","Self":{"DNSName":"pc.tail1.ts.net."}})", error) == "pc.tail1.ts.net");
    CHECK(error.empty());
    CHECK(tailscale_name(R"({"BackendState":"Stopped","Self":{"DNSName":"pc.tail1.ts.net."}})", error).empty());
    CHECK_FALSE(error.empty());
    CHECK(tailscale_name("not json", error).empty());
}
