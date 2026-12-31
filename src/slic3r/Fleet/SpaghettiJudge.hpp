#pragma once

// Decides from what the detector sees in one camera picture after the other whether a print is failing. One
// picture proves nothing: a purge line, a support or a cable can look like spaghetti for a moment, or all day.
// The method and its numbers come from Obico (https://github.com/TheSpaghettiDetective/obico-server, AGPL-3.0),
// who tuned them on one picture every ten seconds.

#include <chrono>

namespace Slic3r::Fleet {

enum class SpaghettiVerdict { Fine, Suspicious, Failing };

constexpr std::chrono::seconds SPAGHETTI_PICTURE_INTERVAL{10};

// One per printer, kept from print to print so it learns what always looks odd on that camera.
class SpaghettiJudge
{
public:
    void             start_print();
    // `seen` is the summed confidence of everything found in the picture.
    SpaghettiVerdict next(double seen, double sensitivity);

private:
    bool is_above(double level) const;

    double m_recent      = 0; // the last two minutes
    double m_this_print  = 0;
    double m_usual       = 0; // the last twenty hours of printing
    int    m_pictures    = 0; // of this print
    int    m_all_pictures = 0;
};

} // namespace Slic3r::Fleet
