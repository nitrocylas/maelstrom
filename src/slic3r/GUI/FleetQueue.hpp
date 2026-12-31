#ifndef slic3r_FleetQueue_hpp_
#define slic3r_FleetQueue_hpp_

#include "slic3r/Fleet/FleetTypes.hpp"
#include "slic3r/Fleet/SliceNotes.hpp"

#include <cstddef>
#include <ctime>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

// A sliced job that waits for its printer. It has all a start needs, because the project it came
// from may be closed by then.
struct QueuedJob
{
    std::string                         id;             // made by the queue, and the name of its file
    std::string                         printer;
    std::string                         printer_preset; // what it was sliced for
    std::string                         title;          // file name on the printer, without extension
    std::string                         project;        // the file it was sliced from, for the history. Empty when never saved
    int                                 plate = 1;
    bool                                is_3mf = false;
    bool                                level_bed = true;
    int                                 project_filament_count = 0;
    int                                 seconds = 0;
    double                              grams = 0;
    double                              waste_grams = -1;
    int                                 filament_changes = -1;
    std::vector<Fleet::ProjectFilament> filaments;
    std::vector<Fleet::SlotAssignment>  assignments;   // the pairing he saw when he queued it
    int                                 copies = 1;    // how often it still has to be printed, one start each
    std::string                         bed_type;      // the build plate it was sliced for, empty when not known
    Fleet::SliceNotes                   notes;
    bool                                blind = false; // the printer didn't say what was loaded then
};

// Follows a job that just left the queue until its first layer. The H2C takes a job and pauses a minute later when it
// finds the wrong build plate, and by then the job was gone.
class FirstLayerWatch
{
public:
    enum class Found {
        Waiting,
        Gone,   // it prints, or nobody can tell any more. A lost job is better than one printed twice
        Stopped // the printer is free again and nothing was printed
    };

    // `seconds` is the slicer's estimate for the whole print.
    FirstLayerWatch(std::string title, int seconds) : m_title(std::move(title)), m_seconds(seconds) {}
    Found observe(const Fleet::PrinterStatus& status, std::time_t now);

private:
    std::string                m_title;
    int                        m_seconds = 0;
    std::optional<std::time_t> m_waited; // when it was last seen on this job without a layer
    std::optional<std::time_t> m_free;   // since when it is free again
};

// What prints next on each printer. Kept in <folder>/queue.json with the sliced files next to it,
// so it survives a restart. It only keeps things: FleetJobs starts them, on his click.
// A second window uses the same folder, so every change reads the file again first.
class FleetQueue
{
public:
    static constexpr int         MAX_COPIES = 99;
    static constexpr std::size_t MAX_JOBS = 10; // per printer, sliced files can be hundreds of megabytes

    explicit FleetQueue(std::string folder);

    // Once, at the start. Also deletes sliced files a crash left behind. A missing file is an empty
    // queue, a damaged one is put aside.
    bool load(std::string& error);

    std::vector<QueuedJob> jobs(const std::string& printer) const; // the next one first

    // Moves `gcode_path` into the queue's folder. It stays where it was when this fails.
    bool add(QueuedJob job, const std::string& gcode_path, std::string& error);
    bool move(const std::string& id, int to, std::string& error); // to: the place in its printer's queue, from 0
    bool remove(const std::string& id, std::string& error);       // and its file. Fine if it's gone already
    // One copy went out. The job leaves with its last one, `left` is what still waits.
    // `keep_file` leaves the file of the last one for give_back(), or for drop_file() when it isn't needed.
    bool take_copy(const std::string& id, int& left, std::string& error, bool keep_file = false);
    // That copy wasn't printed, so it is the next one again. Starting it is still up to him.
    bool give_back(QueuedJob job, std::string& error);
    void drop_file(const QueuedJob& job); // unless the job is still listed
    bool clear(const std::string& printer, std::string& error);

    std::string path_of(const QueuedJob& job) const;
    // Why this job can't be printed any more, empty when it can.
    std::string problem_with(const QueuedJob& job, const std::string& printer_preset) const;

private:
    bool read(std::string& error);
    bool save(std::string& error) const;
    bool replace_jobs(std::vector<QueuedJob> jobs, std::string& error);
    void delete_file(const QueuedJob& job) const;
    void delete_orphans() const;

    std::string            m_folder;
    std::string            m_path;
    std::vector<QueuedJob> m_jobs; // of all printers, only the order within one of them means something
};

}} // namespace Slic3r::GUI

#endif // slic3r_FleetQueue_hpp_
