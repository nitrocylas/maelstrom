#pragma once

#include "McpProtocol.hpp"

#include <boost/system/error_code.hpp>

#include <memory>
#include <string>
#include <vector>

namespace Slic3r::GUI::Mcp {

// Listens on 127.0.0.1 for AI apps that speak MCP over HTTP (the "streamable HTTP" transport, one
// JSON answer per POST, no event streams). One request at a time on its own thread: a tool that waits
// for the user to click Yes holds up the next one, which is what we want anyway.
class McpServer
{
public:
    McpServer(std::vector<ToolSpec> tools, ToolRunner run, std::string token);
    ~McpServer(); // stops and joins

    McpServer(const McpServer&)            = delete;
    McpServer& operator=(const McpServer&) = delete;

    // Takes the first free port from `first` on, `tries` of them. False with `error` set when none is.
    bool start(int first, int tries, std::string& error);
    void stop();
    int  port() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Whether to go on listening after a connection couldn't be taken. Only stop() ends it.
bool listens_on(const boost::system::error_code& error, bool is_open);

// Where AI apps find us: http://127.0.0.1:<port>/mcp
inline constexpr const char* ENDPOINT_PATH = "/mcp";

} // namespace Slic3r::GUI::Mcp
