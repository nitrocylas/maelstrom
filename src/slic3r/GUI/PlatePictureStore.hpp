#ifndef slic3r_GUI_PlatePictureStore_hpp_
#define slic3r_GUI_PlatePictureStore_hpp_

#include "PlatePicture.hpp"

#include <boost/filesystem/path.hpp>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace Slic3r { namespace GUI {

// Small for Home, where a dozen are on the page at once. Big is twice as wide, for the one on Device.
enum class PictureSize { Small, Big };

// A plate drawn at several heights, in a folder of its own. They are made once while a job is sliced, so
// showing how far a print is costs no more than loading another small file.
struct PlatePictureSet
{
    static constexpr int STAGES = 32;

    std::string title;  // the job's file name on the printer, without extension
    std::string source; // the project file it was drawn from and how that looked, see file_stamp()
    Vec2f       bed     = Vec2f(256.f, 256.f);
    float       height  = 0;
    bool        has_big = false; // older sets only have the small ones
    bool        tried_model = false; // whether a shape for the 3D view was asked for, a huge plate has none all the same
    int         plates  = 1; // in the project. With several, its name alone doesn't say what is printed
};

// How high a stage reaches, from 0 to 1. They lie closer together at the bottom, where flat parts are.
double      plate_stage_height(int stage);
// The last stage the print has finished, 0 for an empty bed.
int         plate_stage_at(double printed);
std::string plate_stage_file(int stage, PictureSize size = PictureSize::Small);

// False when it was cancelled or couldn't be written, `folder` is left as it was then. A set that only has to show
// the finished plate starts at its last stage.
bool draw_plate_set(const boost::filesystem::path& folder, const PlateScene& scene, PlatePictureSet set, const std::atomic<bool>& cancelled,
                    int first_stage = 1);
std::optional<PlatePictureSet> read_plate_set(const boost::filesystem::path& folder);
// Whether it still shows the project file as it is now.
bool is_up_to_date(const std::optional<PlatePictureSet>& set, const std::string& source);
bool copy_plate_set(const boost::filesystem::path& from, const boost::filesystem::path& to);

// The name a job gets on the printer. They differ in what they accept, plain letters work on all of them.
std::string printer_file_title(const std::string& project, int plate, int plate_count);
// Whether a printer's job is this one. Some report the folder and the extension, some don't.
bool        is_same_job(const std::string& reported, const std::string& title);
// Changes whenever the file does, empty when it isn't there.
std::string file_stamp(const boost::filesystem::path& file);

// <data_dir>/pictures: what each printer works on, what waits for it, and the projects he opened.
class PlatePictureStore
{
public:
    explicit PlatePictureStore(boost::filesystem::path root) : m_root(std::move(root)) {}

    boost::filesystem::path printer(const std::string& id) const { return m_root / "printers" / id; }
    boost::filesystem::path queued(const std::string& job) const { return m_root / "queue" / job; }
    boost::filesystem::path project(const std::string& file) const;
    boost::filesystem::path run(const std::string& id) const { return m_root / "runs" / (id + ".png"); } // one picture, for the history

    void keep_projects(const std::vector<std::string>& files) const;
    void keep_queued(const std::vector<std::string>& jobs) const;
    void keep_runs(const std::vector<std::string>& ids) const;

private:
    static void keep_only(const boost::filesystem::path& folder, const std::vector<std::string>& names);

    boost::filesystem::path m_root;
};

// Draws and copies one after another, so a copy of a set always waits for the set to be there.
class PlatePictureWorker
{
public:
    using Task = std::function<void(const std::atomic<bool>& cancelled)>;

    PlatePictureWorker();
    ~PlatePictureWorker(); // drops what hasn't started yet

    void add(Task task);

private:
    void run();

    std::mutex              m_mutex;
    std::condition_variable m_wake;
    std::deque<Task>        m_tasks;
    std::atomic<bool>       m_closing{false};
    std::thread             m_thread; // last, it uses all of the above
};

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_PlatePictureStore_hpp_
