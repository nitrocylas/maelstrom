#include "PrintAlbum.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

namespace Slic3r::Fleet {

namespace fs = boost::filesystem;

namespace {

constexpr const char* NOW       = "now";
constexpr const char* SPAGHETTI = "spaghetti";
constexpr const char* FINE      = "fine";
constexpr const char* UNSURE    = "unsure"; // prints he said nothing about, to be looked through some day
constexpr const char* JOB_FILE  = "job.txt";
constexpr const char* MARK_FILE = "mark.txt";
constexpr const char* JPEG      = ".jpg";

constexpr std::time_t GOES_ON_FOR     = 30 * 60;
constexpr size_t      FINE_PER_PRINT  = 8; // a good print looks the same for hours
constexpr size_t      MOST_IN_A_KIND  = 400;

std::string read_file(const fs::path& path)
{
    boost::nowide::ifstream in(path.string(), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void write_file(const fs::path& path, const std::string& content)
{
    fs::create_directories(path.parent_path());
    boost::nowide::ofstream out(path.string(), std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    if (!out)
        throw std::runtime_error("couldn't write " + path.string());
}

fs::path jpeg_at(const fs::path& folder, std::time_t taken) { return folder / (std::to_string(taken) + JPEG); }

std::vector<std::time_t> times_in(const fs::path& folder)
{
    std::vector<std::time_t>  times;
    boost::system::error_code ignored;
    for (fs::directory_iterator file(folder, ignored), end; file != end; file.increment(ignored)) {
        const std::string name = file->path().stem().string();
        if (file->path().extension() == JPEG && !name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; }))
            times.push_back(std::time_t(std::stoll(name)));
    }
    std::sort(times.begin(), times.end());
    return times;
}

std::vector<std::time_t> spread(const std::vector<std::time_t>& times, size_t count)
{
    if (times.size() <= count)
        return times;
    std::vector<std::time_t> chosen;
    for (size_t i = 0; i < count; ++i)
        chosen.push_back(times[i * (times.size() - 1) / (count - 1)]);
    return chosen;
}

void copy_into(const fs::path& from, const fs::path& to, const std::vector<std::time_t>& times)
{
    if (times.empty())
        return;
    fs::create_directories(to);
    for (const std::time_t taken : times)
        fs::copy_file(jpeg_at(from, taken), jpeg_at(to, taken), fs::copy_options::overwrite_existing);
    const std::vector<std::time_t> all = times_in(to);
    for (size_t i = 0; i + MOST_IN_A_KIND < all.size(); ++i)
        fs::remove(jpeg_at(to, all[i]));
}

} // namespace

PrintAlbum::PrintAlbum(fs::path folder) : m_folder(std::move(folder)) {}

fs::path PrintAlbum::folder_of(const std::string& printer, const char* kind) const { return m_folder / printer / kind; }

void PrintAlbum::begin(const std::string& printer, const std::string& job_name, bool is_surely_new, std::time_t now)
{
    const std::vector<std::time_t> times = pictures(printer);
    if (!is_surely_new && job(printer) == job_name && !times.empty() && now - times.back() < GOES_ON_FOR)
        return;
    put_away(printer);
    write_file(folder_of(printer, NOW) / JOB_FILE, job_name);
}

void PrintAlbum::put_away(const std::string& printer)
{
    const fs::path    now  = folder_of(printer, NOW);
    const std::time_t mark_at = marked(printer);
    std::string       error;
    if (mark_at >= 0)
        mark(printer, mark_at, error); // again, the print may have gone on after he marked it
    else
        copy_into(now, folder_of(printer, UNSURE), spread(times_in(now), FINE_PER_PRINT));
    fs::remove_all(now);
}

void PrintAlbum::add(const std::string& printer, const std::string& jpeg, std::time_t now)
{
    const fs::path                 folder = folder_of(printer, NOW);
    const std::vector<std::time_t> times  = times_in(folder);
    if (jpeg.empty() || (!times.empty() && now <= times.back()))
        return;
    if (!times.empty()) {
        const std::time_t spacing = std::max(SPACING, (times.back() - times.front()) / std::time_t(MOST_PICTURES));
        // The pictures come every minute or so, not to the second.
        if (now - times.back() < spacing * 3 / 4)
            return;
    }
    if (times.size() >= MOST_PICTURES)
        for (size_t i = 1; i + 1 < times.size(); i += 2)
            fs::remove(jpeg_at(folder, times[i]));
    write_file(jpeg_at(folder, now), jpeg);
}

std::string PrintAlbum::job(const std::string& printer) const { return read_file(folder_of(printer, NOW) / JOB_FILE); }

std::vector<std::time_t> PrintAlbum::pictures(const std::string& printer) const { return times_in(folder_of(printer, NOW)); }

std::string PrintAlbum::picture(const std::string& printer, std::time_t taken) const { return read_file(jpeg_at(folder_of(printer, NOW), taken)); }

std::time_t PrintAlbum::marked(const std::string& printer) const
{
    const std::string text = read_file(folder_of(printer, NOW) / MARK_FILE);
    try {
        return text.empty() ? -1 : std::time_t(std::stoll(text));
    } catch (const std::exception&) {
        return -1;
    }
}

bool PrintAlbum::mark(const std::string& printer, std::time_t first_bad, std::string& error)
{
    const fs::path                 now   = folder_of(printer, NOW);
    const std::vector<std::time_t> times = times_in(now);
    if (times.empty() || (first_bad != 0 && !std::binary_search(times.begin(), times.end(), first_bad))) {
        error = "That picture isn't there any more.";
        return false;
    }
    try {
        // He may have changed his mind.
        for (const char* kind : {SPAGHETTI, FINE})
            for (const std::time_t taken : times)
                fs::remove(jpeg_at(folder_of(printer, kind), taken));
        const auto bad = first_bad == 0 ? times.end() : std::lower_bound(times.begin(), times.end(), first_bad);
        copy_into(now, folder_of(printer, FINE), spread({times.begin(), bad}, FINE_PER_PRINT));
        copy_into(now, folder_of(printer, SPAGHETTI), {bad, times.end()});
        write_file(now / MARK_FILE, std::to_string(first_bad));
        return true;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: marking the pictures of a print failed: " << ex.what();
        error = "The pictures couldn't be saved.";
        return false;
    }
}

void PrintAlbum::keep_as_fine(const std::string& printer, const std::string& jpeg, std::time_t now)
{
    if (!jpeg.empty())
        write_file(jpeg_at(folder_of(printer, FINE), now), jpeg);
}

} // namespace Slic3r::Fleet
