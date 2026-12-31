#ifndef slic3r_GUI_PrintHistory_hpp_
#define slic3r_GUI_PrintHistory_hpp_

#include "slic3r/Fleet/FleetTypes.hpp"
#include "slic3r/Fleet/SliceNotes.hpp"
#include "slic3r/Fleet/SpoolShelf.hpp"

#include <ctime>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

enum class RunEnd { Printing, Done, Stopped };

// One colour of a print.
struct RunFilament
{
    std::string material;
    std::string color; // of the spool it was printed with, or the project's when that isn't known
    double      grams = 0;
    std::string spool; // Spool::id, empty when that slot had none of his listed spools
};

// One print that was started from here.
struct PrintRun
{
    std::string id;
    std::string project; // the project file, empty when it was never saved
    std::string title;   // the job's file name on the printer, without extension
    std::string printer; // its id
    std::string printer_name; // as it was then, he may remove the printer later
    double      grams    = 0;
    std::time_t started  = 0;
    std::time_t ended    = 0;
    double      progress = 0; // 0..1, where it got to
    RunEnd      end      = RunEnd::Printing;
    bool        seen     = false; // the printer said it works on it
    int         seconds  = 0; // as the slicer estimated it
    std::vector<RunFilament> filaments;
    Fleet::SliceNotes        notes; // empty for old ones
    bool        counted  = false; // taken off his spools
    bool        bad      = false; // it finished but he says it came out wrong, no printer knows that
    std::string remark;

    bool worked() const { return end == RunEnd::Done && !bad; }
};

// What was printed on which printer and how that went, for the Project page. Knows only prints that went out from
// Maelstrom: what a printer does otherwise belongs to no project. No window and no thread in here.
class PrintHistory
{
public:
    void start(PrintRun run);
    // True when there is something new worth saving.
    bool observe(const std::string& printer, const Fleet::PrinterStatus& status, std::time_t now);
    // The newest first.
    std::vector<PrintRun> of_project(const std::string& project, std::size_t most) const;

    std::vector<PrintRun> latest(std::size_t most) const;
    std::optional<PrintRun> find(const std::string& id) const;
    // For one that failed the last one of the same thing that worked, and the other way round. On the same printer
    // when there is one, settings for another machine differ anyway.
    std::optional<PrintRun> counterpart(const std::string& id) const;
    bool judge(const std::string& id, bool bad, const std::string& remark);
    // What prints that are over by now took from his spools. Every print is only handed out once.
    std::vector<Fleet::SpoolUse> take_uncounted();

    // A file that isn't there is an empty history, a broken one is an error and leaves it empty.
    bool load(const std::string& path, std::string& error);
    bool save(const std::string& path, std::string& error) const;
    // Puts runs in front that couldn't be read when the app started.
    void add_older(PrintHistory older);

private:
    static void finish(PrintRun& run, RunEnd end, std::time_t now);
    PrintRun*   running_on(const std::string& printer);

    std::vector<PrintRun> m_runs; // the oldest first
};

// The history in its file. Printers report on their own threads, the page asks on the UI thread.
class PrintLog
{
public:
    explicit PrintLog(std::string path);

    void start(PrintRun run);
    bool observe(const std::string& printer, const Fleet::PrinterStatus& status);
    std::vector<PrintRun> of_project(const std::string& project, std::size_t most) const;
    std::vector<PrintRun> latest(std::size_t most) const;
    std::optional<PrintRun> find(const std::string& id) const;
    std::optional<PrintRun> counterpart(const std::string& id) const;
    bool judge(const std::string& id, bool bad, const std::string& remark);
    std::vector<Fleet::SpoolUse> take_uncounted();
    // What was wrong with the file when it was read, once.
    std::string take_error();

private:
    // False while another program holds the file. Nothing is written until it could be read, a new list would replace it.
    bool read(int tries);
    void save();

    const std::string  m_path;
    mutable std::mutex m_mutex;
    bool               m_was_read = false;
    std::string        m_error;
    PrintHistory       m_history;
};

const char* to_key(RunEnd end);

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_PrintHistory_hpp_
