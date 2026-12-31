#include "McpServer.hpp"

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/log/trivial.hpp>

#include <chrono>
#include <thread>

namespace Slic3r::GUI::Mcp {

namespace asio  = boost::asio;
namespace beast = boost::beast;
namespace http  = beast::http;
using tcp       = asio::ip::tcp;

namespace {

// A setting change or a slice request is a few kB. Anything near this is not from an AI app.
constexpr std::size_t       BODY_LIMIT   = 4 * 1024 * 1024;
// Only for reading the request and writing the answer. The tool itself may take as long as it needs.
constexpr auto              READ_TIMEOUT = std::chrono::seconds(30);
// When Windows is out of sockets, trying again at once would only fail again.
constexpr auto              LISTEN_AGAIN_AFTER = std::chrono::seconds(1);

} // namespace

bool listens_on(const boost::system::error_code& error, bool is_open) { return is_open && error != asio::error::operation_aborted; }

struct McpServer::Impl
{
    std::vector<ToolSpec> tools;
    ToolRunner            run;
    std::string           token;
    int                   port = 0;
    asio::io_context      io;
    tcp::acceptor         acceptor{io};
    asio::steady_timer    listen_again{io};
    std::thread           thread;

    void accept_next()
    {
        acceptor.async_accept([this](const beast::error_code& error, tcp::socket socket) {
            if (error) {
                if (!listens_on(error, acceptor.is_open()))
                    return;
                BOOST_LOG_TRIVIAL(warning) << "AI connections: one couldn't be taken: " << error.message();
                listen_again.expires_after(LISTEN_AGAIN_AFTER);
                listen_again.async_wait([this](const beast::error_code& stopped) {
                    if (!stopped)
                        accept_next();
                });
                return;
            }
            serve(std::move(socket));
            accept_next();
        });
    }

    // One request per connection. AI apps keep connections alive, but a fresh one costs nothing on
    // 127.0.0.1 and nothing is left half-read when a tool runs long.
    void serve(tcp::socket socket)
    {
        auto stream  = std::make_shared<beast::tcp_stream>(std::move(socket));
        auto buffer  = std::make_shared<beast::flat_buffer>();
        auto parser  = std::make_shared<http::request_parser<http::string_body>>();
        parser->body_limit(BODY_LIMIT);
        stream->expires_after(READ_TIMEOUT);
        http::async_read(*stream, *buffer, *parser, [this, stream, buffer, parser](const beast::error_code& error, std::size_t) {
            if (error)
                return;
            auto response = std::make_shared<http::response<http::string_body>>(answer(parser->get()));
            stream->expires_after(READ_TIMEOUT);
            http::async_write(*stream, *response, [stream, response](const beast::error_code&, std::size_t) {
                beast::error_code ignored;
                stream->socket().shutdown(tcp::socket::shutdown_both, ignored);
            });
        });
    }

    http::response<http::string_body> answer(const http::request<http::string_body>& request)
    {
        try {
            return answer_or_throw(request);
        } catch (const std::exception& failed) { // this thread has nobody above it to catch it
            BOOST_LOG_TRIVIAL(error) << "AI connections: no answer possible: " << failed.what();
            http::response<http::string_body> response{http::status::internal_server_error, request.version()};
            response.keep_alive(false);
            response.prepare_payload();
            return response;
        }
    }

    http::response<http::string_body> answer_or_throw(const http::request<http::string_body>& request)
    {
        http::response<http::string_body> response;
        response.version(request.version());
        response.keep_alive(false);
        const auto reply = [&response](http::status status, std::string body, const char* type = "text/plain") {
            response.result(status);
            response.set(http::field::content_type, type);
            response.body() = std::move(body);
            response.prepare_payload();
            return response;
        };

        const std::string target(request.target());
        if (target != ENDPOINT_PATH && target.rfind(std::string(ENDPOINT_PATH) + "?", 0) != 0)
            return reply(http::status::not_found, "Not here. Maelstrom listens on /mcp");

        const RequestHeaders headers{std::string(request[http::field::host]), std::string(request[http::field::origin]),
                                     std::string(request[http::field::authorization])};
        if (const std::string why = refuse_reason(headers, token, port); !why.empty()) {
            BOOST_LOG_TRIVIAL(warning) << "AI connection refused: " << why; // never the key
            return reply(why == "Wrong or missing key" ? http::status::unauthorized : http::status::forbidden, why);
        }
        // No event stream to open: every answer comes back with its POST.
        if (request.method() != http::verb::post) {
            response.set(http::field::allow, "POST");
            return reply(http::status::method_not_allowed, "Only POST");
        }

        const std::optional<json> out = handle_text(request.body(), tools, run);
        if (!out)
            return reply(http::status::accepted, {});
        return reply(http::status::ok, to_text(*out), "application/json");
    }
};

McpServer::McpServer(std::vector<ToolSpec> tools, ToolRunner run, std::string token) : m_impl(std::make_unique<Impl>())
{
    m_impl->tools = std::move(tools);
    m_impl->run   = std::move(run);
    m_impl->token = std::move(token);
}

McpServer::~McpServer() { stop(); }

bool McpServer::start(int first, int tries, std::string& error)
{
    for (int port = first; port < first + tries; ++port) {
        beast::error_code failed;
        tcp::acceptor&    acceptor = m_impl->acceptor;
        const tcp::endpoint where(asio::ip::make_address("127.0.0.1"), asio::ip::port_type(port));
        acceptor.open(where.protocol(), failed);
        // Not reuse_address: on Windows that lets a second process take a port that is already in use.
        if (!failed)
            acceptor.bind(where, failed);
        if (!failed)
            acceptor.listen(asio::socket_base::max_listen_connections, failed);
        if (failed) {
            beast::error_code ignored;
            acceptor.close(ignored);
            error = failed.message();
            continue;
        }
        m_impl->port = port;
        m_impl->accept_next();
        m_impl->thread = std::thread([impl = m_impl.get()] { impl->io.run(); });
        return true;
    }
    error = "No free port from " + std::to_string(first) + " to " + std::to_string(first + tries - 1) + ": " + error;
    return false;
}

void McpServer::stop()
{
    if (!m_impl || !m_impl->thread.joinable())
        return;
    asio::post(m_impl->io, [impl = m_impl.get()] {
        beast::error_code ignored;
        impl->acceptor.close(ignored);
    });
    m_impl->io.stop();
    m_impl->thread.join();
}

int McpServer::port() const { return m_impl->port; }

} // namespace Slic3r::GUI::Mcp
