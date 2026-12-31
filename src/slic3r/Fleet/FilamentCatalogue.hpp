#pragma once

#include <string>
#include <vector>

namespace Slic3r::Fleet {

// A filament that can be bought.
struct FilamentProduct
{
    std::string line;  // "PLA Basic"
    std::string name;  // "Pumpkin Orange"
    std::string code;  // what to order it by, "10301"
    std::string color; // "#RRGGBB"
};

// Says what to buy when nothing he owns comes near a colour. Reads the list of Bambu's colours that comes with the
// profiles, the only maker that publishes one. The others have no such list, so for those he gets the colour itself.
class FilamentCatalogue
{
public:
    // Only one colour per product: with a gradient there is no telling which part of it ends up where.
    bool load(const std::string& path, std::string& error);

    // Plain filament only, unless `material` itself asks for something like "PLA-CF". Empty when nothing is near.
    std::vector<FilamentProduct> closest(const std::string& color, const std::string& material, std::size_t most) const;

private:
    std::vector<FilamentProduct> m_products;
};

} // namespace Slic3r::Fleet
