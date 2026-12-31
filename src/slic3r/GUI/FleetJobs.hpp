#ifndef slic3r_FleetJobs_hpp_
#define slic3r_FleetJobs_hpp_

#include "FleetPairing.hpp"
#include "FleetQueue.hpp"
#include "PlateFingerprint.hpp"
#include "PlatePictureStore.hpp"
#include "PrintHistory.hpp"
#include "slic3r/Fleet/FilamentMatcher.hpp"
#include "slic3r/Fleet/FleetService.hpp"
#include "slic3r/Fleet/FleetSlicer.hpp"
#include "slic3r/Fleet/NozzleSides.hpp"
#include "slic3r/Fleet/SliceNotes.hpp"
#include "slic3r/Fleet/SpoolShelf.hpp"

#include <nlohmann/json_fwd.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

class Plater;

// Takes the open project to several printers at once: slices it again for each of them, pairs the
// colours with what is loaded, waits for the user to look at that, then uploads. One job per
// printer. Owned by the app and not by the Fleet page, so slicing goes on while he is on another
// tab. Everything here is for the UI thread; the slicing and the uploads run elsewhere and report back.
class FleetJobs
{
public:
    // Gets the page's `job`, `queue` and `error` messages, see docs/HLSD/fleet.md.
    using Listener = std::function<void(const nlohmann::json& message)>;

    FleetJobs(Fleet::FleetService& service, const std::string& queue_folder, const std::string& picture_folder);
    ~FleetJobs(); // ends running slices and waits for them

    FleetJobs(const FleetJobs&)            = delete;
    FleetJobs& operator=(const FleetJobs&) = delete;

    void set_listener(Listener listener) { m_listener = std::move(listener); }
    // Hears the same as the Fleet page, whether that is open or not.
    void set_phone_listener(Listener listener) { m_phone_listener = std::move(listener); }
    // A `job.` or `queue.` message from the Fleet page or the phone. False for one that isn't about jobs.
    bool handle(const std::string& type, const nlohmann::json& message);
    // Tells a page that was just opened about every job that is still going.
    void repeat_all();

    // Says for every printer that answers whether it could take this plate as it is loaded now.
    // Nothing is sliced for that, so the review after slicing still has the last word.
    void check(int plate); // plates count from 1
    void prepare(const std::vector<std::string>& printers, int plate);
    void assign(const std::string& printer, int filament, int unit, int index);
    void send(const std::vector<std::string>& printers, bool start, bool level_bed);
    void cancel(const std::string& printer);

    // Keeps jobs that were reviewed until their printer is free.
    // `copies` says how often each prints it, by printer id. Once when it isn't in there.
    void add_to_queue(const std::vector<std::string>& printers, bool level_bed, const std::map<std::string, int>& copies = {});
    // His "Bed is clear, start", the only way a queued job ever starts. `id` is the job he saw next to
    // the button. When other filament is loaded by now it becomes a review instead.
    void start_queued(const std::string& printer, const std::string& id);
    void move_queued(const std::string& printer, const std::string& id, int to);
    void remove_queued(const std::string& printer, const std::string& id);
    // The printer was taken off the list.
    void forget(const std::string& printer);
    nlohmann::json queue_json(const Fleet::PrinterRecord& record) const;

    // A spool may have been swapped while the job waits for its review.
    void printer_changed(const std::string& printer);
    // He may have changed the plate in Prepare since these were sliced.
    void repeat_reviews();

    // A file is on its way to that printer, which can't listen to anything else until it has arrived.
    bool is_sending(const std::string& printer) const;
    // What closing the app would stop: the printer's name and what its job is doing. Jobs that wait
    // for a review are left out, nothing is running for them.
    std::vector<std::pair<std::string, std::string>> running() const;

    // What each printer works on and what he opened lately, to look at.
    const PlatePictureStore& pictures() const { return m_pictures; }
    // The folder with the picture of the job that printer waits for, empty until it is drawn.
    std::string look_folder(const std::string& printer) const;
    // Draws the most colourful plate of the open project for the list on Home, unless it has been since the file changed.
    void draw_project(Plater& plater, const std::string& file, std::function<void()> done);
    // The same for project files that aren't open, one after another in a child process. `done` comes after each.
    void draw_project_files(const std::vector<std::string>& files, std::function<void()> done);

    // What was printed with which project.
    PrintLog& print_log() { return *m_print_log; }

    // All his filament. What a print took comes off by itself when it is over.
    Fleet::SpoolShelf& shelf() { return m_shelf; }
    // From reading it at the start, until a page shows it.
    std::string take_shelf_error() { return std::exchange(m_shelf_error, {}); }

    // What the page shows about the open project, null when there is nothing to print.
    static nlohmann::json project_json();

private:
    enum class Stage { Waiting, Slicing, Review, Uploading, Starting, Done, Failed, Cancelled, Queued };

    class TempFolder;

    struct Job
    {
        uint64_t                           serial = 0; // tells a late answer for a replaced job apart
        std::string                        printer;
        Stage                              stage    = Stage::Waiting;
        double                             progress = 0;
        std::string                        error;
        std::string                        title; // file name on the printer, without extension
        std::string                        printer_preset; // what it was sliced for
        std::string                        project_file; // what he has open, for the history. `project` is a copy of it
        std::string                        bed_type; // the build plate it was sliced for, as curr_bed_type spells it
        std::string                        bed_seen; // the one the printer last saw, see PrinterStatus
        std::optional<unsigned>            prepare_slice; // which slice Prepare showed then, empty when it had none
        std::optional<PlateFingerprint>    sliced_plate; // not there for a queued job, that one stays as he queued it
        bool                               told_outdated = false; // the page has it, and asks him before it sends
        std::string                        queued; // its id in the queue, where it stays until the printer has it
        Fleet::SliceRequest                request;
        Fleet::SliceOutput                 output;
        Fleet::MatchResult                 match;
        std::vector<Fleet::FilamentSlot>   slots; // what `match` was made for
        bool                               slots_known = false; // same as in the status `slots` came from
        Fleet::SliceNotes                  notes;
        std::shared_ptr<const PlateScene>  scene; // not there for a queued job
        std::string                        look;  // the folder with its picture in the loaded colours, empty until it is drawn
        std::string                        look_colors; // what that was drawn in, or is being
        std::set<int>                      picked_by_hand;      // filaments he gave a slot himself
        bool                               start = false;       // it was sent to be printed, not just stored
        int                                project_filament_count = 0;
        std::shared_ptr<TempFolder>        folder;
        std::shared_ptr<TempFolder>        project; // the saved project, shared by all jobs of one go
        std::shared_ptr<TempFolder>        drawn;   // its plate as pictures, the same. Not there for a queued job
        std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    };

    struct Slice
    {
        uint64_t                           serial = 0;
        std::thread                        thread;
        std::shared_ptr<std::atomic<bool>> cancelled;
    };

    static const char* to_key(Stage stage);

    Job*  find(const std::string& printer);
    Job*  find(uint64_t serial);
    bool  is_heard() const { return m_listener || m_phone_listener; }
    void  tell(const nlohmann::json& message) const;
    void  report(Job& job);
    static bool is_outdated(const Job& job); // he changed the plate since
    // True once per change, when the page didn't know about it and so couldn't ask him.
    bool  must_ask_first(Job& job);
    // For a printer without a job. The page shows one as soon as he asks for it and waits for an answer.
    void  report_no_job(const std::string& printer, Stage stage, const std::string& error = {});
    void  complain(const std::string& printer, const std::string& message);
    void  report_queue(const std::string& printer);
    std::optional<Fleet::PrinterRecord> find_record(const std::string& printer) const;
    // Deletes the files and forgets the job, unless nobody has seen yet that it failed.
    void  end(Job& job, Stage stage, const std::string& error = {});
    // Fills in what slicing needs, except for the project file that all jobs of one go share.
    bool  set_up(Job& job, const Fleet::PrinterRecord& record, int plate, std::shared_ptr<TempFolder>& project, std::string& error);
    void  match(Job& job, const Fleet::PrinterStatus& status);
    void  start_waiting();
    void  slice(Job& job);
    void  on_sliced(uint64_t serial, const Fleet::SliceOutput& output);
    void  on_progress(uint64_t serial, Stage stage, double progress);
    void  on_sent(uint64_t serial, const Fleet::Result& result, StartProblem problem);
    // The printer starts on it now, so Home can show it on that printer's bed.
    void  keep_picture(const Job& job);
    void  log_start(const Job& job);
    void  take_from_queue(const std::string& printer, const std::string& queued);
    // Puts a job that stopped before its first layer back in the queue. It never starts it.
    void  follow_taken(const std::string& printer, const Fleet::PrinterStatus& status);
    void  let_go(const std::string& printer); // that job won't come back, so its files can go
    void  delete_queued_pictures(const std::string& queued);
    // The printer says it prints this. Maybe it is a job whose start nobody could confirm.
    void  on_running(const std::string& printer, const std::string& job_name);
    double grams_left(const std::string& printer, const Fleet::FilamentSlot& slot) const; // negative when nobody knows
    void  count_spools();
    // Draws it in the colours of the spools it would be printed with now.
    void  draw_look(Job& job);
    void  remember_colors(const Job& job);
    bool  put_in_queue(Job& job, bool level_bed, int copies, std::string& error);
    void  set_up_queued(Job& job, const QueuedJob& queued);
    bool  upload(Job& job, bool start, bool level_bed, std::string& error);
    // From any thread. Dropped if this object is gone by the time the UI thread gets to it.
    static void post_to_ui(const std::weak_ptr<FleetJobs*>& self, std::function<void(FleetJobs&)> fn);

    Fleet::FleetService&                 m_service;
    Listener                             m_listener; // the Fleet page, while it is open
    Listener                             m_phone_listener;
    std::map<std::string, Job>           m_jobs; // by printer id
    // The start went out, but the printer wasn't seen beginning in time. Forgotten, such a job stayed in the queue to be
    // printed a second time.
    struct MaybeStarted
    {
        Job                                   job;
        std::chrono::steady_clock::time_point until;
    };
    std::map<std::string, MaybeStarted>  m_maybe_started; // by printer id
    std::map<std::string, std::vector<Fleet::HeadWish>> m_head_wishes; // by printer id, until that job goes out
    struct Taken
    {
        QueuedJob       job;
        FirstLayerWatch watch;
    };
    std::map<std::string, Taken>         m_taken; // left the queue but hasn't printed a layer yet, by printer id
    FleetQueue                           m_queue;
    std::shared_ptr<PrintLog>            m_print_log; // the printers' threads write to it too
    std::string                          m_log_error; // from reading it at the start, until a page shows it
    Fleet::SpoolShelf                    m_shelf;
    std::string                          m_shelf_error;
    std::string                          m_colors_path;
    Fleet::ColorMemory                   m_colors; // what he printed which colour with
    std::string                          m_queue_error; // from reading it at the start, until a page shows it
    std::vector<Slice>                   m_slices;
    uint64_t                             m_last_serial = 0;
    std::shared_ptr<FleetJobs*>          m_self;
    PlatePictureStore                    m_pictures;
    std::set<std::string>                m_tried_to_draw; // file stamps, so one that can't be drawn isn't tried all day
    PlatePictureWorker                   m_picture_worker;
};

}} // namespace Slic3r::GUI

#endif // slic3r_FleetJobs_hpp_
