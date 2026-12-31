#ifndef slic3r_FlushToDisk_hpp_
#define slic3r_FlushToDisk_hpp_

#include <string>

namespace Slic3r {

// Waits until a finished file is really on the disk. Without this a power cut shortly after renaming it over an older one
// can leave a file of the right size full of zeros, and the older one is gone too. False when it couldn't be written.
bool flush_to_disk(const std::string& path);

} // namespace Slic3r

#endif // slic3r_FlushToDisk_hpp_
