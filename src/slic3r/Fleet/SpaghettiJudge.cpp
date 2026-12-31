#include "SpaghettiJudge.hpp"

#include <algorithm>

namespace Slic3r::Fleet {

namespace {

constexpr int    SETTLING_PICTURES  = 30; // five minutes of purging and first lines
constexpr double RECENT_WEIGHT      = 2. / (12 + 1);
constexpr int    PRINT_WINDOW       = 310;
constexpr int    USUAL_WINDOW       = 7200;
// Obico has months of history in its database. Ours starts empty with the app, and a short history would take the
// spaghetti itself for what is usual. So it starts as if two hours had been seen already.
constexpr int    USUAL_HEAD_START   = 720;
constexpr double SURELY_FINE        = 0.38;
constexpr double SURELY_BAD         = 0.78;
constexpr double ABOVE_PRINT_FACTOR = 3.8;
constexpr double FAILING_FACTOR     = 1.75;

double rolling_mean(double mean, double value, int count, int window) { return mean + (value - mean) / std::min(window, count + 1); }

} // namespace

void SpaghettiJudge::start_print()
{
    m_recent = m_this_print = 0;
    m_pictures = 0;
}

bool SpaghettiJudge::is_above(double level) const
{
    if (level < SURELY_FINE)
        return false;
    return level > SURELY_BAD || level > (m_this_print - m_usual) * ABOVE_PRINT_FACTOR;
}

SpaghettiVerdict SpaghettiJudge::next(double seen, double sensitivity)
{
    m_recent += (seen - m_recent) * RECENT_WEIGHT;
    m_this_print = rolling_mean(m_this_print, seen, ++m_pictures, PRINT_WINDOW);
    m_usual      = rolling_mean(m_usual, seen, USUAL_HEAD_START + ++m_all_pictures, USUAL_WINDOW);
    if (m_pictures < SETTLING_PICTURES)
        return SpaghettiVerdict::Fine;

    const double level = (m_recent - m_usual) * sensitivity;
    if (is_above(level / FAILING_FACTOR))
        return SpaghettiVerdict::Failing;
    return is_above(level) ? SpaghettiVerdict::Suspicious : SpaghettiVerdict::Fine;
}

} // namespace Slic3r::Fleet
