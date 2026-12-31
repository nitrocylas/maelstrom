#include "FilamentCatalogue.hpp"

#include "FilamentMatcher.hpp"
#include "FleetTypes.hpp"
#include "SpoolShelf.hpp"

#include <algorithm>
#include <array>
#include <ios>
#include <utility>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r::Fleet {

using nlohmann::json;

namespace {

// Sparkles, wood and the like look nothing like the plain colour they are listed with.
constexpr std::array<const char*, 10> SPECIAL = {"Silk", "Sparkle", "Metal", "Marble", "Glow", "Galaxy", "Wood", "Translucent", "Support", "Aero"};

bool is_special(const std::string& line)
{
    return std::any_of(SPECIAL.begin(), SPECIAL.end(), [&line](const char* word) { return boost::icontains(line, word); });
}

// "PLA Basic" is PLA, "PLA-CF" isn't.
std::string material_of(const std::string& line) { return line.substr(0, line.find(' ')); }

} // namespace

bool FilamentCatalogue::load(const std::string& path, std::string& error)
{
    m_products.clear();
    try {
        boost::nowide::ifstream file(path.c_str(), std::ios::binary);
        const json              root = json::parse(file);
        for (const json& entry : root.at("data")) {
            const json& colors = entry.at("fila_color");
            if (colors.size() != 1)
                continue;
            FilamentProduct product;
            product.line  = entry.at("fila_type").get<std::string>();
            product.name  = entry.at("fila_color_name").value("en", std::string());
            product.code  = entry.at("fila_color_code").get<std::string>();
            product.color = normalize_color(colors.at(0).get<std::string>());
            if (!product.color.empty() && !product.name.empty() && !is_special(product.line))
                m_products.push_back(std::move(product));
        }
        return true;
    } catch (const std::exception& ex) {
        m_products.clear();
        error = ex.what();
        return false;
    }
}

std::vector<FilamentProduct> FilamentCatalogue::closest(const std::string& color, const std::string& material, std::size_t most) const
{
    std::vector<std::pair<double, const FilamentProduct*>> close_by;
    for (const FilamentProduct& product : m_products) {
        if (!boost::iequals(material_of(product.line), material))
            continue;
        const double distance = color_distance(product.color, color);
        if (closeness(distance) != Closeness::None)
            close_by.emplace_back(distance, &product);
    }
    std::stable_sort(close_by.begin(), close_by.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<FilamentProduct> found;
    for (const auto& [distance, product] : close_by)
        if (found.size() < most)
            found.push_back(*product);
    return found;
}

} // namespace Slic3r::Fleet
