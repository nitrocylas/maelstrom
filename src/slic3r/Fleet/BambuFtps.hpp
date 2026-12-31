#pragma once

#include "PrinterLink.hpp"

#include <cstdint>
#include <functional>
#include <string>

struct ssl_ctx_st; // OpenSSL's SSL_CTX, kept out of here so the header stays light

namespace Slic3r::Fleet {

// Who answered, according to its certificate. A Bambu printer carries a certificate signed by
// Bambu with its serial number as the name, so it can be checked even though we connect by IP.
struct BambuIdentity
{
    std::string expected_serial;
    std::string presented_serial; // empty until a certificate was seen
    std::string chain_error;      // set when Bambu didn't sign it

    // What to tell the user, empty when the certificate is fine or never arrived.
    std::string problem() const;
};

// Loads Bambu's certificates and checks the serial on every full handshake. Used for status, upload and
// camera alike. The identity has to outlive the context.
bool require_bambu_identity(ssl_ctx_st* context, BambuIdentity& identity);

struct BambuUpload
{
    std::string address;     // numeric IP
    std::string serial;
    std::string access_code;
    std::string file_path;
    std::string remote_name; // ends up in the root of the SD card or USB stick
};

// Returns only when the printer has the whole file: starting a print from a file that is still being
// written fails with a storage error.
Result upload_to_bambu(const BambuUpload& upload, const PrinterLink::Progress& progress, const std::function<bool()>& should_stop);

// Where this printer keeps its files, "SD card" or "USB stick". The start of the serial tells the model.
std::string bambu_storage(const std::string& serial);

// The answer to a failed transfer, worked out from the last FTP reply code. 0 = no reply.
std::string ftp_reply_problem(long reply_code, const std::string& storage);

// Bambu only lists files with this ending as printable.
std::string bambu_file_name(const std::string& name);

} // namespace Slic3r::Fleet
