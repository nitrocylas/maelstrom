#ifndef slic3r_FleetPairing_hpp_
#define slic3r_FleetPairing_hpp_

#include "slic3r/Fleet/FilamentMatcher.hpp"
#include "slic3r/Fleet/FleetTypes.hpp"

#include <set>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

// Which slot each colour of a job prints from, while the job waits for the user to look at it.
// Spools get swapped in that time, and what he picked himself has to survive that where it can.
// Kept apart from FleetJobs because this part needs no window and can be tested.

// The same filament in the same slot. How much is left on it doesn't matter.
bool is_same_spool(const Fleet::FilamentSlot& a, const Fleet::FilamentSlot& b);
bool is_same_loadout(const std::vector<Fleet::FilamentSlot>& a, const std::vector<Fleet::FilamentSlot>& b);
// Whether every colour still prints from the very same spool.
bool is_same_pairing(const Fleet::MatchResult& a, const Fleet::MatchResult& b);

const std::string& material_of(const Fleet::FilamentSlot& slot);

// True when a pairing needs a second look because of its material. Colours are the matcher's business.
bool has_other_material(const std::vector<Fleet::SlotAssignment>& assignments);

// Pairs the filaments with `slots`. `by_hand` holds the filaments the user gave a slot himself in
// `before`. Those keep it as long as that spool is still there, the others are dropped from the set.
// Only a filament whose material isn't loaded stays without a slot.
Fleet::MatchResult pair_again(const std::vector<Fleet::ProjectFilament>& filaments, const std::vector<Fleet::FilamentSlot>& slots,
                              const Fleet::MatchResult& before, std::set<int>& by_hand, const Fleet::ColorMemory& agreed = {});

// Remembers the colours he chose himself or sent although they were pointed out, but not a slot that was only the
// closest one there. Call it when the job goes out.
void remember_choices(const Fleet::MatchResult& match, const std::set<int>& by_hand, Fleet::ColorMemory& agreed);

// What speaks against starting a job right now.
enum class StartProblem { None, NotFree, NeedsClearing, SlotsNotRead, SpoolsChanged, HasPrint };

// `seen` is what was loaded when the job was paired, `seen_known` the slots_known that came with it.
StartProblem start_problem(const Fleet::PrinterStatus& now, const std::vector<Fleet::FilamentSlot>& seen, bool seen_known);

// The same for a file that is only stored. A printer can't be watched, paused or stopped while a file goes out to it, and
// on some that takes ten minutes. So never in the middle of a print.
StartProblem store_problem(const Fleet::PrinterStatus& now);

// Whether a job from the queue can start with the pairing `now` without another look. `agreed` is the
// one he saw when he queued it, `agreed_blind` is set when the printer didn't say what was loaded.
bool is_still_agreed(const Fleet::MatchResult& agreed, bool agreed_blind, const Fleet::MatchResult& now,
                     const std::vector<Fleet::FilamentSlot>& slots);

}} // namespace Slic3r::GUI

#endif // slic3r_FleetPairing_hpp_
