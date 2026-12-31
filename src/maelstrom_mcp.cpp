// maelstrom-mcp.exe: lets an AI app that only knows the "stdio" way of MCP talk to Maelstrom.
// The app starts this program and writes one JSON-RPC message per line; each goes to the server
// inside the running Maelstrom, and its answer comes back as one line. The address and the key
// are read from mcp.json in Maelstrom's data folder each time, so it keeps working after
// Maelstrom restarts on another port.
//
//   maelstrom-mcp.exe [--data-dir <folder>]     default: %APPDATA%\Maelstrom
#include <windows.h>
#include <winhttp.h>

#include <nlohmann/json.hpp>

#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>

using nlohmann::json;

namespace {

constexpr DWORD CONNECT_TIMEOUT_MS = 5000;
// Long: a tool may wait for him to click Yes in Maelstrom, up to ten minutes.
constexpr DWORD ANSWER_TIMEOUT_MS  = 11 * 60 * 1000;
constexpr int   SERVER_GONE        = -32000;

struct Server
{
    int         port = 0;
    std::string token;
};

std::wstring wide(const std::string& text)
{
    if (text.empty())
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), size);
    return out;
}

std::wstring default_data_dir()
{
    wchar_t buffer[MAX_PATH];
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
    return length > 0 && length < MAX_PATH ? std::wstring(buffer) + L"\\Maelstrom" : std::wstring();
}

std::optional<Server> read_server(const std::wstring& data_dir)
{
    std::ifstream in(data_dir + L"\\mcp.json", std::ios::binary);
    if (!in)
        return std::nullopt;
    try {
        const json about = json::parse(in);
        Server server{about.value("port", 0), about.value("token", "")};
        if (server.port <= 0 || server.token.empty())
            return std::nullopt;
        return server;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

// The answer's status and body. Status 0 when Maelstrom couldn't be reached.
std::pair<DWORD, std::string> post(const Server& server, const std::string& body)
{
    std::pair<DWORD, std::string> result{0, {}};
    HINTERNET session = WinHttpOpen(L"maelstrom-mcp", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr)
        return result;
    WinHttpSetTimeouts(session, CONNECT_TIMEOUT_MS, CONNECT_TIMEOUT_MS, CONNECT_TIMEOUT_MS, ANSWER_TIMEOUT_MS);
    HINTERNET connection = WinHttpConnect(session, L"127.0.0.1", INTERNET_PORT(server.port), 0);
    HINTERNET request    = connection ? WinHttpOpenRequest(connection, L"POST", L"/mcp", nullptr, WINHTTP_NO_REFERER,
                                                           WINHTTP_DEFAULT_ACCEPT_TYPES, 0) : nullptr;
    if (request != nullptr) {
        const std::wstring headers = L"Content-Type: application/json\r\nAccept: application/json, text/event-stream\r\nAuthorization: Bearer " +
                                     wide(server.token) + L"\r\n";
        if (WinHttpSendRequest(request, headers.c_str(), DWORD(-1L), const_cast<char*>(body.data()), DWORD(body.size()), DWORD(body.size()), 0) &&
            WinHttpReceiveResponse(request, nullptr)) {
            DWORD status = 0, size = sizeof(status);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
            result.first = status;
            DWORD available = 0;
            while (WinHttpQueryDataAvailable(request, &available) && available > 0) {
                std::string chunk(available, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk.data(), available, &read) || read == 0)
                    break;
                result.second.append(chunk.data(), read);
            }
        }
        WinHttpCloseHandle(request);
    }
    if (connection != nullptr)
        WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return result;
}

void say(const json& message)
{
    std::cout << message.dump() << '\n' << std::flush;
}

void say_error(const json& id, const std::string& why)
{
    say(json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", SERVER_GONE}, {"message", why}}}});
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    // The other side splits on \n; text mode would add \r to every answer.
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    std::wstring data_dir = default_data_dir();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::wstring(argv[i]) == L"--data-dir")
            data_dir = argv[++i];

    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.find_first_not_of(" \t") == std::string::npos)
            continue;
        json id; // stays null for a notification, which gets no answer
        try {
            const json message = json::parse(line);
            if (message.is_object() && message.contains("id"))
                id = message["id"];
        } catch (const std::exception&) {
            say(json{{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", -32700}, {"message", "That isn't JSON"}}}});
            continue;
        }

        const std::optional<Server> server = read_server(data_dir);
        if (!server) {
            if (!id.is_null())
                say_error(id, "Maelstrom isn't open, or AI connections are off in its Preferences. Open it and try again.");
            continue;
        }
        const auto [status, body] = post(*server, line);
        if (status == 200 && !body.empty())
            std::cout << body << '\n' << std::flush;
        else if (status == 202)
            continue;
        else if (!id.is_null())
            say_error(id, status == 0 ? "Maelstrom isn't answering. Is it open?" : "Maelstrom said " + std::to_string(status) + ": " + body);
    }
    return 0;
}
