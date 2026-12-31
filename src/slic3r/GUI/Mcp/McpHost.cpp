#include "McpHost.hpp"

#include "McpServer.hpp"
#include "McpTools.hpp"

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <cctype>

namespace Slic3r::GUI::Mcp {

namespace {

constexpr std::size_t TOKEN_LENGTH = 64;

bool write_file(const boost::filesystem::path& file, const json& content)
{
    const boost::filesystem::path temporary = file.string() + ".new";
    {
        boost::nowide::ofstream out(temporary.string(), std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out << content.dump(1);
        if (!out)
            return false;
    }
    boost::system::error_code failed;
    boost::filesystem::rename(temporary, file, failed);
    return !failed;
}

} // namespace

std::string saved_token(const std::string& file)
{
    boost::nowide::ifstream in(file, std::ios::binary);
    if (!in)
        return {};
    try {
        const json saved = json::parse(in);
        const std::string token = saved.value("token", "");
        const bool        hex   = std::all_of(token.begin(), token.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); });
        return token.size() == TOKEN_LENGTH && hex ? token : std::string();
    } catch (const std::exception&) {
        return {}; // a broken file just gets a new key
    }
}

McpHost::McpHost() = default;

McpHost::~McpHost()
{
    if (m_tools)
        m_tools->stop(); // first, so a tool waiting for the UI lets the server's thread go
    m_server.reset();
}

std::unique_ptr<McpHost> McpHost::start(const std::string& data_folder)
{
    const boost::filesystem::path file = boost::filesystem::path(data_folder) / FILE_NAME;
    std::string token = saved_token(file.string());
    if (token.empty())
        token = make_token();

    std::unique_ptr<McpHost> host(new McpHost());
    host->m_tools = std::make_unique<McpTools>();
    McpTools* tools = host->m_tools.get();
    host->m_server  = std::make_unique<McpServer>(tools->specs(), [tools](const std::string& name, const json& arguments) {
        return tools->run(name, arguments);
    }, token);

    std::string error;
    if (!host->m_server->start(FIRST_PORT, PORT_TRIES, error)) {
        BOOST_LOG_TRIVIAL(error) << "AI connections couldn't start: " << error;
        return nullptr;
    }
    const int  port = host->m_server->port();
    const json about{{"url", "http://127.0.0.1:" + std::to_string(port) + ENDPOINT_PATH}, {"port", port}, {"token", token}};
    if (!write_file(file, about))
        BOOST_LOG_TRIVIAL(error) << "AI connections: couldn't write " << file.string();
    BOOST_LOG_TRIVIAL(info) << "AI connections listen on 127.0.0.1:" << port;
    return host;
}

} // namespace Slic3r::GUI::Mcp
