#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

// The parts of the AI connection that don't need the app: which requests get in, and what MCP
// (Model Context Protocol) says back to them. McpServer carries the bytes, McpTools does the work.
namespace Slic3r::GUI::Mcp {

using nlohmann::json;

// Newest first. An AI that asks for one of these gets it, anything else gets the newest.
inline const std::vector<std::string> PROTOCOL_VERSIONS = {"2025-06-18", "2025-03-26", "2024-11-05"};

// JSON-RPC error codes
inline constexpr int PARSE_ERROR      = -32700;
inline constexpr int INVALID_REQUEST  = -32600;
inline constexpr int METHOD_NOT_FOUND = -32601;
inline constexpr int INVALID_PARAMS   = -32602;
inline constexpr int INTERNAL_ERROR   = -32603;

struct ToolSpec
{
    std::string name;
    std::string description;
    json        input_schema; // a JSON schema object
    bool        read_only = false;
};

// What a tool sends back. `error` marks a tool that ran and failed, which the AI is meant to read
// and act on, not a broken request.
struct ToolResult
{
    json payload;
    bool error = false;
};

// Runs one tool. Throws std::invalid_argument for bad arguments.
using ToolRunner = std::function<ToolResult(const std::string& name, const json& arguments)>;

// The answer to one message, or nothing for a notification.
std::optional<json> handle_message(const json& message, const std::vector<ToolSpec>& tools, const ToolRunner& run);
std::optional<json> handle_text(const std::string& body, const std::vector<ToolSpec>& tools, const ToolRunner& run);

// As text to send. Job and file names can hold bytes that aren't UTF-8, those are replaced and don't throw.
std::string to_text(const json& value, int indent = -1);

std::string choose_protocol_version(const std::string& requested);

// The headers that decide whether a request is let in.
struct RequestHeaders
{
    std::string host;
    std::string origin;
    std::string authorization;
};

// Why a request is turned away, empty when it may in. Only this PC may connect, and a web page
// open in a browser on this PC must not: it can't send our key, and its Origin gives it away.
// `port` is the one we listen on.
std::string refuse_reason(const RequestHeaders& headers, const std::string& token, int port);

// 64 hex characters from the system's random source.
std::string make_token();

// Compares without stopping at the first difference, so the time taken says nothing about the key.
bool same_secret(const std::string& a, const std::string& b);

} // namespace Slic3r::GUI::Mcp
