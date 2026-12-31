#ifndef slic3r_GCode_PackedMoves_hpp_
#define slic3r_GCode_PackedMoves_hpp_

#include <cstddef>
#include <vector>

namespace Slic3r {

// A long list of equal records, squeezed without loss. The move list of a sliced plate runs to a gigabyte on a
// two day multicolour print and is only read again when the preview has to load that plate anew.
class PackedMoves
{
public:
    // False when it can't be squeezed. Nothing is stored then and the caller has to keep the records.
    bool pack(const void *records, size_t count, size_t record_size);
    // `records` needs room for size() records. False when the stored data doesn't open.
    bool unpack(void *records) const;
    void clear();

    bool   empty() const { return m_count == 0; }
    size_t size() const { return m_count; }
    size_t packed_bytes() const;

private:
    std::vector<std::vector<char>> m_blocks;
    size_t                         m_count{ 0 };
    size_t                         m_record_size{ 0 };
};

} // namespace Slic3r

#endif // slic3r_GCode_PackedMoves_hpp_
