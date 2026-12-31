#include "McpProtocol.hpp"

#include "libslic3r_version.h"

#include <algorithm>
#include <cctype>
#include <random>
#include <stdexcept>

namespace Slic3r::GUI::Mcp {

namespace {

constexpr const char* SERVER_NAME = "maelstrom";
constexpr const char* INSTRUCTIONS =
    "Maelstrom is a 3D printing slicer that runs several printers at once. Start with get_overview and "
    "list_printers. Changes to settings only change the open project, nothing is saved over his files. "
    "Sending a print and pausing, resuming or cancelling one wait for the user to say yes in Maelstrom; "
    "never claim one happened unless the tool says so.";

json rpc_error(const json& id, int code, const std::string& message)
{
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

json rpc_result(const json& id, json result)
{
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}

json tool_list(const std::vector<ToolSpec>& tools)
{
    json list = json::array();
    for (const ToolSpec& tool : tools) {
        json entry{{"name", tool.name}, {"description", tool.description}, {"inputSchema", tool.input_schema}};
        entry["annotations"] = {{"readOnlyHint", tool.read_only}};
        list.push_back(std::move(entry));
    }
    return json{{"tools", list}};
}

json tool_content(const ToolResult& result)
{
    const std::string text = result.payload.is_string() ? result.payload.get<std::string>() : to_text(result.payload, 1);
    return json{{"content", json::array({json{{"type", "text"}, {"text", text}}})}, {"isError", result.error}};
}

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

// "127.0.0.1:13619" -> {"127.0.0.1", "13619"}, "[::1]:13619" -> {"[::1]", "13619"}, "localhost" -> {"localhost", ""}
std::pair<std::string, std::string> split_host(const std::string& host)
{
    std::size_t name_end = host.size();
    if (!host.empty() && host.front() == '[') {
        const auto bracket = host.find(']');
        name_end = bracket == std::string::npos ? host.size() : bracket + 1;
    } else if (const auto colon = host.rfind(':'); colon != std::string::npos) {
        name_end = colon;
    }
    const std::string port = name_end < host.size() && host[name_end] == ':' ? host.substr(name_end + 1) : std::string();
    return {lower(host.substr(0, name_end)), port};
}

bool is_local_name(const std::string& name)
{
    return name == "127.0.0.1" || name == "localhost" || name == "[::1]";
}

} // namespace

std::string to_text(const json& value, int indent) { return value.dump(indent, ' ', false, json::error_handler_t::replace); }

std::string choose_protocol_version(const std::string& requested)
{
    return std::find(PROTOCOL_VERSIONS.begin(), PROTOCOL_VERSIONS.end(), requested) != PROTOCOL_VERSIONS.end() ? requested :
                                                                                                                PROTOCOL_VERSIONS.front();
}

std::optional<json> handle_message(const json& message, const std::vector<ToolSpec>& tools, const ToolRunner& run)
{
    // Batches were dropped from MCP in 2025-06-18, and nobody sends them to a local server.
    const auto text_field = [](const json& object, const char* key) {
        const auto it = object.find(key);
        return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    if (!message.is_object() || text_field(message, "jsonrpc") != "2.0" || !message.contains("method") ||
        !message["method"].is_string())
        return rpc_error(message.is_object() && message.contains("id") ? message["id"] : json(), INVALID_REQUEST,
                         "Not a JSON-RPC 2.0 request");

    const std::string method = message["method"];
    if (!message.contains("id"))
        return std::nullopt; // a notification: initialized, cancelled. Nothing to say back.
    const json& id     = message["id"];
    const json  params = message.value("params", json::object());

    if (method == "initialize") {
        const std::string asked = params.is_object() ? text_field(params, "protocolVersion") : "";
        return rpc_result(id, json{{"protocolVersion", choose_protocol_version(asked)},
                                   {"capabilities", {{"tools", {{"listChanged", false}}}}},
                                   {"serverInfo", {{"name", SERVER_NAME}, {"version", SoftFever_VERSION}}},
                                   {"instructions", INSTRUCTIONS}});
    }
    if (method == "ping")
        return rpc_result(id, json::object());
    if (method == "tools/list")
        return rpc_result(id, tool_list(tools));
    if (method != "tools/call")
        return rpc_error(id, METHOD_NOT_FOUND, "Unknown method " + method);

    if (!params.is_object() || !params.contains("name") || !params["name"].is_string())
        return rpc_error(id, INVALID_PARAMS, "tools/call needs the tool's name");
    const std::string name = params["name"];
    const json        arguments = params.value("arguments", json::object());
    if (std::none_of(tools.begin(), tools.end(), [&name](const ToolSpec& tool) { return tool.name == name; }))
        return rpc_error(id, INVALID_PARAMS, "There is no tool called " + name);
    if (!arguments.is_object())
        return rpc_error(id, INVALID_PARAMS, "The arguments must be an object");
    try {
        return rpc_result(id, tool_content(run(name, arguments)));
    } catch (const std::invalid_argument& bad) {
        return rpc_result(id, tool_content({bad.what(), true}));
    } catch (const std::exception& failed) {
        return rpc_result(id, tool_content({std::string("It failed: ") + failed.what(), true}));
    }
}

std::optional<json> handle_text(const std::string& body, const std::vector<ToolSpec>& tools, const ToolRunner& run)
{
    json message;
    try {
        message = json::parse(body);
    } catch (const json::parse_error&) {
        return rpc_error(json(), PARSE_ERROR, "That isn't JSON");
    }
    try {
        return handle_message(message, tools, run);
    } catch (const std::exception&) { // nothing above the server's thread would catch it, and the app would be gone
        return rpc_error(message.is_object() && message.contains("id") ? message["id"] : json(), INTERNAL_ERROR, "Maelstrom couldn't answer that");
    }
}

std::string refuse_reason(const RequestHeaders& headers, const std::string& token, int port)
{
    // A page that tricks DNS into pointing its own name at 127.0.0.1 still sends its own name as Host.
    const auto [name, host_port] = split_host(headers.host);
    if (!is_local_name(name))
        return "Only programs on this PC may connect";
    if (host_port != std::to_string(port))
        return "Wrong port";
    if (!headers.origin.empty()) {
        const auto scheme = headers.origin.find("://");
        if (scheme == std::string::npos || !is_local_name(split_host(headers.origin.substr(scheme + 3)).first))
            return "Web pages may not connect";
    }
    const std::string prefix = "Bearer ";
    if (headers.authorization.compare(0, prefix.size(), prefix) != 0 ||
        !same_secret(headers.authorization.substr(prefix.size()), token))
        return "Wrong or missing key";
    return {};
}

std::string make_token()
{
    std::random_device                 source;
    std::uniform_int_distribution<int> nibble(0, 15);
    static constexpr char              HEX[] = "0123456789abcdef";
    std::string                        token(64, '0');
    for (char& c : token)
        c = HEX[nibble(source)];
    return token;
}

bool same_secret(const std::string& a, const std::string& b)
{
    if (a.size() != b.size() || a.empty())
        return false;
    unsigned char difference = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        difference |= static_cast<unsigned char>(a[i] ^ b[i]);
    return difference == 0;
}

} // namespace Slic3r::GUI::Mcp
