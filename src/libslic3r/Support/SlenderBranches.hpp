// Maelstrom: finds tree support branches that stand too tall and thin on their own.
//
// A long thin branch sways under the nozzle and snaps off, and everything it was meant to hold goes with it. Nothing is
// changed about the supports here, PrintObject::finish_support_material() only warns.
#pragma once

#include "../ExPolygon.hpp"

#include <optional>
#include <vector>

namespace Slic3r {

class PrintObject;

struct SupportSlice
{
    double            print_z;
    ExPolygons        islands;
    // For every island, whether the part is right beside it. It can lean on that.
    std::vector<bool> held;
};

struct SlenderBranch
{
    double height; // mm it stands free
    double width;  // mm at its thin end
};

// The worst free standing branch in slices ordered from the bed up, if any is beyond what prints well.
std::optional<SlenderBranch> find_slender_branch(const std::vector<SupportSlice> &slices);

// The same for the finished supports of an object. Only trees have branches.
std::optional<SlenderBranch> find_slender_branch(const PrintObject &object);

} // namespace Slic3r
