// The AI connection: what MCP answers, who gets in, and the argument checks of the tools. The tools'
// work in the app is tried by hand against a running Maelstrom; the server is tried here over real HTTP.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include "slic3r/GUI/Mcp/McpHost.hpp"
#include "slic3r/GUI/Mcp/McpProtocol.hpp"
#include "slic3r/GUI/Mcp/McpServer.hpp"
#include "slic3r/GUI/Mcp/McpTools.hpp"

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <set>
#include <stdexcept>

using namespace Slic3r::GUI::Mcp;
using namespace Slic3r::Fleet;

namespace {

const std::string TOKEN(64, 'a');
constexpr int     PORT = 13619;

const std::vector<ToolSpec> TOOLS = {
    {"echo", "Says back what it got", json{{"type", "object"}}, true},
    {"fail", "Always fails", json{{"type", "object"}}, false},
};

ToolResult run_test_tool(const std::string& name, const json& arguments)
{
    if (name == "echo")
        return {arguments};
    if (arguments.value("bad_argument", false))
        throw std::invalid_argument("no good");
    throw std::runtime_error("broke");
}

json call(const json& message) { return *handle_message(message, TOOLS, run_test_tool); }

json request(int id, const std::string& method, json params = json::object())
{
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

RequestHeaders good_headers()
{
    return {"127.0.0.1:" + std::to_string(PORT), "", "Bearer " + TOKEN};
}

} // namespace

TEST_CASE("MCP handshake picks a version both sides know", "[Mcp]")
{
    const json answer = call(request(1, "initialize", {{"protocolVersion", "2025-03-26"}}));
    CHECK(answer["id"] == 1);
    CHECK(answer["result"]["protocolVersion"] == "2025-03-26");
    CHECK(answer["result"]["serverInfo"]["name"] == "maelstrom");
    CHECK(answer["result"]["capabilities"].contains("tools"));

    CHECK(call(request(2, "initialize", {{"protocolVersion", "1999-01-01"}}))["result"]["protocolVersion"] == PROTOCOL_VERSIONS.front());
    CHECK(choose_protocol_version("") == PROTOCOL_VERSIONS.front());
}

TEST_CASE("MCP notifications get no answer, unknown methods an error", "[Mcp]")
{
    CHECK_FALSE(handle_message(json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, TOOLS, run_test_tool));
    CHECK(call(request(3, "resources/list"))["error"]["code"] == METHOD_NOT_FOUND);
    CHECK(call(request(4, "ping"))["result"] == json::object());
    CHECK(call(json{{"id", 5}, {"method", "ping"}})["error"]["code"] == INVALID_REQUEST); // no "jsonrpc"
    CHECK(call(json::array({request(6, "ping")}))["error"]["code"] == INVALID_REQUEST);    // batches are gone
    CHECK((*handle_text("{not json", TOOLS, run_test_tool))["error"]["code"] == PARSE_ERROR);
}

TEST_CASE("MCP lists the tools with their schemas", "[Mcp]")
{
    const json tools = call(request(7, "tools/list"))["result"]["tools"];
    REQUIRE(tools.size() == 2);
    CHECK(tools[0]["name"] == "echo");
    CHECK(tools[0]["inputSchema"]["type"] == "object");
    CHECK(tools[0]["annotations"]["readOnlyHint"] == true);
    CHECK(tools[1]["annotations"]["readOnlyHint"] == false);
}

TEST_CASE("MCP tool calls: results, failures the AI reads, and broken calls", "[Mcp]")
{
    const json echoed = call(request(8, "tools/call", {{"name", "echo"}, {"arguments", {{"x", 1}}}}))["result"];
    CHECK(echoed["isError"] == false);
    CHECK(json::parse(echoed["content"][0]["text"].get<std::string>()) == json{{"x", 1}});

    // A tool that runs and fails is a result the AI can act on, not a protocol error.
    const json bad = call(request(9, "tools/call", {{"name", "fail"}, {"arguments", {{"bad_argument", true}}}}))["result"];
    CHECK(bad["isError"] == true);
    CHECK(bad["content"][0]["text"] == "no good");
    const json broke = call(request(10, "tools/call", {{"name", "fail"}}))["result"];
    CHECK(broke["isError"] == true);
    CHECK(broke["content"][0]["text"].get<std::string>().find("broke") != std::string::npos);

    CHECK(call(request(11, "tools/call", {{"name", "nope"}}))["error"]["code"] == INVALID_PARAMS);
    CHECK(call(request(12, "tools/call", {{"arguments", json::object()}}))["error"]["code"] == INVALID_PARAMS);
    CHECK(call(request(13, "tools/call", {{"name", "echo"}, {"arguments", json::array()}}))["error"]["code"] == INVALID_PARAMS);
}

TEST_CASE("Only programs on this PC with the key get in", "[Mcp]")
{
    CHECK(refuse_reason(good_headers(), TOKEN, PORT).empty());

    RequestHeaders headers = good_headers();
    headers.host = "localhost:" + std::to_string(PORT);
    CHECK(refuse_reason(headers, TOKEN, PORT).empty());
    headers.host = "[::1]:" + std::to_string(PORT);
    CHECK(refuse_reason(headers, TOKEN, PORT).empty());

    // A web page that pointed its own name at 127.0.0.1
    headers = good_headers();
    headers.host = "evil.example:" + std::to_string(PORT);
    CHECK_FALSE(refuse_reason(headers, TOKEN, PORT).empty());
    headers.host = "127.0.0.1:1234";
    CHECK_FALSE(refuse_reason(headers, TOKEN, PORT).empty());
    headers.host = "127.0.0.1";
    CHECK_FALSE(refuse_reason(headers, TOKEN, PORT).empty());

    headers = good_headers();
    headers.origin = "https://evil.example";
    CHECK_FALSE(refuse_reason(headers, TOKEN, PORT).empty());
    headers.origin = "http://localhost:5173";
    CHECK(refuse_reason(headers, TOKEN, PORT).empty());

    headers = good_headers();
    headers.authorization = "Bearer " + std::string(64, 'b');
    CHECK(refuse_reason(headers, TOKEN, PORT) == "Wrong or missing key");
    headers.authorization = "";
    CHECK(refuse_reason(headers, TOKEN, PORT) == "Wrong or missing key");
    headers.authorization = TOKEN; // without "Bearer "
    CHECK(refuse_reason(headers, TOKEN, PORT) == "Wrong or missing key");
    CHECK_FALSE(refuse_reason(good_headers(), "", PORT).empty()); // no key set lets nobody in
}

TEST_CASE("Keys are long, random and compared whole", "[Mcp]")
{
    const std::string a = make_token(), b = make_token();
    CHECK(a.size() == 64);
    CHECK(a.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(a != b);
    CHECK(same_secret(a, a));
    CHECK_FALSE(same_secret(a, b));
    CHECK_FALSE(same_secret(a, a.substr(1)));
    CHECK_FALSE(same_secret("", ""));
}

TEST_CASE("The key from mcp.json is kept, a broken one is not", "[Mcp]")
{
    const boost::filesystem::path file = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("mcp-%%%%%%.json");
    const auto write = [&file](const std::string& text) { boost::nowide::ofstream(file.string(), std::ios::binary) << text; };

    write(json{{"token", TOKEN}, {"port", PORT}}.dump());
    CHECK(saved_token(file.string()) == TOKEN);
    write(json{{"token", "short"}}.dump());
    CHECK(saved_token(file.string()).empty());
    write(json{{"token", std::string(64, 'z')}}.dump());
    CHECK(saved_token(file.string()).empty());
    write("{broken");
    CHECK(saved_token(file.string()).empty());
    boost::filesystem::remove(file);
    CHECK(saved_token(file.string()).empty());
}

TEST_CASE("Tool arguments: printers, slots, values, plates", "[Mcp]")
{
    std::vector<PrinterRecord> printers(2);
    printers[0].id   = "abc";
    printers[0].name = "K2 1";
    printers[1].id   = "def";
    printers[1].name = "Flashforge Creator 5 Pro";
    CHECK(find_printer(printers, "k2 1").id == "abc");
    CHECK(find_printer(printers, "K21").id == "abc");
    CHECK(find_printer(printers, "def").name == "Flashforge Creator 5 Pro");
    CHECK_THROWS_AS(find_printer(printers, "P1S"), std::invalid_argument);
    try {
        find_printer(printers, "P1S");
    } catch (const std::invalid_argument& error) {
        CHECK(std::string(error.what()).find("K2 1, Flashforge Creator 5 Pro") != std::string::npos);
    }

    std::vector<FilamentSlot> slots(2);
    slots[0].label = "1A";
    slots[1].label = "Slot 2";
    slots[1].index = 1;
    CHECK(find_slot(slots, "1a")->label == "1A");
    CHECK(find_slot(slots, "slot2")->index == 1);
    CHECK_FALSE(find_slot(slots, "3"));

    CHECK(setting_text("tree(auto)") == "tree(auto)");
    CHECK(setting_text(25) == "25");
    CHECK(setting_text(0.4) == "0.4");
    CHECK(setting_text(true) == "1");
    CHECK(setting_text(false) == "0");
    CHECK_THROWS_AS(setting_text(json::array({1, 2})), std::invalid_argument);

    CHECK(job_action("Pause") == JobAction::Pause);
    CHECK(job_action("resume") == JobAction::Resume);
    CHECK(job_action("stop") == JobAction::Cancel);
    CHECK_FALSE(job_action("start"));

    CHECK(duration_text(0) == "0m");
    CHECK(duration_text(59 * 60) == "59m");
    CHECK(duration_text(3600 + 60) == "1h 1m");
    CHECK(duration_text(86400 * 1 + 7 * 3600 + 52 * 60 + 27) == "1d 7h 52m");
    CHECK(duration_text(86400) == "1d 0h 0m");

    CHECK(plate_argument(json::object(), 3, 2) == 2);
    CHECK(plate_argument(json{{"plate", 3}}, 3, 1) == 3);
    CHECK_THROWS_AS(plate_argument(json{{"plate", 4}}, 3, 1), std::invalid_argument);
    CHECK_THROWS_AS(plate_argument(json{{"plate", 0}}, 3, 1), std::invalid_argument);
    CHECK_THROWS_AS(plate_argument(json{{"plate", "1"}}, 3, 1), std::invalid_argument);
}

TEST_CASE("Every tool has a name, a description and an object schema", "[Mcp]")
{
    const std::vector<ToolSpec> specs = McpTools().specs();
    REQUIRE(specs.size() >= 10);
    std::set<std::string> names;
    for (const ToolSpec& spec : specs) {
        CAPTURE(spec.name);
        CHECK(names.insert(spec.name).second);
        CHECK(spec.description.size() > 20);
        CHECK(spec.input_schema["type"] == "object");
        for (const json& key : spec.input_schema["required"])
            CHECK(spec.input_schema["properties"].contains(key.get<std::string>()));
    }
    // Only the looking ones say they change nothing.
    for (const char* changes : {"set_settings", "slice", "save_copy", "send_to_printers", "control_print", "set_slot"})
        CHECK_FALSE(std::find_if(specs.begin(), specs.end(), [&](const ToolSpec& s) { return s.name == changes; })->read_only);
}

namespace {

namespace http = boost::beast::http;

http::response<http::string_body> post_to(int port, const std::string& target, const std::string& body, const std::string& key,
                                          const std::string& host = "")
{
    boost::asio::io_context    io;
    boost::beast::tcp_stream   stream(io);
    stream.connect(boost::asio::ip::tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), boost::asio::ip::port_type(port)));
    http::request<http::string_body> request(http::verb::post, target, 11);
    request.set(http::field::host, host.empty() ? "127.0.0.1:" + std::to_string(port) : host);
    request.set(http::field::content_type, "application/json");
    if (!key.empty())
        request.set(http::field::authorization, "Bearer " + key);
    request.body() = body;
    request.prepare_payload();
    http::write(stream, request);
    boost::beast::flat_buffer         buffer;
    http::response<http::string_body> response;
    http::read(stream, buffer, response);
    return response;
}

} // namespace

TEST_CASE("The server answers MCP over HTTP on 127.0.0.1 and turns strangers away", "[Mcp]")
{
    McpServer   server(TOOLS, run_test_tool, TOKEN);
    std::string error;
    // A high range, clear of a Maelstrom that may be open while the tests run.
    REQUIRE(server.start(PORT + 100, 20, error));
    const int port = server.port();

    const auto answer = post_to(port, "/mcp", request(1, "tools/call", {{"name", "echo"}, {"arguments", {{"hi", true}}}}).dump(), TOKEN);
    CHECK(answer.result() == http::status::ok);
    CHECK(answer[http::field::content_type] == "application/json");
    CHECK(json::parse(answer.body())["result"]["isError"] == false);

    CHECK(post_to(port, "/mcp", json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}.dump(), TOKEN).result() == http::status::accepted);
    CHECK(post_to(port, "/mcp", request(2, "ping").dump(), "").result() == http::status::unauthorized);
    CHECK(post_to(port, "/mcp", request(3, "ping").dump(), TOKEN, "evil.example:" + std::to_string(port)).result() == http::status::forbidden);
    CHECK(post_to(port, "/other", request(4, "ping").dump(), TOKEN).result() == http::status::not_found);

    // Two servers can't share a port; the second takes the next one.
    McpServer second(TOOLS, run_test_tool, TOKEN);
    REQUIRE(second.start(port, 5, error));
    CHECK(second.port() > port);
    second.stop();
    server.stop();
    CHECK_THROWS(post_to(port, "/mcp", request(5, "ping").dump(), TOKEN));
}

TEST_CASE("A name that isn't UTF-8 doesn't stop the MCP server", "[Mcp]")
{
    const std::string bad = "cover \xff\xfe.3mf";
    const ToolRunner  run = [&bad](const std::string& name, const json&) -> ToolResult {
        if (name == "echo")
            return {json{{"job", bad}}};
        throw std::runtime_error(bad);
    };
    McpServer   server(TOOLS, run, TOKEN);
    std::string error;
    REQUIRE(server.start(PORT + 200, 20, error));
    for (const char* tool : {"echo", "fail", "echo"}) {
        CAPTURE(tool);
        const auto answer = post_to(server.port(), "/mcp", request(1, "tools/call", {{"name", tool}}).dump(), TOKEN);
        CHECK(answer.result() == http::status::ok);
        CHECK(json::parse(answer.body())["result"]["content"][0]["text"].get<std::string>().find("cover") != std::string::npos);
    }
}

TEST_CASE("One failed connection doesn't end the MCP server", "[Mcp]")
{
    CHECK(listens_on(boost::asio::error::connection_aborted, true));
    CHECK(listens_on(boost::asio::error::no_descriptors, true));
    CHECK_FALSE(listens_on(boost::asio::error::operation_aborted, true));
    CHECK_FALSE(listens_on(boost::asio::error::connection_aborted, false));
}

TEST_CASE("Work an AI was told timed out isn't done later", "[Mcp]")
{
    UiCall late;
    CHECK(late.give_up());
    CHECK_FALSE(late.begin());

    UiCall running;
    CHECK(running.begin());
    CHECK_FALSE(running.given_up());
    CHECK_FALSE(running.give_up()); // too late to take it back, so the AI must not hear that nothing happened
    CHECK(running.given_up());
}

TEST_CASE("A late Yes only counts for the print he was asked about", "[Mcp]")
{
    PrinterStatus asked;
    asked.state    = PrinterState::Printing;
    asked.job_name = "cover.gcode";
    asked.progress = 0.9;
    PrinterStatus now = asked;
    now.progress      = 0.95;
    for (const JobAction action : {JobAction::Pause, JobAction::Resume, JobAction::Cancel})
        CHECK(late_yes_problem(asked, now, action).empty());

    SECTION("the next print is another file")
    {
        now.job_name = "stand.gcode";
        CHECK_FALSE(late_yes_problem(asked, now, JobAction::Cancel).empty());
    }
    SECTION("the next print is the same file")
    {
        now.progress = 0.01;
        CHECK_FALSE(late_yes_problem(asked, now, JobAction::Cancel).empty());
    }
    SECTION("it is done")
    {
        now.state = PrinterState::Finished;
        CHECK_FALSE(late_yes_problem(asked, now, JobAction::Cancel).empty());
    }
    SECTION("he paused it himself")
    {
        now.state = PrinterState::Paused;
        CHECK_FALSE(late_yes_problem(asked, now, JobAction::Pause).empty());
        CHECK(late_yes_problem(asked, now, JobAction::Cancel).empty());
    }
}

TEST_CASE("An AI can't throw away what is being sliced", "[Mcp]")
{
    CHECK(slice_start(false, false, false) == SliceStart::Start);
    CHECK(slice_start(false, true, false) == SliceStart::OtherPlate);
    CHECK(slice_start(false, true, true) == SliceStart::Wait);
    CHECK(slice_start(true, false, true) == SliceStart::Loading);
}

TEST_CASE("Settings of several presets change together or not at all", "[Mcp]")
{
    std::vector<std::string> applied;
    const auto group = [&applied](const std::string& name, bool passes, bool applies = true) {
        return SettingsGroup{name,
                             [passes] { if (!passes) throw std::invalid_argument("bad value"); },
                             [&applied, name, applies] {
                                 if (!applies)
                                     throw std::runtime_error("broke.");
                                 applied.push_back(name);
                             }};
    };
    CHECK_THROWS_AS(apply_together({group("process", true), group("printer", false)}), std::invalid_argument);
    CHECK(applied.empty());
    CHECK_THROWS_WITH(apply_together({group("process", true), group("printer", true, false)}), "broke. The process settings did change.");
    applied.clear();
    apply_together({group("process", true), group("printer", true)});
    CHECK(applied.size() == 2);
}

TEST_CASE("MCP fields of the wrong type get an error and not an exception", "[Mcp]")
{
    for (const char* body : {R"({"jsonrpc":2.0,"id":1,"method":"ping"})", R"({"jsonrpc":null,"id":1,"method":"ping"})"}) {
        CAPTURE(body);
        CHECK((*handle_text(body, TOOLS, run_test_tool))["error"]["code"] == INVALID_REQUEST);
    }
    for (const json& version : {json(7), json(nullptr), json::array()}) {
        CAPTURE(version);
        CHECK(call(request(1, "initialize", {{"protocolVersion", version}}))["result"]["protocolVersion"] == PROTOCOL_VERSIONS.front());
    }
}
