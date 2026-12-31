#include <catch2/catch_test_macros.hpp>

#include <set>
#include <string>
#include <vector>

#include "slic3r/Fleet/NozzleSides.hpp"
#include "slic3r/GUI/FleetPairing.hpp"

using namespace Slic3r::Fleet;
using namespace Slic3r::GUI;

namespace {

constexpr const char* BLACK = "#101010";
constexpr const char* WHITE = "#F8F8F8";
constexpr const char* RED   = "#D02020";

FilamentSlot loaded_slot(int index, const std::string& color, const std::string& material = "PLA")
{
    FilamentSlot slot;
    slot.unit     = 1;
    slot.index    = index;
    slot.loaded   = true;
    slot.material = material;
    slot.color    = color;
    return slot;
}

ProjectFilament filament(int index, const std::string& color)
{
    ProjectFilament result;
    result.index    = index;
    result.material = "PLA";
    result.color    = color;
    return result;
}

// The slot a filament prints from, -1 when it has none.
int slot_of(const MatchResult& match, int index)
{
    for (const SlotAssignment& assignment : match.assignments)
        if (assignment.filament.index == index)
            return assignment.slot.index;
    return -1;
}

void pick(MatchResult& match, std::set<int>& by_hand, int index, const FilamentSlot& slot)
{
    for (SlotAssignment& assignment : match.assignments)
        if (assignment.filament.index == index)
            assignment.slot = slot;
    by_hand.insert(index);
}

} // namespace

TEST_CASE("A slot picked by hand survives a change elsewhere", "[Fleet][FleetPairing]")
{
    const std::vector<ProjectFilament> filaments = {filament(0, BLACK), filament(1, WHITE)};
    std::vector<FilamentSlot>          slots     = {loaded_slot(0, BLACK), loaded_slot(1, WHITE), loaded_slot(2, BLACK)};
    std::set<int>                      by_hand;
    MatchResult                        match = pair_again(filaments, slots, {}, by_hand);
    REQUIRE(slot_of(match, 0) == 0);
    REQUIRE(slot_of(match, 1) == 1);

    pick(match, by_hand, 0, slots[2]);
    slots[2].remaining_percent = 40; // printers count down, that is no new spool
    slots.push_back(loaded_slot(3, RED));
    match = pair_again(filaments, slots, match, by_hand);
    CHECK(slot_of(match, 0) == 2);
    CHECK(slot_of(match, 1) == 1);
    CHECK(match.assignments[0].slot.remaining_percent == 40);
    CHECK(by_hand == std::set<int>{0});
    CHECK_FALSE(match.uncertain);
}

TEST_CASE("A hand-picked spool that was swapped is matched again", "[Fleet][FleetPairing]")
{
    const std::vector<ProjectFilament> filaments = {filament(0, BLACK)};
    std::vector<FilamentSlot>          slots     = {loaded_slot(0, BLACK), loaded_slot(1, BLACK)};
    std::set<int>                      by_hand;
    MatchResult                        match = pair_again(filaments, slots, {}, by_hand);
    pick(match, by_hand, 0, slots[1]);

    SECTION("another colour") { slots[1] = loaded_slot(1, RED); }
    SECTION("taken out") { slots[1].loaded = false; }
    SECTION("the whole box is gone") { slots.pop_back(); }
    match = pair_again(filaments, slots, match, by_hand);
    CHECK(slot_of(match, 0) == 0);
    CHECK(by_hand.empty());
}

TEST_CASE("The matcher doesn't hand out a slot that was picked by hand", "[Fleet][FleetPairing]")
{
    const std::vector<ProjectFilament> filaments = {filament(0, RED), filament(1, WHITE)};
    const std::vector<FilamentSlot>    slots     = {loaded_slot(0, RED), loaded_slot(1, WHITE)};
    std::set<int>                      by_hand;
    MatchResult                        match = pair_again(filaments, slots, {}, by_hand);
    pick(match, by_hand, 0, slots[1]);
    match = pair_again(filaments, slots, match, by_hand);
    CHECK(slot_of(match, 0) == 1);
    CHECK(slot_of(match, 1) == 0); // red is no white, but it's what is left
    CHECK(match.loose == std::vector<int>{1});
}

TEST_CASE("A colour nothing comes near still gets a slot", "[Fleet][FleetPairing]")
{
    // The teal benchy and the one blue spool on the P1S.
    FilamentSlot spool = loaded_slot(0, "#1E57C8");
    spool.external     = true;
    std::set<int>     by_hand;
    const MatchResult match = pair_again({filament(0, "#134A55")}, {spool}, {}, by_hand);
    CHECK(match.complete());
    CHECK(slot_of(match, 0) == 0);
    CHECK(match.uncertain);
    CHECK(match.loose == std::vector<int>{0});

    SECTION("but sending it teaches nothing, unless he picked it himself")
    {
        ColorMemory agreed;
        remember_choices(match, {}, agreed);
        CHECK(agreed.rank("#134A55", "#1E57C8") < 0);
        remember_choices(match, {0}, agreed);
        CHECK(agreed.rank("#134A55", "#1E57C8") >= 0);
    }
}

TEST_CASE("Leftover colours take free slots before they share one", "[Fleet][FleetPairing]")
{
    const std::vector<ProjectFilament> filaments = {filament(0, BLACK), filament(1, "#30A040"), filament(2, RED)};
    std::vector<FilamentSlot>          slots     = {loaded_slot(0, BLACK), loaded_slot(1, WHITE)};
    std::set<int>                      by_hand;

    const MatchResult two = pair_again(filaments, slots, {}, by_hand);
    CHECK(two.complete());
    CHECK(slot_of(two, 0) == 0);
    CHECK((slot_of(two, 1) == 1 || slot_of(two, 2) == 1));
    CHECK(two.loose.size() == 2);

    slots.push_back(loaded_slot(2, RED));
    const MatchResult three = pair_again(filaments, slots, {}, by_hand);
    CHECK(slot_of(three, 1) == 1);
    CHECK(slot_of(three, 2) == 2);
    CHECK(three.loose == std::vector<int>{1});
}

TEST_CASE("Another material or the wrong head is never the closest slot", "[Fleet][FleetPairing]")
{
    std::set<int> by_hand;
    CHECK_FALSE(pair_again({filament(0, BLACK)}, {loaded_slot(0, BLACK, "PETG")}, {}, by_hand).complete());

    FilamentSlot empty = loaded_slot(0, BLACK);
    empty.loaded       = false;
    CHECK_FALSE(pair_again({filament(0, RED)}, {empty}, {}, by_hand).complete());

    ProjectFilament left = filament(0, RED);
    left.head            = LEFT_HEAD;
    FilamentSlot right   = loaded_slot(0, BLACK);
    right.head           = RIGHT_HEAD;
    CHECK_FALSE(pair_again({left}, {right}, {}, by_hand).complete());
}

TEST_CASE("A hand-picked slot of another material stays worth a look", "[Fleet][FleetPairing]")
{
    const std::vector<ProjectFilament> filaments = {filament(0, BLACK)};
    const std::vector<FilamentSlot>    slots     = {loaded_slot(0, BLACK), loaded_slot(1, BLACK, "PETG")};
    std::set<int>                      by_hand;
    MatchResult                        match = pair_again(filaments, slots, {}, by_hand);
    pick(match, by_hand, 0, slots[1]);
    match = pair_again(filaments, slots, match, by_hand);
    CHECK(slot_of(match, 0) == 1);
    CHECK(match.uncertain);
}

TEST_CASE("A spool that may run out is pointed out", "[Fleet][FilamentMatcher]")
{
    const auto pair = [](int index, double grams, int slot, int percent) {
        SlotAssignment assignment{filament(index, BLACK), loaded_slot(slot, BLACK)};
        assignment.filament.grams         = grams;
        assignment.slot.remaining_percent = percent;
        return assignment;
    };
    CHECK(low_spools({pair(0, 100, 0, 12)}).empty());
    CHECK(low_spools({pair(0, 900, 0, -1)}).empty()); // it doesn't say, so neither do we
    CHECK(low_spools({pair(0, 0, 0, 0)}).empty());

    // Enough on paper, but inside the margin.
    const std::vector<LowSpool> low = low_spools({pair(0, 10, 0, 80), pair(3, 115, 1, 12)});
    REQUIRE(low.size() == 1);
    CHECK(low[0].filament == 3);
    CHECK(low[0].grams_left > 119.9);
    CHECK(low[0].grams_left < 120.1);
    CHECK(low[0].grams_needed > 114.9);
}

TEST_CASE("Two colours on one spool need it together", "[Fleet][FilamentMatcher]")
{
    SlotAssignment first{filament(0, BLACK), loaded_slot(0, BLACK)}, second{filament(1, RED), loaded_slot(0, BLACK)};
    first.filament.grams = second.filament.grams = 80;
    first.slot.remaining_percent = second.slot.remaining_percent = 10;
    CHECK(low_spools({first}).empty());
    CHECK(low_spools({first, second}).size() == 2);
}

TEST_CASE("Two pairings are the same when every colour keeps its spool", "[Fleet][FleetPairing]")
{
    MatchResult before;
    before.assignments = {{filament(0, BLACK), loaded_slot(0, BLACK)}, {filament(1, WHITE), loaded_slot(1, WHITE)}};

    MatchResult after;
    after.assignments = {before.assignments[1], before.assignments[0]};
    CHECK(is_same_pairing(before, after));

    after.assignments[1].slot.color = RED;
    CHECK_FALSE(is_same_pairing(before, after));

    after.assignments.pop_back();
    CHECK_FALSE(is_same_pairing(before, after));
}

TEST_CASE("A start is checked against what the printer says right now", "[Fleet][FleetPairing]")
{
    const std::vector<FilamentSlot> seen = {loaded_slot(0, BLACK), loaded_slot(1, WHITE)};
    PrinterStatus                   now;
    now.state       = PrinterState::Finished;
    now.slots       = seen;
    now.slots_known = true;
    CHECK(start_problem(now, seen, true) == StartProblem::None);

    SECTION("somebody started something at the machine")
    {
        now.state = PrinterState::Printing;
        CHECK(start_problem(now, seen, true) == StartProblem::NotFree);
    }
    SECTION("a state we don't know")
    {
        now.state = PrinterState::Busy;
        CHECK(start_problem(now, seen, true) == StartProblem::NotFree);
    }
    SECTION("an error nobody cleared")
    {
        now.needs_clearing = true;
        CHECK(start_problem(now, seen, true) == StartProblem::NeedsClearing);
    }
    SECTION("a swapped spool")
    {
        now.slots[1] = loaded_slot(1, RED);
        CHECK(start_problem(now, seen, true) == StartProblem::SpoolsChanged);
    }
    SECTION("the slots aren't read yet")
    {
        now.slots.clear();
        now.slots_known = false;
        CHECK(start_problem(now, seen, true) == StartProblem::SlotsNotRead);
    }
    SECTION("the slots are known only now") { CHECK(start_problem(now, {}, false) == StartProblem::SpoolsChanged); }
    SECTION("a printer that never says")
    {
        now.slots.clear();
        now.slots_known = false;
        CHECK(start_problem(now, {}, false) == StartProblem::None);
    }
}

TEST_CASE("A file is only stored on a printer without a print", "[Fleet][FleetPairing]")
{
    const auto problem = [](PrinterState state) {
        PrinterStatus now;
        now.state          = state;
        now.needs_clearing = true; // no reason not to store a file
        return store_problem(now);
    };
    for (const PrinterState state : {PrinterState::Preparing, PrinterState::Printing, PrinterState::Paused, PrinterState::Busy})
        CHECK(problem(state) == StartProblem::HasPrint);
    for (const PrinterState state : {PrinterState::Idle, PrinterState::Finished, PrinterState::Error})
        CHECK(problem(state) == StartProblem::None);
}

TEST_CASE("A queued job starts only with the pairing he agreed to", "[Fleet][FleetPairing]")
{
    const std::vector<ProjectFilament> filaments = {filament(0, BLACK), filament(1, WHITE)};
    std::vector<FilamentSlot>          slots     = {loaded_slot(0, BLACK), loaded_slot(1, WHITE)};
    std::set<int>                      by_hand;
    const MatchResult                  agreed = pair_again(filaments, slots, {}, by_hand);
    REQUIRE(agreed.complete());
    by_hand = {0, 1};

    SECTION("nothing changed") { CHECK(is_still_agreed(agreed, false, pair_again(filaments, slots, agreed, by_hand), slots)); }
    SECTION("another spool was added")
    {
        slots.push_back(loaded_slot(2, BLACK));
        CHECK(is_still_agreed(agreed, false, pair_again(filaments, slots, agreed, by_hand), slots));
    }
    SECTION("a spool moved to another slot")
    {
        slots[0] = loaded_slot(0, RED);
        slots.push_back(loaded_slot(2, BLACK));
        CHECK_FALSE(is_still_agreed(agreed, false, pair_again(filaments, slots, agreed, by_hand), slots));
    }
    SECTION("a spool is gone")
    {
        slots.pop_back();
        CHECK_FALSE(is_still_agreed(agreed, false, pair_again(filaments, slots, agreed, by_hand), slots));
    }
    SECTION("the printer stopped saying what is loaded") { CHECK_FALSE(is_still_agreed(agreed, false, {}, {})); }
    SECTION("it never said") { CHECK(is_still_agreed({}, true, {}, {})); }
    SECTION("a colour never had a slot")
    {
        MatchResult incomplete = agreed;
        incomplete.unmatched.push_back(incomplete.assignments.back().filament);
        incomplete.assignments.pop_back();
        CHECK_FALSE(is_still_agreed(incomplete, false, incomplete, slots));
    }
}
