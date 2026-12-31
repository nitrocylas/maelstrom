#include "PrinterErrors.hpp"

#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <exception>
#include <iterator>
#include <map>
#include <mutex>
#include <utility>

#include <boost/algorithm/string/replace.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r::Fleet {

namespace {

using ErrorTexts = std::map<std::string, std::string>;

constexpr const char* SLOT_PLACE = "{slot}";

const char* file_for(LinkKind kind)
{
    switch (kind) {
    case LinkKind::Creality: return "creality.json";
    case LinkKind::Flashforge: return "flashforge.json";
    case LinkKind::Bambu: return "bambu.json";
    case LinkKind::Moonraker: // sends its errors as text
    case LinkKind::SendOnly: break;
    }
    return nullptr;
}

ErrorTexts read_texts(const std::string& path)
{
    try {
        boost::nowide::ifstream file(path.c_str(), std::ios::binary);
        if (file)
            return nlohmann::json::parse(file).get<ErrorTexts>();
        BOOST_LOG_TRIVIAL(warning) << "Fleet: the printer error texts are missing: " << path;
    } catch (const std::exception& error) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: the printer error texts can't be read: " << path << ": " << error.what();
    }
    return {};
}

// Bambu's texts say "the AMS", also with several of them connected. For 0700 to 0703 the second byte is the unit.
// Left alone: HT units and the spool holders, and 803x, which is about the hotends in the rack.
std::string name_bambu_ams(const std::string& code, std::string text)
{
    constexpr const char* AMS_FAULTS[] = {"8003", "8004", "8005", "8006", "8007", "8010", "8011", "8013", "8028", "C008"};
    if (text.empty() || code.size() != 8 || code.compare(0, 3, "070") != 0 || code[3] < '0' || code[3] > '3')
        return text;
    if (std::find(std::begin(AMS_FAULTS), std::end(AMS_FAULTS), code.substr(4)) == std::end(AMS_FAULTS))
        return text;
    return std::string("AMS ") + static_cast<char>('A' + (code[3] - '0')) + ": " + text;
}

// Every printer has its own thread, and each status with an error in it asks again.
std::string find_text(const std::string& path, const std::string& code)
{
    static std::mutex                        s_mutex;
    static std::map<std::string, ErrorTexts> s_files;

    std::lock_guard<std::mutex> lock(s_mutex);
    auto file = s_files.find(path);
    if (file == s_files.end())
        file = s_files.emplace(path, read_texts(path)).first;
    const auto text = file->second.find(code);
    return text == file->second.end() ? std::string() : text->second;
}

} // namespace

std::string explain_printer_error(LinkKind kind, const std::string& code, const std::string& slot)
{
    const char* file = file_for(kind);
    if (file == nullptr || code.empty())
        return {};
    std::string text = find_text(resources_dir() + "/fleet/printer_errors/" + file, code);
    boost::replace_all(text, SLOT_PLACE, slot.empty() ? "the CFS" : "slot " + slot);
    return kind == LinkKind::Bambu ? name_bambu_ams(code, std::move(text)) : text;
}

void set_printer_error(PrinterStatus& status, LinkKind kind, const std::string& code, const std::string& slot)
{
    status.error_code = code;
    status.error_text = explain_printer_error(kind, code, slot);
    status.error_slot = slot;
}

std::string describe_printer_error(const PrinterStatus& status)
{
    if (!status.error_text.empty())
        return status.error_text;
    return "The printer reports " + (status.error_code.empty() ? "an error" : "error " + status.error_code) + ". Check its screen.";
}

} // namespace Slic3r::Fleet
