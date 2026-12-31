#include "PhoneServer.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/log/trivial.hpp>

#include <atomic>
#include <cctype>
#include <set>
#include <thread>

namespace Slic3r::GUI::Phone {

namespace asio  = boost::asio;
namespace beast = boost::beast;
namespace http  = beast::http;
using tcp       = asio::ip::tcp;

namespace {

// Taps and file names. Nothing the phone sends is anywhere near this.
constexpr std::size_t BODY_LIMIT         = 256 * 1024;
constexpr auto        IO_TIMEOUT         = std::chrono::seconds(30);
constexpr auto        LISTEN_AGAIN_AFTER = std::chrono::seconds(1);
constexpr const char* KEY_START          = "Bearer ";

bool decode(const std::string& text, std::string& out)
{
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '%') {
            out += text[i] == '+' ? ' ' : text[i];
            continue;
        }
        if (i + 2 >= text.size() || !std::isxdigit(static_cast<unsigned char>(text[i + 1])) || !std::isxdigit(static_cast<unsigned char>(text[i + 2])))
            return false;
        out += char(std::stoi(text.substr(i + 1, 2), nullptr, 16));
        i += 2;
    }
    return out.find('\0') == std::string::npos;
}

} // namespace

bool read_target(const std::string& target, std::string& path, std::map<std::string, std::string>& query)
{
    const std::size_t question = target.find('?');
    path.clear();
    query.clear();
    if (target.empty() || target[0] != '/' || !decode(target.substr(0, question), path))
        return false;
    for (std::size_t at = question; at != std::string::npos;) {
        const std::size_t next  = target.find('&', at + 1);
        const std::string field = target.substr(at + 1, next == std::string::npos ? next : next - at - 1);
        const std::size_t equal = field.find('=');
        std::string       name, value;
        if (!decode(field.substr(0, equal), name) || (equal != std::string::npos && !decode(field.substr(equal + 1), value)))
            return false;
        if (!name.empty())
            query[name] = value;
        at = next;
    }
    return true;
}

struct PhoneServer::Impl : std::enable_shared_from_this<PhoneServer::Impl>
{
    using Stream = std::shared_ptr<beast::tcp_stream>;

    PhoneHandler       handler;
    asio::io_context   io;
    tcp::acceptor      acceptor{io};
    asio::steady_timer listen_again{io};
    // Only here, and only for the server's thread: a camera can answer after the server is gone, and a connection must
    // not outlive `io`.
    std::set<Stream>   open;
    std::thread        thread;

    void accept_next()
    {
        acceptor.async_accept([this](const beast::error_code& error, tcp::socket socket) {
            if (error == asio::error::operation_aborted || !acceptor.is_open())
                return;
            if (error) {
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

    void serve(tcp::socket socket)
    {
        auto stream = std::make_shared<beast::tcp_stream>(std::move(socket));
        auto buffer = std::make_shared<beast::flat_buffer>();
        auto parser = std::make_shared<http::request_parser<http::string_body>>();
        open.insert(stream);
        parser->body_limit(BODY_LIMIT);
        stream->expires_after(IO_TIMEOUT);
        http::async_read(*stream, *buffer, *parser, [this, stream, buffer, parser](const beast::error_code& error, std::size_t) {
            if (error) {
                open.erase(stream);
                return;
            }
            stream->expires_never(); // the answer can take a while, a phone waiting for news gets it after most of a minute
            const auto       answered = std::make_shared<std::atomic<bool>>(false);
            const PhoneReply reply    = [self = weak_from_this(), where = std::weak_ptr<beast::tcp_stream>(stream), answered](PhoneAnswer answer) {
                const std::shared_ptr<Impl> impl = self.lock();
                if (impl == nullptr || answered->exchange(true))
                    return;
                asio::post(impl->io, [impl = impl.get(), where, answer = std::move(answer)]() mutable {
                    if (const Stream stream = where.lock())
                        impl->write(stream, std::move(answer));
                });
            };
            const auto&  message = parser->get();
            PhoneRequest request;
            request.method  = std::string(message.method_string());
            request.body    = message.body();
            request.is_json = boost::algorithm::starts_with(std::string(message[http::field::content_type]), "application/json");
            if (const std::string key(message[http::field::authorization]); boost::algorithm::starts_with(key, KEY_START))
                request.key = key.substr(std::string(KEY_START).size());
            if (!read_target(std::string(message.target()), request.path, request.query)) {
                reply({400, "text/plain", "Bad address"});
                return;
            }
            try {
                handler(std::move(request), reply);
            } catch (const std::exception& failed) {
                BOOST_LOG_TRIVIAL(error) << "Phone: a request failed: " << failed.what();
                reply({500, "text/plain", "That didn't work."});
            }
        });
    }

    void write(const Stream& stream, PhoneAnswer answer)
    {
        auto response = std::make_shared<http::response<http::string_body>>();
        response->version(11);
        response->result(unsigned(answer.status));
        response->set(http::field::content_type, answer.type);
        response->set(http::field::cache_control, "no-store");
        response->set("X-Content-Type-Options", "nosniff");
        response->keep_alive(false);
        response->body() = std::move(answer.body);
        response->prepare_payload();
        stream->expires_after(IO_TIMEOUT);
        http::async_write(*stream, *response, [this, stream, response](const beast::error_code&, std::size_t) {
            beast::error_code ignored;
            stream->socket().shutdown(tcp::socket::shutdown_both, ignored);
            open.erase(stream);
        });
    }
};

PhoneServer::PhoneServer(PhoneHandler handler) : m_impl(std::make_shared<Impl>()) { m_impl->handler = std::move(handler); }

PhoneServer::~PhoneServer() { stop(); }

bool PhoneServer::start(int port, std::string& error)
{
    beast::error_code   failed;
    tcp::acceptor&      acceptor = m_impl->acceptor;
    const tcp::endpoint where(asio::ip::make_address("127.0.0.1"), asio::ip::port_type(port));
    acceptor.open(where.protocol(), failed);
    // Not reuse_address: on Windows that lets a second program take a port that is in use.
    if (!failed)
        acceptor.bind(where, failed);
    if (!failed)
        acceptor.listen(asio::socket_base::max_listen_connections, failed);
    if (failed) {
        beast::error_code ignored;
        acceptor.close(ignored);
        error = failed.message();
        return false;
    }
    m_impl->accept_next();
    m_impl->thread = std::thread([impl = m_impl.get()] { impl->io.run(); });
    return true;
}

void PhoneServer::stop()
{
    if (!m_impl->thread.joinable())
        return;
    m_impl->io.stop();
    m_impl->thread.join();
}

void PhoneServer::after(std::chrono::milliseconds wait, std::function<void()> fn)
{
    auto timer = std::make_shared<asio::steady_timer>(m_impl->io, wait);
    timer->async_wait([timer, fn = std::move(fn)](const beast::error_code& stopped) {
        if (!stopped)
            fn();
    });
}

} // namespace Slic3r::GUI::Phone
