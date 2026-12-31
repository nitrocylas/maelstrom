#pragma once

#include <nlohmann/json_fwd.hpp>

#include <string>
#include <vector>

namespace Slic3r::Fleet {

// One spool he owns.
struct Spool
{
    std::string id; // made by the shelf, never changes
    std::string brand;
    std::string material; // "PLA"
    std::string name;     // "Hyper PLA, cherry", may be empty
    std::string color;    // "#RRGGBB"
    double      full_grams = 1000;
    double      left_grams = 1000;
    double      reel_grams = 0; // the empty reel, so a weighed spool can be turned into what is left. 0 = not known
    double      price      = 0; // for the whole spool. 0 = not known
    bool        opened     = false;
    std::string spot;    // its place on the shelf, "B7". Kept while it is in a printer, that is where it goes back to
    std::string printer; // the id of the printer it is in, empty when it is in none
    int         unit  = -1;
    int         index = -1;
};

struct ShelfSize
{
    int rows    = 3; // A, B, C
    int columns = 15;
};

struct SpoolUse
{
    std::string spool;
    double      grams = 0;
};

struct CloseSpool
{
    std::string spool;
    double      distance = 0; // see color_distance()
};

// How good the best spool he has is for a colour. The same limits as when a printer's slots are matched.
enum class Closeness { Same, Shade, None };
Closeness closeness(double distance);
const char* to_key(Closeness closeness);

// "B7" for row 1, column 6, both counted from 0.
std::string spot_name(int row, int column);
bool        is_spot_on(const std::string& spot, const ShelfSize& size);

// All his filament and where it is, in one file. He types this in by hand, so losing it would hurt: the last file
// that could be read stays next to it as a copy. A second window uses the same file, so every change reads it again.
class SpoolShelf
{
public:
    static constexpr int MAX_ROWS    = 26;
    static constexpr int MAX_COLUMNS = 40;

    explicit SpoolShelf(std::string path) : m_path(std::move(path)) {}

    // A missing file is an empty shelf. A damaged one is put aside and the copy takes over, `error` says so.
    bool load(std::string& error);

    const std::vector<Spool>& spools() const { return m_spools; }
    const ShelfSize&          size() const { return m_size; }
    const Spool*              find(const std::string& id) const;
    const Spool*              in_slot(const std::string& printer, int unit, int index) const;
    // The nearest colours of that material first. An empty spool is no help, so it is left out.
    std::vector<CloseSpool>   closest(const std::string& color, const std::string& material, std::size_t most) const;

    // Adds it when it has no id yet. Two spools can't share a spot. A slot only holds one spool too, the one that was
    // there goes back to its spot by itself.
    bool put(Spool spool, std::string& error);
    bool remove(const std::string& id, std::string& error);
    bool resize(const ShelfSize& size, std::string& error);
    // After a print. Spools that are gone by now are skipped.
    bool use(const std::vector<SpoolUse>& used, std::string& error);

private:
    bool read(std::string& error);
    bool save(std::string& error);

    std::string        m_path;
    std::vector<Spool> m_spools;
    ShelfSize          m_size;
};

nlohmann::json to_json(const Spool& spool);
// Fields that are missing keep what `spool` has. Throws when one is of the wrong kind.
Spool spool_from_json(const nlohmann::json& entry, Spool spool = {});

} // namespace Slic3r::Fleet
