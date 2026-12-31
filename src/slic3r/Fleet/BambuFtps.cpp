#include "BambuFtps.hpp"

#include "../Utils/Http.hpp"
#include "libslic3r/Utils.hpp"

#include <curl/curl.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdio.hpp>

#include <algorithm>
#include <cstdio>
#include <memory>

namespace Slic3r::Fleet {

namespace {

constexpr int  FTPS_PORT               = 990;
constexpr char FTP_USER[]              = "bblp";
constexpr long CONNECT_TIMEOUT_SECONDS = 15;
constexpr long REPLY_TIMEOUT_SECONDS   = 60; // it can need a while to flush the file before saying 226
// The P1S writes at only 50-100 KB/s, so there is no limit on the whole upload, just on standing still.
constexpr long STALL_SPEED             = 512; // bytes per second
constexpr long STALL_SECONDS           = 60;

constexpr char PRINTABLE_ENDING[] = ".gcode.3mf";

struct CurlFree
{
    void operator()(CURL* handle) const { curl_easy_cleanup(handle); }
    void operator()(curl_slist* list) const { curl_slist_free_all(list); }
    void operator()(char* text) const { curl_free(text); }
};

struct FileClose
{
    void operator()(std::FILE* file) const { std::fclose(file); }
};

struct Transfer
{
    std::FILE*                    file = nullptr;
    curl_off_t                    size = 0;
    const PrinterLink::Progress*  progress    = nullptr;
    const std::function<bool()>*  should_stop = nullptr;
    BambuIdentity                 identity;
    double                        reported = -1;
};

int verify_bambu_certificate(X509_STORE_CTX* store, void* arg)
{
    auto& identity = *static_cast<BambuIdentity*>(arg);
    if (X509_verify_cert(store) <= 0) {
        identity.chain_error = X509_verify_cert_error_string(X509_STORE_CTX_get_error(store));
        return 0;
    }

    char  name[64] = {};
    X509* leaf     = X509_STORE_CTX_get0_cert(store);
    if (leaf != nullptr)
        X509_NAME_get_text_by_NID(X509_get_subject_name(leaf), NID_commonName, name, sizeof(name));
    identity.presented_serial = name;
    if (!boost::iequals(identity.presented_serial, identity.expected_serial)) {
        X509_STORE_CTX_set_error(store, X509_V_ERR_HOSTNAME_MISMATCH);
        return 0;
    }
    return 1;
}

CURLcode prepare_tls(CURL*, void* context, void* arg)
{
    auto* transfer = static_cast<Transfer*>(arg);
    return require_bambu_identity(static_cast<SSL_CTX*>(context), transfer->identity) ? CURLE_OK : CURLE_SSL_CACERT_BADFILE;
}

size_t read_file(char* buffer, size_t size, size_t count, void* arg)
{
    auto*        transfer = static_cast<Transfer*>(arg);
    const size_t got      = std::fread(buffer, 1, size * count, transfer->file);
    return std::ferror(transfer->file) ? CURL_READFUNC_ABORT : got;
}

// Curl hands us the directory chatter as if it were content, and would print it otherwise.
size_t ignore_data(char*, size_t size, size_t count, void*) { return size * count; }

int on_progress(void* arg, curl_off_t, curl_off_t, curl_off_t, curl_off_t sent)
{
    auto* transfer = static_cast<Transfer*>(arg);
    if ((*transfer->should_stop)())
        return 1;
    if (transfer->size > 0 && *transfer->progress) {
        // Curl calls this many times a second, the page only needs whole percents.
        const double done = std::min(1.0, double(sent) / double(transfer->size));
        if (done - transfer->reported >= 0.01 || (done >= 1.0 && transfer->reported < 1.0)) {
            transfer->reported = done;
            (*transfer->progress)(done);
        }
    }
    return 0;
}

// Asks how big the file on the printer is, -1 when the printer won't say.
curl_off_t remote_size(CURL* curl)
{
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 0L);
    curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    if (curl_easy_perform(curl) != CURLE_OK)
        return -1;
    curl_off_t size = -1;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &size);
    return size;
}

std::string describe_failure(CURLcode code, long reply, const BambuIdentity& identity)
{
    if (const std::string problem = identity.problem(); !problem.empty())
        return problem;
    const std::string storage = bambu_storage(identity.expected_serial);
    if (code == CURLE_LOGIN_DENIED)
        return "The printer refused the access code for the upload. Check the code on its screen under Settings > Network.";
    if (const std::string problem = ftp_reply_problem(reply, storage); !problem.empty())
        return problem;
    switch (code) {
    case CURLE_COULDNT_CONNECT: return "The printer doesn't accept uploads right now. Check that it is on and its " + storage + " is plugged in.";
    case CURLE_SSL_CONNECT_ERROR:
        // It says "too many connections" in plain text where the handshake should be.
        return "The printer closed the upload connection. Close other programs that are using it, or restart the printer, and try again.";
    case CURLE_OPERATION_TIMEDOUT:
    case CURLE_FTP_ACCEPT_TIMEOUT: return "The upload stopped moving. Check the printer's Wi-Fi and " + storage + ", then try again.";
    case CURLE_READ_ERROR: return "The sliced file couldn't be read while uploading.";
    default: return std::string("The upload failed: ") + curl_easy_strerror(code) + ".";
    }
}

} // namespace

std::string BambuIdentity::problem() const
{
    if (!chain_error.empty())
        return "The device at this address has no valid Bambu Lab certificate (" + chain_error +
               "). Check the IP address, and that this PC's date is right.";
    if (!presented_serial.empty() && !boost::iequals(presented_serial, expected_serial))
        return "The printer at this address has serial number " + presented_serial + ", not " + expected_serial +
               ". Correct the serial number or the IP address.";
    return {};
}

bool require_bambu_identity(SSL_CTX* context, BambuIdentity& identity)
{
    const std::string bundle = resources_dir() + "/cert/printer.cer";
    if (SSL_CTX_load_verify_locations(context, bundle.c_str(), nullptr) != 1) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: can't load Bambu's certificates from " << bundle;
        return false;
    }
    SSL_CTX_set_verify(context, SSL_VERIFY_PEER, nullptr);
    // P2S hangs on a TLS 1.3 hello, and the older ones only speak 1.2 anyway.
    SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(context, TLS1_2_VERSION);
    SSL_CTX_set_cert_verify_callback(context, verify_bambu_certificate, &identity);
    return true;
}

std::string bambu_storage(const std::string& serial)
{
    for (const char* prefix : {"31B", "094"}) // H2C, and the H2D with the first H2Cs
        if (boost::istarts_with(serial, prefix))
            return "USB stick";
    return "SD card";
}

std::string ftp_reply_problem(long reply_code, const std::string& storage)
{
    switch (reply_code) {
    case 421: return "The printer has too many open connections. Close other programs that are using it, or restart the printer.";
    case 530: return "The printer refused the access code for the upload. Check the code on its screen under Settings > Network.";
    case 452:
    case 552: return "The printer's " + storage + " is full. Delete some files on it and try again.";
    case 550:
    case 553: return "The printer couldn't write the file. Check that its " + storage + " is plugged in and not full.";
    default: return {};
    }
}

std::string bambu_file_name(const std::string& name)
{
    if (boost::iends_with(name, PRINTABLE_ENDING))
        return name;
    std::string stem = name;
    for (const char* ending : {".3mf", ".gcode"})
        if (boost::iends_with(stem, ending)) {
            stem.resize(stem.size() - std::string(ending).size());
            break;
        }
    return stem + PRINTABLE_ENDING;
}

Result upload_to_bambu(const BambuUpload& upload, const PrinterLink::Progress& progress, const std::function<bool()>& should_stop)
{
    std::unique_ptr<std::FILE, FileClose> file(boost::nowide::fopen(upload.file_path.c_str(), "rb"));
    boost::system::error_code             size_error;
    const auto                            size = boost::filesystem::file_size(boost::filesystem::path(upload.file_path), size_error);
    if (!file || size_error || size == 0)
        return Result::failure("The sliced file is missing or empty.");

    Http::tls_global_init();
    std::unique_ptr<CURL, CurlFree> curl(curl_easy_init());
    if (!curl)
        return Result::failure("The upload couldn't be set up.");

    Transfer transfer;
    transfer.file                     = file.get();
    transfer.size                     = static_cast<curl_off_t>(size);
    transfer.progress                 = &progress;
    transfer.should_stop              = &should_stop;
    transfer.identity.expected_serial = upload.serial;

    // Using the serial as the host name makes curl send it as SNI, and the resolve entry points it at the printer.
    const std::string                     authority = upload.serial + ":" + std::to_string(FTPS_PORT);
    std::unique_ptr<curl_slist, CurlFree> resolve(curl_slist_append(nullptr, (authority + ":" + upload.address).c_str()));
    std::unique_ptr<char, CurlFree>       escaped(
        curl_easy_escape(curl.get(), upload.remote_name.c_str(), static_cast<int>(upload.remote_name.size())));
    if (!resolve || !escaped)
        return Result::failure("The upload couldn't be set up.");
    const std::string url = "ftps://" + authority + "/" + escaped.get();

    CURL* handle = curl.get();
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_RESOLVE, resolve.get());
    curl_easy_setopt(handle, CURLOPT_PROXY, ""); // a proxy set for the whole PC can't reach the printer
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_USERNAME, FTP_USER);
    curl_easy_setopt(handle, CURLOPT_PASSWORD, upload.access_code.c_str());
    curl_easy_setopt(handle, CURLOPT_USE_SSL, static_cast<long>(CURLUSESSL_ALL));
    // The printer only accepts a data connection that resumes the TLS session of the control connection.
    // Curl does that by itself from its session cache, so the cache must stay on. Not checked on a real printer.
    curl_easy_setopt(handle, CURLOPT_SSL_SESSIONID_CACHE, 1L);
    curl_easy_setopt(handle, CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2 | CURL_SSLVERSION_MAX_TLSv1_2));
    const std::string bundle = resources_dir() + "/cert/printer.cer";
    curl_easy_setopt(handle, CURLOPT_CAINFO, bundle.c_str());
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 1L);
    // Curl ignores the certificate's name when it also lists an IP. Our own check in prepare_tls always compares it.
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(handle, CURLOPT_SSL_CTX_FUNCTION, prepare_tls);
    curl_easy_setopt(handle, CURLOPT_SSL_CTX_DATA, &transfer);
    curl_easy_setopt(handle, CURLOPT_FTP_USE_EPSV, 0L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, CONNECT_TIMEOUT_SECONDS);
    curl_easy_setopt(handle, CURLOPT_FTP_RESPONSE_TIMEOUT, REPLY_TIMEOUT_SECONDS);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, STALL_SPEED);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, STALL_SECONDS);
    curl_easy_setopt(handle, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(handle, CURLOPT_INFILESIZE_LARGE, transfer.size);
    curl_easy_setopt(handle, CURLOPT_READFUNCTION, read_file);
    curl_easy_setopt(handle, CURLOPT_READDATA, &transfer);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, ignore_data);
    curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &transfer);

    const CURLcode code = curl_easy_perform(handle);
    if (code == CURLE_OK)
        return Result::success();
    if (code == CURLE_ABORTED_BY_CALLBACK)
        return Result::failure("The upload was cancelled.");

    long       reply = 0;
    curl_off_t sent  = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &reply);
    curl_easy_getinfo(handle, CURLINFO_SIZE_UPLOAD_T, &sent);
    BOOST_LOG_TRIVIAL(warning) << "Fleet: Bambu upload ended with curl " << code << ", FTP " << reply << ", " << sent << " of "
                               << transfer.size << " bytes sent";

    // The printer sometimes complains about how the data connection was closed although it has every byte.
    if (sent == transfer.size && remote_size(handle) == transfer.size)
        return Result::success();
    return Result::failure(describe_failure(code, reply, transfer.identity));
}

} // namespace Slic3r::Fleet
