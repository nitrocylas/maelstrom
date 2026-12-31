#include "SliceNotes.hpp"

#include <algorithm>
#include <cstdlib>
#include <ios>
#include <set>
#include <sstream>

#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r::Fleet {

using nlohmann::json;

namespace {

const std::vector<const char*> MACHINE_KEYS  = {"z_hop", "z_hop_types", "retraction_length", "retraction_speed", "retract_length_toolchange", "nozzle_diameter"};
const std::vector<const char*> PROCESS_KEYS  = {"layer_height", "initial_layer_print_height", "wall_loops", "sparse_infill_density", "outer_wall_speed",
                                                "inner_wall_speed", "initial_layer_speed", "travel_speed", "enable_support", "support_type", "brim_type",
                                                "brim_width", "enable_prime_tower", "wipe_tower_wall_type", "prime_tower_width", "prime_tower_brim_width",
                                                "flush_into_support", "support_filament", "print_sequence"};
const std::vector<const char*> FILAMENT_KEYS = {"nozzle_temperature", "nozzle_temperature_initial_layer", "hot_plate_temp", "hot_plate_temp_initial_layer",
                                                "textured_plate_temp", "filament_z_hop", "filament_max_volumetric_speed"};

constexpr const char* NOT_SET = "nil";
// A tower that is taller than this many times its width gets knocked over.
constexpr double SLENDER = 8;
// Unprimed changes that pass without asking: this many, or one in 20 of them, whichever is more.
constexpr int FEW_UNPRIMED = 10;

// One nozzle can have several values after another, one per flow type. The presets write numbers as text.
std::vector<std::string> values_of(const json& preset, const char* key)
{
    std::vector<std::string> values;
    const auto               found = preset.find(key);
    if (found == preset.end())
        return values;
    const auto add = [&values](const json& value) { values.push_back(value.is_string() ? value.get<std::string>() : value.dump()); };
    if (found->is_array())
        std::for_each(found->begin(), found->end(), add);
    else
        add(*found);
    return values;
}

std::string joined(const std::vector<std::string>& values)
{
    std::string text;
    for (const std::string& value : values)
        text += (text.empty() ? "" : ", ") + value;
    return text;
}

std::vector<std::string> split(const std::string& text)
{
    std::vector<std::string> values;
    std::istringstream       stream(text);
    for (std::string value; std::getline(stream, value, ',');)
        values.push_back(value.substr(std::min(value.find_first_not_of(' '), value.size())));
    return values;
}

json read_preset(const std::string& path)
{
    boost::nowide::ifstream file(path.c_str(), std::ios::binary);
    return json::parse(file);
}

std::string note(const SliceNotes& notes, const char* key)
{
    const auto found = notes.find(key);
    return found == notes.end() ? std::string() : found->second;
}

// How high each filament's nozzle lifts. Its own value wins over the nozzle's. Which nozzle gets which filament is
// only settled when he gives them slots, so a nozzle counts as soon as one filament goes by the nozzles' values.
std::set<std::string> lifts(const SliceNotes& notes)
{
    std::set<std::string>          heights;
    const std::vector<std::string> own = split(note(notes, "filament_z_hop"));
    for (const std::string& height : own)
        if (height != NOT_SET)
            heights.insert(height);
    if (own.empty() || std::find(own.begin(), own.end(), NOT_SET) != own.end())
        for (const std::string& height : split(note(notes, "z_hop")))
            heights.insert(height);
    return heights;
}

// What gives the nozzles room to prime, going by how the plate was sliced.
std::string priming_advice(const SliceNotes& notes)
{
    if (note(notes, "print_sequence") == "by object")
        return "Parts printed one after the other have no place to prime. Print by layer instead.";
    if (note(notes, "enable_support") == "1" && note(notes, "flush_into_support") == "1")
        return "The supports are too few or too thin to prime in. Use normal supports with Honeycomb walls, add a purge block "
               "or turn the prime tower on.";
    return "Turn the prime tower on or add a purge block.";
}

} // namespace

SliceNotes read_slice_notes(const SliceRequest& request, const std::vector<int>& filaments)
{
    SliceNotes notes;
    try {
        const json machine = read_preset(request.machine_json), process = read_preset(request.process_json);
        for (const char* key : MACHINE_KEYS)
            notes[key] = joined(values_of(machine, key));
        for (const char* key : PROCESS_KEYS)
            notes[key] = joined(values_of(process, key));
        std::map<std::string, std::vector<std::string>> per_filament;
        for (const int filament : filaments) {
            const json preset = read_preset(request.filament_jsons.at(std::size_t(filament)));
            for (const char* key : FILAMENT_KEYS)
                if (const std::vector<std::string> values = values_of(preset, key); !values.empty())
                    per_filament[key].push_back(values.front());
        }
        for (const auto& [key, values] : per_filament)
            notes[key] = joined(values);
        notes["printer_preset"] = machine.value("name", std::string());
        notes["process_preset"] = process.value("name", std::string());
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: the settings of a job couldn't be noted: " << ex.what();
    }
    for (auto it = notes.begin(); it != notes.end();)
        it = it->second.empty() ? notes.erase(it) : std::next(it);
    return notes;
}

// Jobs queued by an older version don't have these notes and count as "no".
static bool primes_in_support(const SliceNotes& notes)
{
    return note(notes, "enable_support") == "1" && note(notes, "flush_into_support") == "1" && note(notes, "support_filament") == "0" &&
           note(notes, "print_sequence") != "by object";
}

std::vector<SliceCheck> check_slice(const SliceNotes& notes, int filament_count, double height)
{
    std::vector<SliceCheck> checks;
    if (filament_count < 2 || notes.empty())
        return checks;

    const bool several_nozzles = split(note(notes, "nozzle_diameter")).size() > 1;
    if (const std::set<std::string> heights = lifts(notes); several_nozzles && !heights.empty()) {
        const bool even = heights.size() == 1;
        checks.push_back({"z_hop", even, even ? "Nozzles lift the same" : "Nozzles lift unevenly",
                          even ? "All of them lift " + *heights.begin() + " mm" :
                                 joined({heights.begin(), heights.end()}) + " mm. The lower ones can catch the prime tower."});
    }

    if (note(notes, "enable_prime_tower") != "1") {
        checks.push_back({"tower", false, "There is no prime tower",
                          primes_in_support(notes) ? "Colour changes start in the supports where there is room. Elsewhere the first bit can go into the part." :
                                                     "The first bit after a colour change can go into the part."});
        return checks;
    }
    const std::string wall  = note(notes, "wipe_tower_wall_type");
    const double      width = std::atof(note(notes, "prime_tower_width").c_str());
    // A printer with one nozzle presses on the tower with nothing but that, plain ones stood fine there.
    const bool plain   = several_nozzles && !wall.empty() && wall != "rib";
    const bool slender = wall != "rib" && width > 0 && height > width * SLENDER;
    checks.push_back({"tower", !plain && !slender, plain || slender ? "The prime tower may come loose" : "Prime tower is steady",
                      slender ? "It is tall and narrow. Make it wider or give it ribs." :
                      plain   ? "It is a plain block. One with ribs holds better." :
                      wall == "rib" ? "With ribs" : "Wide enough for its height"});
    return checks;
}

std::optional<SliceCheck> check_priming(const SliceNotes& notes, int unprimed, int swaps)
{
    if (unprimed <= 0 || swaps <= 0)
        return std::nullopt;
    const bool few = unprimed <= std::max(FEW_UNPRIMED, swaps / 20);
    return SliceCheck{"unprimed", few, few ? "Almost every colour change is primed" : "Nozzles start on the part unprimed",
                      std::to_string(unprimed) + " of " + std::to_string(swaps) +
                          (few ? " colour changes have no room to prime." :
                                 " colour changes have no room to prime. Their ooze makes blobs the nozzle can hit and knock a part loose. " +
                                     priming_advice(notes))};
}

std::vector<NoteDifference> compare_notes(const SliceNotes& before, const SliceNotes& after)
{
    std::set<std::string> keys;
    for (const auto& [key, value] : before)
        keys.insert(key);
    for (const auto& [key, value] : after)
        keys.insert(key);
    std::vector<NoteDifference> differences;
    for (const std::string& key : keys)
        if (note(before, key.c_str()) != note(after, key.c_str()))
            differences.push_back({key, note(before, key.c_str()), note(after, key.c_str())});
    return differences;
}

} // namespace Slic3r::Fleet
