#pragma once

#include <memory>
#include <string>

namespace Slic3r::GUI::Mcp {

class McpServer;
class McpTools;

// The AI connection while the app runs. Writes where to find it and the key to the data folder, in
// mcp.json, which maelstrom-mcp.exe reads so AI apps never need to be told the key.
class McpHost
{
public:
    static constexpr const char* SETTING    = "ai_connections"; // in the app config, "1" or "0"
    static constexpr const char* FILE_NAME  = "mcp.json";
    static constexpr int         FIRST_PORT = 13619; // 13618 is the login callback's
    static constexpr int         PORT_TRIES = 10;    // a second copy of the app takes the next one

    // Null when it is switched off or couldn't start, which is logged.
    static std::unique_ptr<McpHost> start(const std::string& data_folder);
    ~McpHost();

private:
    McpHost();
    std::unique_ptr<McpTools>  m_tools;
    std::unique_ptr<McpServer> m_server;
};

// The key from an earlier mcp.json, so AI apps set up with it keep working. Empty when there is none.
std::string saved_token(const std::string& file);

} // namespace Slic3r::GUI::Mcp
