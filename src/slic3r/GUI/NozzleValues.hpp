#ifndef slic3r_NozzleValues_hpp_
#define slic3r_NozzleValues_hpp_

#include <cstddef>

namespace Slic3r {

class DynamicPrintConfig;

namespace GUI {

// The printer page shows one nozzle at a time. Changing the Z hop there used to leave the other nozzles of a
// Creator 5 Pro as they were, and those are the ones that then caught the prime tower.
bool differs_between_nozzles(const DynamicPrintConfig& config, const char* key);

// Gives every nozzle the value of one of them. Does nothing when there is no such setting or nozzle.
void use_for_every_nozzle(DynamicPrintConfig& config, const char* key, size_t nozzle);

// False, and nothing is changed, when there is no such setting or nozzle or the number is outside what it allows.
bool set_nozzle_value(DynamicPrintConfig& config, const char* key, size_t nozzle, double value);

}} // namespace Slic3r::GUI

#endif // slic3r_NozzleValues_hpp_
