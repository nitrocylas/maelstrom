#include "FilamentMatcher.hpp"
#include "NozzleSides.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/FlushVolPredictor.hpp"

namespace Slic3r::Fleet {

namespace {

// Tried on the colours of his covers and the spools in both K2s. Orange and pink spools in another shade stay
// under 10, royal blue on navy is 14, purple on navy 17.
constexpr double UNCERTAIN_COLOR_DISTANCE = 15.0;
// Orange on yellow. Beyond that it would be printed in a colour nobody asked for.
constexpr double OTHER_COLOR_DISTANCE = 45.0;
// For a colour the printer doesn't report: worse than any decent match, better than a clearly wrong one.
constexpr double UNKNOWN_COLOR_DISTANCE = 40.0;
// A pair he agreed to wins from other shades, but not from a spool that is nearly the exact colour.
constexpr double AGREED_COLOR_DISTANCE = 5.0;
// He printed red with the blue spool once. Fine when blue is all there is, but a red spool still goes first.
constexpr double AGREED_OTHER_COLOR_DISTANCE = 14.0;
constexpr double OLDER_CHOICE_COST           = 0.1;

// Lab chroma. Below the first a colour passes for white, grey or black, above the second it is clearly coloured.
constexpr double GREY_CHROMA = 12.0, COLORED_CHROMA = 30.0;
// Lab lightness. Below the first everything looks black.
constexpr double DARK_LIGHTNESS = 10.0, BRIGHT_LIGHTNESS = 40.0;
// Degrees on the colour wheel. Yellow to orange is 40, blue to teal 80.
constexpr double SAME_HUE = 50.0, OTHER_HUE = 110.0;
constexpr double GREY_OR_COLORED_COST = 40.0, HUE_COST = 40.0;

// 0 at `from`, 1 at `to` and straight in between.
double ramp(double value, double from, double to) { return std::clamp((value - from) / (to - from), 0.0, 1.0); }

// Each step outweighs everything below it added up, so the search first matches as many
// filaments as it can, then avoids external spools, and only then looks at colour.
constexpr double SLOT_ORDER_COST     = 1e-4; // identical spools: take the first one, every time
constexpr double EXTERNAL_COST       = 1e4;
constexpr double SHARED_SLOT_COST    = 1e5; // two colours from one spool come out the same, so any free one goes first
constexpr double UNMATCHED_COST      = 1e7;
constexpr double WRONG_SLOT_COST     = 1e9;

// Printers give a percentage and not the size of the spool. 1 kg is by far the most common one.
constexpr double FULL_SPOOL_GRAMS = 1000.0;
// The percentage is rough, and the last turns on a spool often don't feed.
constexpr double RUN_OUT_MARGIN = 1.1;

std::vector<std::string> tokens_of(const std::string& material)
{
    std::vector<std::string> tokens(1);
    for (const unsigned char c : material) {
        if (std::isalnum(c))
            tokens.back() += static_cast<char>(std::toupper(c));
        else if (!tokens.back().empty())
            tokens.emplace_back();
    }
    if (tokens.back().empty())
        tokens.pop_back();
    return tokens;
}

bool is_base_polymer(const std::string& token)
{
    static const std::set<std::string> POLYMERS = {
        "PLA", "PETG", "PET",  "PCTG", "ABS", "ASA", "TPU", "TPE", "PEBA", "PC",  "PA",  "PA6",  "PA11", "PA12", "PA66", "PAHT",
        "PPA", "PPS",  "PP",   "PE",   "PEI", "PEEK", "PEKK", "PVA", "PVB", "BVOH", "HIPS", "EVA", "PHA",  "SBS",  "PCL",  "POM",
    };
    return POLYMERS.count(token) != 0;
}

// "HYPERPLA" -> "PLA", "TPU95A" -> "TPU". Empty when there is no polymer in it.
std::string polymer_in(std::string token)
{
    if (is_base_polymer(token))
        return token;
    if (token == "NYLON")
        return "PA";
    // Every shore hardness prints from the same kind of profile.
    if (token.compare(0, 3, "TPU") == 0)
        return "TPU";
    for (const std::string prefix : {"HYPER", "ULTRA", "RAPID"})
        if (token.compare(0, prefix.size(), prefix) == 0 && is_base_polymer(token.substr(prefix.size())))
            return token.substr(prefix.size());
    for (const std::string suffix : {"PLUS", "PRO"})
        if (token.size() > suffix.size() && token.compare(token.size() - suffix.size(), suffix.size(), suffix) == 0 &&
            is_base_polymer(token.substr(0, token.size() - suffix.size())))
            return token.substr(0, token.size() - suffix.size());
    return {};
}

// Takes a fibre mark off the end of a token: "CF10" -> "CF" and leaves "", "PA6CF" -> "CF" and leaves "PA6".
std::string take_fibre(std::string& token)
{
    const std::size_t end = token.find_last_not_of("0123456789");
    if (end == std::string::npos || end == 0)
        return {};
    const std::string mark = token.substr(end - 1, 2);
    if (mark != "CF" && mark != "GF")
        return {};
    const std::string rest = token.substr(0, end - 1);
    if (!rest.empty() && polymer_in(rest).empty())
        return {};
    token = rest;
    return mark;
}

// What has to be equal for the G-code to be safe to run: the polymer, plus what changes how
// it must be printed. Fibre needs a hardened nozzle and a support material doesn't hold a part
// together, so "PLA-CF" and "PLA-S" are not PLA. "Silk", "Hyper", "Basic" or "+" are only names.
std::string material_family(const std::string& material)
{
    const std::vector<std::string> tokens = tokens_of(material);
    std::set<std::string>          polymers; // sorted, so PC-ABS and ABS/PC are the same blend
    std::set<std::string>          traits;
    bool                           silk          = false;
    bool                           after_polymer = false;

    for (std::string token : tokens) {
        if (token == "SUPPORT" || token == "BREAKAWAY" || (token == "S" && after_polymer)) {
            traits.insert("SUPPORT");
        } else if (token == "AERO" || token == "LW" || token == "FOAM") {
            traits.insert("AERO");
        } else if (token == "SILK") {
            silk = true;
        } else {
            if (const std::string fibre = take_fibre(token); !fibre.empty())
                traits.insert(fibre);
            if (const std::string polymer = polymer_in(token); !polymer.empty()) {
                polymers.insert(polymer);
                after_polymer = true;
                continue;
            }
        }
        after_polymer = false;
    }

    // Some profiles say just "SILK", which is always PLA.
    if (polymers.empty() && silk)
        polymers.insert("PLA");

    std::string family;
    const auto  append = [&family](const std::string& part) { family += (family.empty() ? "" : "-") + part; };
    if (polymers.empty()) {
        // Nothing we know. It still matches a slot that says exactly the same.
        for (const std::string& token : tokens)
            append(token);
        return family;
    }
    for (const std::string& polymer : polymers)
        append(polymer);
    for (const std::string& trait : traits)
        append(trait);
    return family;
}

const std::string& slot_material(const FilamentSlot& slot) { return slot.material.empty() ? slot.name : slot.material; }

bool parse_color(const std::string& raw, FlushPredict::RGBColor& color)
{
    const std::string normalized = normalize_color(raw);
    if (normalized.empty())
        return false;
    const unsigned long value = std::strtoul(normalized.c_str() + 1, nullptr, 16);
    color = FlushPredict::RGBColor(static_cast<unsigned char>(value >> 16 & 0xFF), static_cast<unsigned char>(value >> 8 & 0xFF),
                                   static_cast<unsigned char>(value & 0xFF));
    return true;
}

double visible_difference(const FlushPredict::RGBColor& a, const FlushPredict::RGBColor& b)
{
    const FlushPredict::LABColor first = FlushPredict::RGB2LAB(a), second = FlushPredict::RGB2LAB(b);
    const double colored_a = ramp(std::hypot(first.a, first.b), GREY_CHROMA, COLORED_CHROMA);
    const double colored_b = ramp(std::hypot(second.a, second.b), GREY_CHROMA, COLORED_CHROMA);
    double       hue       = std::abs(std::atan2(first.b, first.a) - std::atan2(second.b, second.a)) * 180.0 / PI;
    hue                    = std::min(hue, 360.0 - hue);
    const double brightness = ramp((first.l + second.l) / 2.0, DARK_LIGHTNESS, BRIGHT_LIGHTNESS);
    return brightness * (GREY_OR_COLORED_COST * std::abs(colored_a - colored_b) +
                         HUE_COST * ramp(hue, SAME_HUE, OTHER_HUE) * std::min(colored_a, colored_b));
}

// What decides between the slots: how it looks, or that he said it's right.
double pair_distance(const ProjectFilament& filament, const FilamentSlot& slot, const ColorMemory& agreed)
{
    const double distance = color_distance(filament.color, slot.color);
    const int    rank     = agreed.rank(filament.color, slot.color);
    if (rank < 0)
        return distance;
    return std::min(distance, (distance <= OTHER_COLOR_DISTANCE ? AGREED_COLOR_DISTANCE : AGREED_OTHER_COLOR_DISTANCE) + OLDER_CHOICE_COST * rank);
}

// Hungarian algorithm for rows <= columns. Returns the column picked for each row.
std::vector<std::size_t> cheapest_assignment(const std::vector<std::vector<double>>& cost)
{
    const std::size_t rows    = cost.size();
    const std::size_t columns = rows == 0 ? 0 : cost.front().size();

    // Row and column 0 are the algorithm's scratch entries, real ones count from 1.
    std::vector<double>      row_price(rows + 1, 0.0), column_price(columns + 1, 0.0);
    std::vector<std::size_t> row_of(columns + 1, 0), previous(columns + 1, 0);

    for (std::size_t row = 1; row <= rows; ++row) {
        std::vector<double> slack(columns + 1, std::numeric_limits<double>::infinity());
        std::vector<char>   visited(columns + 1, 0);
        std::size_t         column = 0;
        row_of[0]                  = row;
        do {
            visited[column]               = 1;
            const std::size_t current_row = row_of[column];
            std::size_t       next        = 0;
            double            step        = std::numeric_limits<double>::infinity();
            for (std::size_t j = 1; j <= columns; ++j) {
                if (visited[j])
                    continue;
                const double reduced = cost[current_row - 1][j - 1] - row_price[current_row] - column_price[j];
                if (reduced < slack[j]) {
                    slack[j]    = reduced;
                    previous[j] = column;
                }
                if (slack[j] < step) {
                    step = slack[j];
                    next = j;
                }
            }
            for (std::size_t j = 0; j <= columns; ++j) {
                if (visited[j]) {
                    row_price[row_of[j]] += step;
                    column_price[j] -= step;
                } else {
                    slack[j] -= step;
                }
            }
            column = next;
        } while (row_of[column] != 0);

        while (column != 0) {
            const std::size_t from = previous[column];
            row_of[column]         = row_of[from];
            column                 = from;
        }
    }

    std::vector<std::size_t> picked(rows, 0);
    for (std::size_t j = 1; j <= columns; ++j)
        if (row_of[j] != 0)
            picked[row_of[j] - 1] = j - 1;
    return picked;
}

} // namespace

double color_distance(const std::string& a, const std::string& b)
{
    FlushPredict::RGBColor first, second;
    if (!parse_color(a, first) || !parse_color(b, second))
        return UNKNOWN_COLOR_DISTANCE;
    const double distance = FlushPredict::calc_color_distance(first, second) + visible_difference(first, second);
    return std::isfinite(distance) ? distance : UNKNOWN_COLOR_DISTANCE;
}

bool same_material(const std::string& a, const std::string& b)
{
    const std::string family = material_family(a);
    return !family.empty() && family == material_family(b);
}

MatchResult match_filaments(const std::vector<ProjectFilament>& filaments, const std::vector<FilamentSlot>& slots, const ColorMemory& agreed)
{
    MatchResult result;

    std::vector<const FilamentSlot*> loaded;
    for (const FilamentSlot& slot : slots)
        if (slot.loaded)
            loaded.push_back(&slot);

    // One spare "no slot" column per filament, so a filament nothing fits never blocks the others.
    const std::size_t                columns = loaded.size() + filaments.size();
    std::vector<std::vector<double>> cost;
    cost.reserve(filaments.size());
    for (const ProjectFilament& filament : filaments) {
        std::vector<double> row(columns, UNMATCHED_COST);
        for (std::size_t i = 0; i < loaded.size(); ++i) {
            const FilamentSlot& slot = *loaded[i];
            const double        distance = pair_distance(filament, slot, agreed);
            if (can_feed(slot, filament) && same_material(filament.material, slot_material(slot)) && distance <= OTHER_COLOR_DISTANCE)
                row[i] = distance + SLOT_ORDER_COST * static_cast<double>(i) + (slot.external ? EXTERNAL_COST : 0.0);
            else
                row[i] = WRONG_SLOT_COST;
        }
        cost.push_back(std::move(row));
    }

    const std::vector<std::size_t> picked = cheapest_assignment(cost);
    for (std::size_t i = 0; i < filaments.size(); ++i) {
        const std::size_t choice = picked[i];
        if (choice >= loaded.size() || cost[i][choice] >= UNMATCHED_COST) {
            result.unmatched.push_back(filaments[i]);
            continue;
        }
        result.assignments.push_back({filaments[i], *loaded[choice]});
        if (pair_distance(filaments[i], *loaded[choice], agreed) > UNCERTAIN_COLOR_DISTANCE)
            result.loose.push_back(filaments[i].index);
    }
    result.uncertain = !result.loose.empty();
    return result;
}

void give_closest_slots(MatchResult& match, const std::vector<FilamentSlot>& slots)
{
    const auto is_taken = [&match](const FilamentSlot& slot) {
        return std::any_of(match.assignments.begin(), match.assignments.end(),
                           [&slot](const SlotAssignment& a) { return a.slot.unit == slot.unit && a.slot.index == slot.index; });
    };
    while (!match.unmatched.empty()) {
        // One pair at a time, the best one first, so two open colours don't both take what fits only one of them.
        std::size_t         filament = 0;
        const FilamentSlot* closest  = nullptr;
        double              lowest   = std::numeric_limits<double>::infinity();
        for (std::size_t i = 0; i < match.unmatched.size(); ++i)
            for (const FilamentSlot& slot : slots) {
                const ProjectFilament& open = match.unmatched[i];
                if (!slot.loaded || !can_feed(slot, open) || !same_material(open.material, slot_material(slot)))
                    continue;
                const double cost = color_distance(open.color, slot.color) + (slot.external ? EXTERNAL_COST : 0.0) +
                                    (is_taken(slot) ? SHARED_SLOT_COST : 0.0);
                if (cost < lowest) {
                    lowest   = cost;
                    filament = i;
                    closest  = &slot;
                }
            }
        if (closest == nullptr)
            return;
        const ProjectFilament given = match.unmatched[filament];
        match.unmatched.erase(match.unmatched.begin() + std::ptrdiff_t(filament));
        match.assignments.push_back({given, *closest});
        match.loose.push_back(given.index);
        match.guessed.push_back(given.index);
        match.uncertain = true;
    }
}

std::vector<LowSpool> low_spools(const std::vector<SlotAssignment>& assignments, const GramsLeft& known)
{
    // He can put two colours on one slot, and then both eat from the same spool.
    std::map<std::pair<int, int>, double> needed;
    for (const SlotAssignment& assignment : assignments)
        needed[{assignment.slot.unit, assignment.slot.index}] += assignment.filament.grams;

    std::vector<LowSpool> low;
    for (const SlotAssignment& assignment : assignments) {
        double left = known ? known(assignment.slot) : -1;
        if (left < 0 && assignment.slot.remaining_percent >= 0)
            left = assignment.slot.remaining_percent / 100.0 * FULL_SPOOL_GRAMS;
        if (left < 0)
            continue;
        const double grams = needed[{assignment.slot.unit, assignment.slot.index}];
        if (grams > 0 && left < grams * RUN_OUT_MARGIN)
            low.push_back({assignment.filament.index, left, grams});
    }
    return low;
}

} // namespace Slic3r::Fleet
