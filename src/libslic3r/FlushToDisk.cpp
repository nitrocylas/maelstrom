#include "FlushToDisk.hpp"

#include <cstdio>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <boost/nowide/cstdio.hpp>

namespace Slic3r {

bool flush_to_disk(const std::string& path)
{
    FILE* file = boost::nowide::fopen(path.c_str(), "r+b"); // Windows only flushes what was opened for writing
    if (file == nullptr)
        return false;
#ifdef _WIN32
    const bool ok = _commit(_fileno(file)) == 0;
#else
    const bool ok = fsync(fileno(file)) == 0;
#endif
    return std::fclose(file) == 0 && ok;
}

} // namespace Slic3r
