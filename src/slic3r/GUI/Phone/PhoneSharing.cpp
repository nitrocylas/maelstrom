#include "PhoneSharing.hpp"

#include <boost/asio.hpp>
#include <boost/filesystem.hpp>
#include <boost/process.hpp>
#ifdef _WIN32
#include <boost/process/windows.hpp>
#endif
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <future>
#include <vector>

namespace bp = boost::process;

namespace Slic3r::GUI::Phone {

namespace {

constexpr auto TIME_LIMIT = std::chrono::seconds(20);

boost::filesystem::path find_tailscale()
{
#ifdef _WIN32
    const char* programs = std::getenv("ProgramFiles");
    const boost::filesystem::path usual = boost::filesystem::path(programs != nullptr ? programs : "C:\\Program Files") / "Tailscale" / "tailscale.exe";
    boost::system::error_code     failed;
    if (boost::filesystem::exists(usual, failed))
        return usual;
#endif
    return bp::search_path("tailscale");
}

bool run(const std::vector<std::string>& arguments, std::string& said, std::string& error)
{
    const boost::filesystem::path program = find_tailscale();
    if (program.empty()) {
        error = "Tailscale isn't installed on this PC. The phone needs it to reach Maelstrom.";
        return false;
    }
    try {
        boost::asio::io_context  io;
        std::future<std::string> out, problem;
        bp::child child(program, bp::args(arguments), bp::std_in < bp::null, bp::std_out > out, bp::std_err > problem, io
#ifdef _WIN32
                        , bp::windows::create_no_window
#endif
        );
        io.run_for(TIME_LIMIT);
        // `serve` waits for ever when it wants an OK on Tailscale's website first.
        std::error_code failed;
        if (!child.wait_for(std::chrono::seconds(1), failed)) {
            child.terminate(failed);
            io.run_for(std::chrono::seconds(1));
            error = "Tailscale didn't answer. Open it on this PC and check that it is signed in.";
            return false;
        }
        const auto text = [](std::future<std::string>& stream) {
            return stream.wait_for(std::chrono::seconds(0)) == std::future_status::ready ? stream.get() : std::string();
        };
        said = text(out);
        if (child.exit_code() == 0)
            return true;
        error = "Tailscale: " + text(problem);
    } catch (const std::exception& ex) {
        error = std::string("Tailscale couldn't be started: ") + ex.what();
    }
    return false;
}

} // namespace

std::string tailscale_name(const std::string& status_json, std::string& error)
{
    const nlohmann::json status = nlohmann::json::parse(status_json, nullptr, false);
    std::string          name;
    if (status.is_object() && status.value("BackendState", "") == "Running")
        if (const auto self = status.find("Self"); self != status.end() && self->is_object())
            name = self->value("DNSName", "");
    if (!name.empty() && name.back() == '.')
        name.pop_back();
    if (name.empty())
        error = "Tailscale is signed out on this PC. Open it and sign in, then try again.";
    return name;
}

bool share_with_own_devices(int port, std::string& address, std::string& error)
{
    std::string said;
    if (!run({"status", "--json"}, said, error))
        return false;
    const std::string name = tailscale_name(said, error);
    if (name.empty())
        return false;
    const std::string number = std::to_string(port);
    if (!run({"serve", "--bg", "--http=" + number, "http://127.0.0.1:" + number}, said, error))
        return false;
    address = name + ":" + number;
    return true;
}

bool stop_sharing(int port, std::string& error)
{
    std::string said;
    return run({"serve", "--http=" + std::to_string(port), "off"}, said, error);
}

} // namespace Slic3r::GUI::Phone
