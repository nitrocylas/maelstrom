#pragma once

#include "FleetSlicer.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

// The settings that decide whether a print holds, by their key in the presets. One value per nozzle or used filament,
// "0.9, 0.4". Kept with every print, so a failed one can be compared with one that worked.
using SliceNotes = std::map<std::string, std::string>;

// Reads them from the presets the job was sliced with. `filaments` are the ones the plate uses, counted from 0.
// What can't be read is left out, a job prints fine without its notes.
SliceNotes read_slice_notes(const SliceRequest& request, const std::vector<int>& filaments);

struct SliceCheck
{
    std::string key;
    bool        ok = true;
    std::string title;
    std::string text;
};

// What went wrong on his printers before and can be seen from the settings. Nothing for a plate with one filament.
std::vector<SliceCheck> check_slice(const SliceNotes& notes, int filament_count, double height);

// Nozzle changes the slicer found no room to prime for. Each one oozes its first bit onto the part, where it builds blobs a
// travel can hit. On the Deadpool covers (2026-12-20) 3189 of 3303 did, and two tall panels came loose or shifted.
// No check when every change was primed. A handful is left alone; it fails when they're more than that.
std::optional<SliceCheck> check_priming(const SliceNotes& notes, int unprimed, int swaps);

struct NoteDifference
{
    std::string key;
    std::string before; // empty when it wasn't noted
    std::string after;
};
std::vector<NoteDifference> compare_notes(const SliceNotes& before, const SliceNotes& after);

} // namespace Slic3r::Fleet
