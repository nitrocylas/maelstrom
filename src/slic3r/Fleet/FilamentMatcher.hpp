#pragma once

#include "ColorMemory.hpp"
#include "FleetTypes.hpp"

#include <functional>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

struct MatchResult
{
    std::vector<SlotAssignment>  assignments;
    std::vector<ProjectFilament> unmatched; // nothing of that material and near that colour is loaded and free
    bool                         uncertain = false; // a pairing is far enough off in colour that the user should look
    std::vector<int>             loose; // ProjectFilament::index of those pairings
    std::vector<int>             guessed; // the ones among them that only got a slot from give_closest_slots()

    bool complete() const { return unmatched.empty(); }
};

// Pairs the plate's filaments with loaded slots so he doesn't have to tell each printer
// which slot holds which colour. Material has to match, every slot is used at most once,
// and the pairing is the best one overall, not first come first served: otherwise dark
// purple grabs the black slot and leaves black with nothing. A colour that nothing loaded comes near stays open,
// he knows better than we do what to print it with. What he agreed to before counts as a good match.
MatchResult match_filaments(const std::vector<ProjectFilament>& filaments, const std::vector<FilamentSlot>& slots, const ColorMemory& agreed = {});

// Gives every colour that stayed open the closest slot of its material, however far off, and marks it for a look.
// A blue spool on the P1S kept him from printing a teal benchy: a colour is no reason to hold up a print.
// Free slots go first, then one that already prints another colour. What stays open has no slot of its material.
void give_closest_slots(MatchResult& match, const std::vector<FilamentSlot>& slots);

// A spool that may not last for what is printed from it.
struct LowSpool
{
    int    filament = 0;     // ProjectFilament::index
    double grams_left = 0;   // an estimate, printers only tell a percentage
    double grams_needed = 0; // by every colour that prints from this slot
};

// What is left on the spool in a slot in grams, negative when nobody knows.
using GramsLeft = std::function<double(const FilamentSlot& slot)>;

// `known` goes before the printer's own percentage, that one is only told by printers with tagged spools. Slots where
// nobody says how much is left are never in here.
std::vector<LowSpool> low_spools(const std::vector<SlotAssignment>& assignments, const GramsLeft& known = {});

// How different two "#RRGGBB" colours look. 0 = the same, under 15 a shade of it, from 45 on another colour.
// CIEDE2000, which is made for small differences, plus what people see first in big ones: grey or coloured, and
// which colour. By itself it finds teal nearer to white than to blue.
double color_distance(const std::string& a, const std::string& b);

bool same_material(const std::string& a, const std::string& b);

} // namespace Slic3r::Fleet
