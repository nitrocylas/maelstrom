#pragma once

// The camera pictures of the last print of every printer, so he can show the watch what it missed: "here it
// started". What he marked is kept for teaching the detector, everything else makes room for the next print.
// Only files on this PC.

#include <ctime>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>

namespace Slic3r::Fleet {

// Not safe to use from two threads at once.
class PrintAlbum
{
public:
    static constexpr std::time_t SPACING       = 60; // seconds between two pictures, more in a long print
    static constexpr size_t      MOST_PICTURES = 120;

    explicit PrintAlbum(boost::filesystem::path folder);

    // `is_surely_new` when the print was seen starting. Without it an album of the same job that ended a moment ago
    // goes on, which is what happens when the app was closed and opened during a print.
    void begin(const std::string& printer, const std::string& job, bool is_surely_new, std::time_t now);
    void add(const std::string& printer, const std::string& jpeg, std::time_t now);

    std::string              job(const std::string& printer) const;
    std::vector<std::time_t> pictures(const std::string& printer) const; // when they were taken, oldest first
    std::string              picture(const std::string& printer, std::time_t taken) const; // a JPEG, empty without

    // From this picture on there is spaghetti. Zero: there never was any. Can be changed until the next print.
    bool mark(const std::string& printer, std::time_t first_bad, std::string& error);
    // -1 when he hasn't said anything.
    std::time_t marked(const std::string& printer) const;

    // A false alarm is the best lesson of all.
    void keep_as_fine(const std::string& printer, const std::string& jpeg, std::time_t now);

private:
    boost::filesystem::path folder_of(const std::string& printer, const char* kind) const;
    void                    put_away(const std::string& printer);

    const boost::filesystem::path m_folder;
};

} // namespace Slic3r::Fleet
