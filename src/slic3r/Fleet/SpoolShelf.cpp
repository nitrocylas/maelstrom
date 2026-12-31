#include "SpoolShelf.hpp"

#include "FilamentMatcher.hpp"
#include "FleetTypes.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ios>
#include <stdexcept>
#include <system_error>
#include <utility>

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

namespace fs = boost::filesystem;

namespace Slic3r::Fleet {

using nlohmann::json;

namespace {

constexpr int         FILE_VERSION   = 1;
constexpr double      MAX_GRAMS      = 20000; // bigger than any spool that is sold, so it is a typo
constexpr double      SAME_COLOR     = 5;     // two spools of the same product differ this much
constexpr double      SHADE          = 15;    // see color_distance()
constexpr const char* COPY_SUFFIX    = ".bak";
constexpr const char* DAMAGED_SUFFIX = ".damaged";

bool read_file(const std::string& path, std::vector<Spool>& spools, ShelfSize& size)
{
    try {
        boost::nowide::ifstream file(path.c_str(), std::ios::binary);
        const json              root = json::parse(file);
        if (root.at("version").get<int>() > FILE_VERSION)
            throw std::runtime_error("written by a newer version");
        std::vector<Spool> found;
        for (const json& entry : root.at("spools"))
            found.push_back(spool_from_json(entry));
        size.rows    = std::clamp(root.at("rows").get<int>(), 1, SpoolShelf::MAX_ROWS);
        size.columns = std::clamp(root.at("columns").get<int>(), 1, SpoolShelf::MAX_COLUMNS);
        spools       = std::move(found);
        return true;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: " << path << ": " << ex.what();
        return false;
    }
}

std::string describe(const Spool& spool) { return spool.name.empty() ? spool.material + " " + spool.color : spool.name; }

// Empty when it can be kept.
std::string problem_with(const Spool& spool, const ShelfSize& size)
{
    const auto is_weight = [](double grams) { return std::isfinite(grams) && grams >= 0 && grams <= MAX_GRAMS; };
    if (spool.material.empty())
        return "Say what material it is.";
    if (spool.color.empty())
        return "Pick its colour.";
    if (!is_weight(spool.full_grams) || spool.full_grams <= 0 || !is_weight(spool.left_grams) || !is_weight(spool.reel_grams))
        return "That weight can't be right.";
    if (!std::isfinite(spool.price) || spool.price < 0)
        return "That price can't be right.";
    if (!spool.spot.empty() && !is_spot_on(spool.spot, size))
        return "The shelf has no spot " + spool.spot + ".";
    return {};
}

} // namespace

Closeness closeness(double distance)
{
    return distance <= SAME_COLOR ? Closeness::Same : distance < SHADE ? Closeness::Shade : Closeness::None;
}

const char* to_key(Closeness closeness)
{
    switch (closeness) {
    case Closeness::Same: return "same";
    case Closeness::Shade: return "shade";
    case Closeness::None: break;
    }
    return "none";
}

std::string spot_name(int row, int column) { return std::string(1, char('A' + row)) + std::to_string(column + 1); }

bool is_spot_on(const std::string& spot, const ShelfSize& size)
{
    if (spot.size() < 2 || spot.size() > 3)
        return false;
    const int row = spot[0] - 'A', column = std::atoi(spot.c_str() + 1) - 1;
    // Compared as text as well, so "B07" and "B7x" don't become second names for one spot.
    return row >= 0 && row < size.rows && column >= 0 && column < size.columns && spot_name(row, column) == spot;
}

json to_json(const Spool& spool)
{
    return json{{"id", spool.id},           {"brand", spool.brand},           {"material", spool.material},     {"name", spool.name},
                {"color", spool.color},     {"full_grams", spool.full_grams}, {"left_grams", spool.left_grams}, {"reel_grams", spool.reel_grams},
                {"price", spool.price},     {"opened", spool.opened},         {"spot", spool.spot},             {"printer", spool.printer},
                {"unit", spool.unit},       {"index", spool.index}};
}

Spool spool_from_json(const json& entry, Spool spool)
{
    spool.id         = entry.value("id", spool.id);
    spool.brand      = entry.value("brand", spool.brand);
    spool.material   = entry.value("material", spool.material);
    spool.name       = entry.value("name", spool.name);
    spool.color      = normalize_color(entry.value("color", spool.color));
    spool.full_grams = entry.value("full_grams", spool.full_grams);
    spool.left_grams = entry.value("left_grams", spool.left_grams);
    spool.reel_grams = entry.value("reel_grams", spool.reel_grams);
    spool.price      = entry.value("price", spool.price);
    spool.opened     = entry.value("opened", spool.opened);
    spool.spot       = entry.value("spot", spool.spot);
    spool.printer    = entry.value("printer", spool.printer);
    spool.unit       = entry.value("unit", spool.unit);
    spool.index      = entry.value("index", spool.index);
    return spool;
}

bool SpoolShelf::load(std::string& error)
{
    boost::system::error_code ec;
    if (!read(error))
        return false;
    // exists() reports a missing file as an error too, and before the first spool there is none.
    if (!fs::exists(m_path, ec))
        return true;
    fs::copy_file(m_path, m_path + COPY_SUFFIX, fs::copy_options::overwrite_existing, ec);
    if (ec)
        BOOST_LOG_TRIVIAL(warning) << "Fleet: no copy of the spools could be made: " << ec.message();
    return true;
}

bool SpoolShelf::read(std::string& error)
{
    boost::system::error_code ec;
    if (fs::status(m_path, ec).type() == fs::file_not_found) {
        m_spools.clear();
        m_size = {};
        return true;
    }
    if (read_file(m_path, m_spools, m_size))
        return true;

    if (const std::error_code failed = rename_file(m_path, m_path + DAMAGED_SUFFIX)) {
        error = "Your spools couldn't be read. Close other programs that use this file, then try again: " + m_path;
        return false;
    }
    m_spools.clear();
    m_size = {};
    if (!read_file(m_path + COPY_SUFFIX, m_spools, m_size)) {
        error = "Your spool list was damaged and starts empty now. The old file is " + m_path + DAMAGED_SUFFIX;
        return false;
    }
    error = "Your spool list was damaged. This is the copy from the last start, so check what changed since.";
    std::string ignored;
    save(ignored); // or the next change would find no file and start empty
    return false;
}

bool SpoolShelf::save(std::string& error)
{
    json root{{"version", FILE_VERSION}, {"rows", m_size.rows}, {"columns", m_size.columns}, {"spools", json::array()}};
    for (const Spool& spool : m_spools)
        root["spools"].push_back(to_json(spool));
    boost::system::error_code ignored;
    fs::create_directories(fs::path(m_path).parent_path(), ignored); // if this fails, so does the write
    const std::error_code failed = write_file_atomically(m_path, root.dump(1, ' ', false, json::error_handler_t::replace), true);
    if (!failed)
        return true;
    BOOST_LOG_TRIVIAL(error) << "Fleet: cannot write " << m_path << ": " << failed.message();
    error = "Your spools couldn't be saved. Check that the disk isn't full: " + m_path;
    return false;
}

const Spool* SpoolShelf::find(const std::string& id) const
{
    const auto found = std::find_if(m_spools.begin(), m_spools.end(), [&id](const Spool& spool) { return spool.id == id; });
    return found == m_spools.end() ? nullptr : &*found;
}

const Spool* SpoolShelf::in_slot(const std::string& printer, int unit, int index) const
{
    const auto found = std::find_if(m_spools.begin(), m_spools.end(), [&](const Spool& spool) {
        return !spool.printer.empty() && spool.printer == printer && spool.unit == unit && spool.index == index;
    });
    return found == m_spools.end() ? nullptr : &*found;
}

std::vector<CloseSpool> SpoolShelf::closest(const std::string& color, const std::string& material, std::size_t most) const
{
    std::vector<CloseSpool> found;
    for (const Spool& spool : m_spools)
        if (spool.left_grams > 0 && (material.empty() || same_material(spool.material, material)))
            found.push_back({spool.id, color_distance(spool.color, color)});
    std::stable_sort(found.begin(), found.end(), [](const CloseSpool& a, const CloseSpool& b) { return a.distance < b.distance; });
    if (found.size() > most)
        found.resize(most);
    return found;
}

bool SpoolShelf::put(Spool spool, std::string& error)
{
    if (!read(error))
        return false;
    spool.color = normalize_color(spool.color);
    if (error = problem_with(spool, m_size); !error.empty())
        return false;
    if (!spool.id.empty() && find(spool.id) == nullptr) {
        error = "That spool is no longer in the list.";
        return false;
    }
    if (!spool.spot.empty())
        for (const Spool& other : m_spools)
            if (other.spot == spool.spot && other.id != spool.id) {
                error = spool.spot + " is already the place of " + describe(other) + ".";
                return false;
            }

    const std::vector<Spool> before = m_spools;
    if (spool.id.empty())
        spool.id = boost::uuids::to_string(boost::uuids::random_generator()());
    if (spool.printer.empty())
        spool.unit = spool.index = -1;
    else {
        spool.opened = true;
        for (Spool& other : m_spools)
            if (other.id != spool.id && other.printer == spool.printer && other.unit == spool.unit && other.index == spool.index) {
                other.printer.clear();
                other.unit = other.index = -1;
            }
    }
    const auto known = std::find_if(m_spools.begin(), m_spools.end(), [&spool](const Spool& other) { return other.id == spool.id; });
    if (known == m_spools.end())
        m_spools.push_back(std::move(spool));
    else
        *known = std::move(spool);
    if (save(error))
        return true;
    m_spools = before;
    return false;
}

bool SpoolShelf::remove(const std::string& id, std::string& error)
{
    if (!read(error))
        return false;
    const std::vector<Spool> before = m_spools;
    m_spools.erase(std::remove_if(m_spools.begin(), m_spools.end(), [&id](const Spool& spool) { return spool.id == id; }), m_spools.end());
    if (m_spools.size() == before.size() || save(error))
        return true;
    m_spools = before;
    return false;
}

bool SpoolShelf::resize(const ShelfSize& size, std::string& error)
{
    if (!read(error))
        return false;
    if (size.rows < 1 || size.rows > MAX_ROWS || size.columns < 1 || size.columns > MAX_COLUMNS) {
        error = "A shelf can have up to " + std::to_string(MAX_ROWS) + " rows of " + std::to_string(MAX_COLUMNS) + " spots.";
        return false;
    }
    for (const Spool& spool : m_spools)
        if (!spool.spot.empty() && !is_spot_on(spool.spot, size)) {
            error = describe(spool) + " is in " + spool.spot + ", which that shelf doesn't have. Move it first.";
            return false;
        }
    const ShelfSize before = std::exchange(m_size, size);
    if (save(error))
        return true;
    m_size = before;
    return false;
}

bool SpoolShelf::use(const std::vector<SpoolUse>& used, std::string& error)
{
    if (!read(error))
        return false;
    const std::vector<Spool> before  = m_spools;
    bool                     changed = false;
    for (const SpoolUse& use : used)
        for (Spool& spool : m_spools)
            if (spool.id == use.spool && std::isfinite(use.grams) && use.grams > 0) {
                spool.left_grams = std::max(0., spool.left_grams - use.grams);
                spool.opened     = true;
                changed          = true;
            }
    if (!changed || save(error))
        return true;
    m_spools = before;
    return false;
}

} // namespace Slic3r::Fleet
