#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace Slic3r::GUI::Phone {

struct PhoneRequest
{
    std::string                        method; // "GET", "POST"
    std::string                        path;   // "/api/state", without the query
    std::map<std::string, std::string> query;  // decoded
    std::string                        body;
    std::string                        key;    // the phone's, from the Authorization header
    bool                               is_json = false;
};

struct PhoneAnswer
{
    int         status = 200;
    std::string type   = "application/json";
    std::string body   = "{}";
};

// Answers one request, from any thread and whenever it is ready. Only the first answer counts, so a time limit can
// answer too. Copies belong to the same request.
using PhoneReply   = std::function<void(PhoneAnswer)>;
using PhoneHandler = std::function<void(PhoneRequest, PhoneReply)>;

// "/api/files?folder=C%3A%5C&x=1" in its parts. False for something that isn't a proper address.
bool read_target(const std::string& target, std::string& path, std::map<std::string, std::string>& query);

// Listens on 127.0.0.1 only. Tailscale on this PC hands his own devices through to it, nothing in the house or on the
// internet can reach it. The handler runs on the server's one thread and must not wait there: it answers later.
class PhoneServer
{
public:
    explicit PhoneServer(PhoneHandler handler);
    ~PhoneServer(); // stops and joins. Answers that come after that go nowhere

    PhoneServer(const PhoneServer&)            = delete;
    PhoneServer& operator=(const PhoneServer&) = delete;

    bool start(int port, std::string& error);
    void stop();
    // On the server's thread, not at all when it is stopped before.
    void after(std::chrono::milliseconds wait, std::function<void()> fn);

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

} // namespace Slic3r::GUI::Phone
