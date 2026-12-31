#include "FleetPairing.hpp"

#include <algorithm>
#include <iterator>
#include <map>

namespace Slic3r { namespace GUI {

namespace {

std::map<int, Fleet::FilamentSlot> slots_by_filament(const Fleet::MatchResult& match)
{
    std::map<int, Fleet::FilamentSlot> slots;
    for (const Fleet::SlotAssignment& assignment : match.assignments)
        slots[assignment.filament.index] = assignment.slot;
    return slots;
}

} // namespace

bool is_same_spool(const Fleet::FilamentSlot& a, const Fleet::FilamentSlot& b)
{
    return a.unit == b.unit && a.index == b.index && a.loaded == b.loaded && a.material == b.material && a.color == b.color &&
           a.head == b.head;
}

bool is_same_loadout(const std::vector<Fleet::FilamentSlot>& a, const std::vector<Fleet::FilamentSlot>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), is_same_spool);
}

bool is_same_pairing(const Fleet::MatchResult& a, const Fleet::MatchResult& b)
{
    const std::map<int, Fleet::FilamentSlot> first = slots_by_filament(a), second = slots_by_filament(b);
    return std::equal(first.begin(), first.end(), second.begin(), second.end(),
                      [](const auto& x, const auto& y) { return x.first == y.first && is_same_spool(x.second, y.second); });
}

const std::string& material_of(const Fleet::FilamentSlot& slot) { return slot.material.empty() ? slot.name : slot.material; }

bool has_other_material(const std::vector<Fleet::SlotAssignment>& assignments)
{
    return std::any_of(assignments.begin(), assignments.end(), [](const Fleet::SlotAssignment& a) {
        return !Fleet::same_material(a.filament.material, material_of(a.slot));
    });
}

Fleet::MatchResult pair_again(const std::vector<Fleet::ProjectFilament>& filaments, const std::vector<Fleet::FilamentSlot>& slots,
                              const Fleet::MatchResult& before, std::set<int>& by_hand, const Fleet::ColorMemory& agreed)
{
    std::vector<Fleet::SlotAssignment> kept;
    for (const Fleet::SlotAssignment& old : before.assignments) {
        if (by_hand.count(old.filament.index) == 0)
            continue;
        const auto slot = std::find_if(slots.begin(), slots.end(), [&old](const Fleet::FilamentSlot& s) { return is_same_spool(s, old.slot); });
        if (slot != slots.end())
            kept.push_back({old.filament, *slot});
    }
    by_hand.clear();
    for (const Fleet::SlotAssignment& assignment : kept)
        by_hand.insert(assignment.filament.index);

    std::vector<Fleet::ProjectFilament> open;
    std::copy_if(filaments.begin(), filaments.end(), std::back_inserter(open),
                 [&by_hand](const Fleet::ProjectFilament& filament) { return by_hand.count(filament.index) == 0; });
    std::vector<Fleet::FilamentSlot> free_slots;
    std::copy_if(slots.begin(), slots.end(), std::back_inserter(free_slots), [&kept](const Fleet::FilamentSlot& slot) {
        return std::none_of(kept.begin(), kept.end(), [&slot](const Fleet::SlotAssignment& a) { return is_same_spool(a.slot, slot); });
    });

    Fleet::MatchResult result = Fleet::match_filaments(open, free_slots, agreed);
    result.uncertain          = result.uncertain || has_other_material(kept);
    result.assignments.insert(result.assignments.end(), kept.begin(), kept.end());
    Fleet::give_closest_slots(result, slots);
    std::sort(result.assignments.begin(), result.assignments.end(),
              [](const Fleet::SlotAssignment& a, const Fleet::SlotAssignment& b) { return a.filament.index < b.filament.index; });
    return result;
}

void remember_choices(const Fleet::MatchResult& match, const std::set<int>& by_hand, Fleet::ColorMemory& agreed)
{
    for (const Fleet::SlotAssignment& assignment : match.assignments) {
        const int  index   = assignment.filament.index;
        const auto is_in   = [index](const std::vector<int>& list) { return std::find(list.begin(), list.end(), index) != list.end(); };
        // Blue for teal because nothing else was loaded says nothing about the next print, so that keeps its warning.
        if (by_hand.count(index) != 0 || (is_in(match.loose) && !is_in(match.guessed)))
            agreed.agree(assignment.filament.color, assignment.slot.color);
    }
}

StartProblem start_problem(const Fleet::PrinterStatus& now, const std::vector<Fleet::FilamentSlot>& seen, bool seen_known)
{
    if (!Fleet::can_start_job(now.state))
        return StartProblem::NotFree;
    if (now.needs_clearing)
        return StartProblem::NeedsClearing;
    if (seen_known && !now.slots_known)
        return StartProblem::SlotsNotRead;
    if (seen_known != now.slots_known || !is_same_loadout(seen, now.slots))
        return StartProblem::SpoolsChanged;
    return StartProblem::None;
}

StartProblem store_problem(const Fleet::PrinterStatus& now)
{
    return Fleet::is_job_active(now.state) ? StartProblem::HasPrint : StartProblem::None;
}

bool is_still_agreed(const Fleet::MatchResult& agreed, bool agreed_blind, const Fleet::MatchResult& now,
                     const std::vector<Fleet::FilamentSlot>& slots)
{
    if (slots.empty())
        return agreed_blind;
    return now.complete() && is_same_pairing(agreed, now);
}

}} // namespace Slic3r::GUI
