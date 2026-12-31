#pragma once

#include "FleetTypes.hpp"
#include "LayerMap.hpp"
#include "TowerCheck.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <istream>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

struct SliceRequest
{
    std::string              project_path;  // .3mf of the open project, models only
    std::string              work_dir;      // empty folder owned by this job
    std::string              machine_json;  // flattened presets, written by the GUI side
    std::string              process_json;
    std::vector<std::string> filament_jsons; // one per project filament, in order
    int                      plate = 1;     // 1-based
    std::vector<int>         heads;         // which head prints each project filament, from pick_heads(). Empty = the slicer's choice
    std::vector<Hotend>      hotends;       // what the printer has, empty = the profile is right
};

// Nozzle changes without a tower that found nowhere to prime, and all of them.
struct UnprimedChanges
{
    int unprimed = 0;
    int swaps    = 0;
};

// Colours that share a nozzle, as the slicer grouped them for a printer with a rack. The printer picks the hotend.
struct NozzleGroup
{
    int         id = 0;
    int         extruder = 0; // the slicer's number, 1 = left
    std::string diameter;     // "0.4"
    std::string flow;         // "Standard", "High Flow"
};

struct SliceOutput
{
    bool                         ok = false;
    std::string                  error;        // for the user
    std::string                  gcode_path;
    std::string                  gcode_3mf_path;
    std::vector<ProjectFilament> filaments;    // only the ones this plate uses
    int                          seconds = 0;  // estimated print time
    double                       grams = 0;
    double                       waste_grams = -1;      // purge and prime tower, part of `grams`. -1 = not known
    int                          filament_changes = -1; // -1 = not known
    LayerMap                     layers;
    TowerMoves                   tower;
    bool                         tower_moved = false; // the saved spot was off the bed or on a part
    bool                         parts_moved = false; // they covered a corner this printer needs free
    UnprimedChanges              unprimed;
    std::vector<NozzleGroup>     nozzle_groups;
    std::vector<std::string>     warnings;            // the slicer's own, for the user
};

// These look at one line of the child's log and give what to tell the user, or nothing for any other line.
std::string read_warning(const std::string& log_line);
// read_warning() gets the log line by line, and some warnings are longer than one.
std::string on_one_line(std::string text);
std::string read_conflict(const std::string& log_line); // which two would print into each other

// The child writes these lines to its error output when it moved something. last_words() skips them.
inline constexpr const char* TOWER_MOVED_MARK = "[fleet] prime tower moved to a free spot";
inline constexpr const char* PARTS_MOVED_MARK = "[fleet] parts moved off a blocked corner";
bool                         was_said(std::istream& child_errors, const char* mark);

// Followed by what out_of_reach() says about the part.
inline constexpr const char* OUT_OF_REACH_MARK = "[fleet] out of reach:";
std::string read_out_of_reach(std::istream& child_errors); // empty when nothing was

// Followed by "<unprimed> <all>".
inline constexpr const char* UNPRIMED_MARK = "[fleet] unprimed nozzle changes:";
UnprimedChanges read_unprimed(std::istream& child_errors); // zeros when the slicer didn't say

std::vector<std::string> slice_arguments(const SliceRequest& request);

// Reads what the plate used back out of the sliced .gcode.3mf (Metadata/slice_info.config).
bool read_slice_info(const std::string& gcode_3mf_path, int plate, SliceOutput& output);

// Fills in waste_grams and filament_changes from the statistics file the slicer writes next to the G-code.
// When it returns false they stay as they were. The job is fine without them.
bool read_waste(const std::string& statistics_path, SliceOutput& output);

// Whether one more slice may start next to the `running` ones. `free_memory` is in bytes, empty when
// the system doesn't say.
bool may_start_slice(std::size_t running, const std::optional<std::uint64_t>& free_memory);

// Slices in a child copy of this exe. The open project can't be disturbed, two printers can
// slice at once, and every byte the slice needed goes back to Windows when the child exits.
SliceOutput run_slice(const std::string& exe_path, const SliceRequest& request,
                      const std::function<void(double)>& progress, const std::atomic<bool>& cancelled);

// The same child copy draws what is in a project file, see GUI::draw_project_file(). `folder` gets the pictures.
inline constexpr const char* DRAW_PROJECT_OPTION = "--draw-project";
bool run_project_drawing(const std::string& exe_path, const std::string& project_path, const std::string& folder, const std::atomic<bool>& cancelled);

} // namespace Slic3r::Fleet
