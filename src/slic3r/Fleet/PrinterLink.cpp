#include "PrinterLink.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>
#include <wx/string.h>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/format.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/PrintHost.hpp"

namespace Slic3r::Fleet {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

constexpr long PROBE_CONNECT_SECONDS = 5;
constexpr long PROBE_TOTAL_SECONDS   = 8;
constexpr char FLASHFORGE_API_PORT[] = ":8898"; // the one Flashforge::make_http_url() uses

// The service polls every couple of seconds. These hosts have nothing new to say that often, and
// every test() is a full request that the host writes to its log.
constexpr std::chrono::seconds REACHABLE_FOR   = 30s;
constexpr std::chrono::seconds UNREACHABLE_FOR = 4s;

// Some hosts answer an error with a whole web page.
constexpr std::size_t MAX_ERROR_CHARS = 300;

std::string shown_error(const wxString& message)
{
    return message.length() > MAX_ERROR_CHARS ? std::string((message.Left(MAX_ERROR_CHARS) + "...").ToUTF8().data()) :
                                                std::string(message.ToUTF8().data());
}

// Every host class reads its own few of these, and crashes on one that is missing.
DynamicPrintConfig host_config(const PrinterRecord& record, PrintHostType host_type)
{
    DynamicPrintConfig config;
    for (const char* key : {"print_host_webui", "printhost_cafile", "printhost_port", "printhost_user", "printer_model"})
        config.set_key_value(key, new ConfigOptionString(""));
    config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(host_type));
    config.set_key_value("print_host", new ConfigOptionString(record.host));
    config.set_key_value("printhost_apikey", new ConfigOptionString(record.access_code));
    config.set_key_value("printhost_password", new ConfigOptionString(record.access_code));
    config.set_key_value("flashforge_serial_number", new ConfigOptionString(record.serial));
    config.set_key_value("printhost_authorization_type", new ConfigOptionEnum<AuthorizationType>(atKeyPassword));
    config.set_key_value("printhost_ssl_ignore_revoke", new ConfigOptionBool(false));
    return config;
}

// Any of the hosts Orca could already upload to. They take a file and can start it, but the
// PrintHost interface has no way to ask what the printer is doing.
class SendOnlyLink final : public PrinterLink
{
public:
    explicit SendOnlyLink(const PrinterRecord& record);

    PrinterStatus poll() override;
    bool          wants_3mf() const override { return false; }
    bool          can_control() const override { return false; }
    Result        control(JobAction) override { return Result::failure(_u8L("This printer can only be sent files. Use its own screen or web page.")); }
    Result        send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled) override;
    void          stop() override { m_stopping = true; }

private:
    bool          answers() const;
    PrinterStatus check() const;

    std::string                m_host;
    std::string                m_probe_url; // empty for hosts that use sockets, which have their own limits
    std::unique_ptr<PrintHost> m_print_host;
    std::string                m_setup_error;
    std::atomic<bool>          m_stopping{false};
    PrinterStatus              m_last;
    Clock::time_point          m_check_again = Clock::time_point::min();
};

SendOnlyLink::SendOnlyLink(const PrinterRecord& record) : m_host(record.host)
{
    const std::string key   = record.host_type.empty() ? "octoprint" : record.host_type;
    const auto&       types = ConfigOptionEnum<PrintHostType>::get_enum_values();
    const auto        type  = types.find(key);
    if (type == types.end()) {
        m_setup_error = Slic3r::format(_u8L("Unknown host type: %1%. Edit the printer and pick another one."), key);
        return;
    }
    const PrintHostType host_type = static_cast<PrintHostType>(type->second);
    // These two open windows of their own while uploading, which a background thread must not do.
    if (host_type == ht3DPrinterOS || host_type == htSimplyPrint) {
        m_setup_error = _u8L("This cloud service can't be used from the Fleet. Select its printer preset and send from the Prepare tab.");
        return;
    }
    const bool        has_scheme = boost::algorithm::istarts_with(m_host, "http://") || boost::algorithm::istarts_with(m_host, "https://");
    const std::string url        = has_scheme ? m_host : "http://" + m_host;
    if (host_type == htFlashforge) {
        // With both of these Flashforge::test() uses the HTTP API, otherwise the old serial console.
        if (!record.serial.empty() && !record.access_code.empty())
            m_probe_url = "http://" + Http::get_host_from_url(url) + FLASHFORGE_API_PORT;
    } else if (host_type != htMKS) {
        m_probe_url = url;
    }

    DynamicPrintConfig config = host_config(record, host_type);
    m_print_host.reset(PrintHost::get_print_host(&config));
    if (!m_print_host)
        m_setup_error = Slic3r::format(_u8L("Unknown host type: %1%. Edit the printer and pick another one."), key);
}

// PrintHost::test() has no overall timeout. A host that takes the connection and then says
// nothing would hold this thread for good, and the app couldn't close, so ask it something
// with a limit first. Any reply will do, even an error page.
bool SendOnlyLink::answers() const
{
    if (m_probe_url.empty())
        return true;

    bool answered = false;
    Http::get(m_probe_url)
        .timeout_connect(PROBE_CONNECT_SECONDS)
        .timeout_max(PROBE_TOTAL_SECONDS)
        .on_progress([this, &answered](Http::Progress progress, bool& cancel) {
            // The first bytes are the answer, the rest of the page isn't needed.
            if (progress.dlnow > 0)
                answered = true;
            cancel = answered || m_stopping;
        })
        .on_complete([&answered](std::string, unsigned) { answered = true; })
        .on_error([&answered](std::string, std::string, unsigned status) { answered = answered || status != 0; })
        .perform_sync();
    return answered;
}

PrinterStatus SendOnlyLink::check() const
{
    PrinterStatus status;
    if (!answers() || m_stopping) {
        status.message = Slic3r::format(_u8L("No answer from %1%. Check that it is turned on and on the same network."), m_host);
        return status;
    }

    wxString error;
    if (m_print_host->test(error)) {
        // Not Idle: there may well be a print running, and nothing here can tell.
        status.state   = PrinterState::Busy;
        status.message = _u8L("Connected. This host only takes files and doesn't report what the printer is doing.");
        return status;
    }
    const std::string why = shown_error(error);
    if (boost::algorithm::starts_with(why, "HTTP 401") || boost::algorithm::starts_with(why, "HTTP 403")) {
        status.state   = PrinterState::NeedsAuth;
        status.message = _u8L("The host refused the API key or password. Edit the printer and enter it again.");
    } else {
        status.message = why.empty() ? _u8L("The host answered, but not like the selected host type. Check the type and the address.") : why;
    }
    return status;
}

PrinterStatus SendOnlyLink::poll()
{
    if (!m_print_host) {
        PrinterStatus status;
        status.state   = PrinterState::Error;
        status.message = m_setup_error;
        return status;
    }
    if (Clock::now() < m_check_again)
        return m_last;
    try {
        m_last = check();
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: testing " << m_print_host->get_name() << " failed: " << ex.what();
        m_last         = PrinterStatus();
        m_last.message = _u8L("The connection test failed. Trying again.");
    }
    m_check_again = Clock::now() + (m_last.state == PrinterState::Offline ? UNREACHABLE_FOR : REACHABLE_FOR);
    return m_last;
}

Result SendOnlyLink::send(const SendRequest& request, const Progress& progress, const std::atomic<bool>& cancelled)
{
    if (!m_print_host)
        return Result::failure(m_setup_error);

    const boost::filesystem::path source(request.file_path);
    boost::system::error_code     ec;
    if (!boost::filesystem::is_regular_file(source, ec))
        return Result::failure(_u8L("The sliced file is missing. Slice it again."));
    if (request.start && !m_print_host->get_post_upload_actions().has(PrintHostPostUploadAction::StartPrint))
        return Result::failure(_u8L("This host can't start a print by itself. Send the file without starting it, then start it on the printer."));

    const auto give_up = [this, &cancelled] { return cancelled || m_stopping; };
    const auto stopped = [] { return Result::failure(_u8L("The upload was cancelled.")); };
    if (give_up())
        return stopped();

    std::string error;
    bool        all_sent = false;
    try {
        // upload() starts with a test() of its own, see answers().
        if (!answers())
            return give_up() ? stopped() :
                               Result::failure(Slic3r::format(_u8L("No answer from %1%. Check that it is turned on and on the same network."), m_host));

        PrintHostUpload upload;
        upload.source_path = source;
        upload.upload_path = request.remote_name;
        upload.post_action = request.start ? PrintHostPostUploadAction::StartPrint : PrintHostPostUploadAction::None;

        // For these hosts a good reply is all there is to see, so that has to count as taken.
        const bool sent = m_print_host->upload(
            std::move(upload),
            [&progress, &give_up, &all_sent](Http::Progress state, bool& cancel) {
                all_sent = all_sent || (state.ultotal > 0 && state.ulnow >= state.ultotal);
                cancel   = cancel || give_up();
                if (!cancel && progress && state.ultotal > 0)
                    progress(std::min(1.0, static_cast<double>(state.ulnow) / static_cast<double>(state.ultotal)));
            },
            [&error](wxString message) { error = shown_error(message); }, [](wxString, wxString) {});
        if (sent)
            return Result::success();
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: upload to " << m_print_host->get_name() << " failed: " << ex.what();
    }
    // Most of these hosts get the order to start together with the file, so once that is out there is no taking it back.
    if (request.start && all_sent)
        return Result::failure_after_start(
            _u8L("The whole file was sent, but the host didn't confirm the start. Check the printer, it may still begin.") +
            (error.empty() ? std::string() : " " + error));
    if (give_up())
        return stopped();
    return Result::failure(error.empty() ? _u8L("The upload failed. Check the printer and the network, then try again.") : error);
}

} // namespace

std::unique_ptr<PrinterLink> make_send_only_link(const PrinterRecord& record) { return std::make_unique<SendOnlyLink>(record); }

std::unique_ptr<PrinterLink> make_link(const PrinterRecord& record)
{
    switch (record.kind) {
    case LinkKind::Creality: return make_creality_link(record);
    case LinkKind::Flashforge: return make_flashforge_link(record);
    case LinkKind::Bambu: return make_bambu_link(record);
    case LinkKind::Moonraker: return make_moonraker_link(record);
    case LinkKind::SendOnly: break;
    }
    return make_send_only_link(record);
}

} // namespace Slic3r::Fleet
