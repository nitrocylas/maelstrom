#include "FleetStore.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <ios>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/FlushToDisk.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/format.hpp"
#include "slic3r/GUI/I18N.hpp"

namespace fs = boost::filesystem;

namespace Slic3r::Fleet {

using nlohmann::json;

namespace {

constexpr int            FILE_VERSION   = 1;
constexpr std::uintmax_t MAX_FILE_BYTES = 1024 * 1024; // a few hundred bytes per printer, so anything near this isn't ours

std::string new_id() { return boost::uuids::to_string(boost::uuids::random_generator()()); }

json record_to_file_json(const PrinterRecord& record)
{
    json entry = to_public_json(record);
    entry.erase("has_code");
    entry["access_code"] = record.access_code;
    return entry;
}

// Throws on anything unexpected, load() turns that into one message.
PrinterRecord record_from_file_json(const json& entry)
{
    const std::optional<LinkKind> kind = link_kind_from_key(entry.at("kind").get<std::string>());
    if (!kind)
        throw std::runtime_error("unknown printer kind");

    PrinterRecord record;
    record.id             = entry.value("id", std::string());
    record.name           = entry.value("name", std::string());
    record.kind           = *kind;
    record.host           = entry.at("host").get<std::string>();
    record.serial         = entry.value("serial", std::string());
    record.access_code    = entry.value("access_code", std::string());
    record.host_type      = entry.value("host_type", std::string());
    record.printer_preset = entry.value("printer_preset", std::string());
    record.process_preset = entry.value("process_preset", std::string());
    return record;
}

// Also waits for the disk, see FlushToDisk.hpp. That is why this isn't write_file_atomically().
bool write_through(const std::string& path, const std::string& text)
{
    FILE* file = boost::nowide::fopen(path.c_str(), "wb");
    if (file == nullptr)
        return false;
    const bool written = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    return std::fclose(file) == 0 && written && flush_to_disk(path);
}

// A new host alone doesn't count: that is mostly the same printer with a new DHCP address.
bool is_other_printer(const PrinterRecord& before, const PrinterRecord& after)
{
    if (before.kind != after.kind)
        return true;
    const bool code_goes_with_serial = after.kind == LinkKind::Flashforge || after.kind == LinkKind::Bambu;
    return code_goes_with_serial && !before.serial.empty() && before.serial != after.serial;
}

} // namespace

FleetStore::FleetStore(std::string path) : m_path(std::move(path)) {}

bool FleetStore::load(std::string& error)
{
    m_printers.clear();
    m_load_failed = false;

    boost::system::error_code ec;
    const fs::file_type       type = fs::status(fs::path(m_path), ec).type();
    if (type == fs::file_not_found)
        return true;

    try {
        if (type != fs::regular_file || fs::file_size(fs::path(m_path)) > MAX_FILE_BYTES)
            throw std::runtime_error("not readable or far too big");

        boost::nowide::ifstream file(m_path.c_str(), std::ios::binary);
        if (!file)
            throw std::runtime_error("cannot be opened");
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};

        const json root = json::parse(text);
        if (root.value("version", FILE_VERSION) > FILE_VERSION)
            throw std::runtime_error("written by a newer version");

        std::vector<PrinterRecord> printers;
        std::set<std::string>      ids;
        for (const json& entry : root.at("printers")) {
            PrinterRecord record = record_from_file_json(entry);
            // Copying an entry by hand is an easy way to add a printer, and leaves two with one id.
            if (record.id.empty() || !ids.insert(record.id).second) {
                record.id = new_id();
                ids.insert(record.id);
            }
            printers.push_back(std::move(record));
        }
        m_printers = std::move(printers);
        return true;
    } catch (const json::exception& ex) {
        // Only the number: the text of a parse error quotes the file, and that can be an access code.
        BOOST_LOG_TRIVIAL(error) << "Fleet: " << m_path << " is not valid, json error " << ex.id;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: " << m_path << ": " << ex.what();
    }

    m_load_failed = true;
    error = Slic3r::format(_u8L("The saved printer list could not be read, so no printers are connected. "
                                "It was left as it is. Fix or delete this file, then restart: %1%"),
                           m_path);
    return false;
}

bool FleetStore::save(std::string& error) const
{
    const fs::path            target(m_path);
    boost::system::error_code ec;
    if (m_load_failed && fs::exists(target, ec)) {
        error = Slic3r::format(_u8L("The saved printer list is damaged and won't be overwritten. Fix or delete this file, then restart: %1%"),
                               m_path);
        return false;
    }

    json root;
    root["version"]  = FILE_VERSION;
    root["printers"] = json::array();
    for (const PrinterRecord& record : m_printers)
        root["printers"].push_back(record_to_file_json(record));
    const std::string text = root.dump(2, ' ', false, json::error_handler_t::replace);

    if (target.has_parent_path())
        fs::create_directories(target.parent_path(), ec); // if this fails, so does the write below

    const std::string temporary = m_path + ".tmp";
    if (write_through(temporary, text)) {
        const std::error_code renamed = rename_file(temporary, m_path);
        if (!renamed)
            return true;
        BOOST_LOG_TRIVIAL(error) << "Fleet: cannot replace " << m_path << ": " << renamed.message();
    } else {
        BOOST_LOG_TRIVIAL(error) << "Fleet: cannot write " << temporary;
    }
    boost::nowide::remove(temporary.c_str()); // it holds access codes
    error = Slic3r::format(_u8L("The printer list could not be saved to %1%. Check that the disk isn't full and the file isn't read-only."),
                           m_path);
    return false;
}

const PrinterRecord* FleetStore::find(const std::string& id) const
{
    const auto it = std::find_if(m_printers.begin(), m_printers.end(), [&id](const PrinterRecord& record) { return record.id == id; });
    return it == m_printers.end() ? nullptr : &*it;
}

std::string FleetStore::add(PrinterRecord record)
{
    record.id = new_id();
    m_printers.push_back(std::move(record));
    return m_printers.back().id;
}

bool FleetStore::update(const PrinterRecord& record, bool clear_code)
{
    const auto it = std::find_if(m_printers.begin(), m_printers.end(), [&record](const PrinterRecord& saved) { return saved.id == record.id; });
    if (it == m_printers.end())
        return false;
    // The page never gets the code back, so an unchanged one arrives empty.
    const std::string saved_code = clear_code || is_other_printer(*it, record) ? std::string() : it->access_code;
    *it = record;
    if (it->access_code.empty())
        it->access_code = saved_code;
    return true;
}

bool FleetStore::remove(const std::string& id)
{
    const auto it = std::find_if(m_printers.begin(), m_printers.end(), [&id](const PrinterRecord& record) { return record.id == id; });
    if (it == m_printers.end())
        return false;
    m_printers.erase(it);
    return true;
}

} // namespace Slic3r::Fleet
