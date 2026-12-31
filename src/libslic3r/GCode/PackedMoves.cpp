#include "PackedMoves.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

#include <blosc.h>
#include <tbb/parallel_for.h>

namespace Slic3r {

// Big enough to squeeze well, small enough that every core gets some. blosc takes at most 2 GB at once.
static constexpr size_t RECORDS_PER_BLOCK = 32768;
// LZ4's fastest useful level. Higher ones gain a few percent and the window would wait for it.
static constexpr int    LEVEL             = 3;

bool PackedMoves::pack(const void *records, size_t count, size_t record_size)
{
    clear();
    // blosc only shuffles records of up to 255 bytes, and the shuffling is what makes them small.
    if (records == nullptr || count == 0 || record_size == 0 || record_size > BLOSC_MAX_TYPESIZE)
        return false;

    std::vector<std::vector<char>> blocks((count + RECORDS_PER_BLOCK - 1) / RECORDS_PER_BLOCK);
    std::atomic<bool>              good{ true };
    tbb::parallel_for(size_t(0), blocks.size(), [&](size_t i) {
        const size_t      first = i * RECORDS_PER_BLOCK;
        const size_t      bytes = std::min(RECORDS_PER_BLOCK, count - first) * record_size;
        std::vector<char> room(bytes + BLOSC_MAX_OVERHEAD);
        const int packed = blosc_compress_ctx(LEVEL, BLOSC_SHUFFLE, record_size, bytes, static_cast<const char *>(records) + first * record_size,
                                              room.data(), room.size(), BLOSC_LZ4_COMPNAME, 0, 1);
        if (packed <= 0)
            good = false;
        else
            blocks[i].assign(room.begin(), room.begin() + packed); // its own exact size, `room` is far too big
    });
    if (!good)
        return false;
    m_blocks      = std::move(blocks);
    m_count       = count;
    m_record_size = record_size;
    return true;
}

bool PackedMoves::unpack(void *records) const
{
    std::atomic<bool> good{ true };
    tbb::parallel_for(size_t(0), m_blocks.size(), [&](size_t i) {
        const size_t first = i * RECORDS_PER_BLOCK;
        const size_t bytes = std::min(RECORDS_PER_BLOCK, m_count - first) * m_record_size;
        if (blosc_decompress_ctx(m_blocks[i].data(), static_cast<char *>(records) + first * m_record_size, bytes, 1) != int(bytes))
            good = false;
    });
    return good;
}

void PackedMoves::clear()
{
    std::vector<std::vector<char>>().swap(m_blocks);
    m_count       = 0;
    m_record_size = 0;
}

size_t PackedMoves::packed_bytes() const
{
    size_t bytes = 0;
    for (const std::vector<char> &block : m_blocks)
        bytes += block.size();
    return bytes;
}

} // namespace Slic3r
