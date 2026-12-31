#include "PlatePictureStore.hpp"

#include "PlateModel.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <exception>
#include <sstream>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/log/trivial.hpp>
#include <boost/uuid/name_generator_sha1.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

#include <wx/image.h>
#include <wx/imagpng.h>
#include <wx/log.h>

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr const char* SET_FILE         = "set.json";
constexpr const char* UNFINISHED       = ".new"; // behind the name of a set that is still being drawn
constexpr const char* FALLBACK_TITLE   = "Plate";
constexpr size_t      MAX_TITLE_LENGTH = 60;
constexpr double      STAGE_CURVE      = 1.5;

bool write_png(const fs::path& file, const PlateImage& image)
{
    // wxWidgets puts up a message box when a file can't be written, and the copy drawing in the background
    // then waits for an OK. A missing picture isn't worth that.
    const wxLogNull quiet;
    wxImage         picture(image.width, image.height, false);
    picture.SetAlpha();
    unsigned char* color = picture.GetData();
    unsigned char* alpha = picture.GetAlpha();
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) {
        std::copy_n(&image.rgba[i * 4], 3, color + i * 3);
        alpha[i] = image.rgba[i * 4 + 3];
    }
    // The handler itself, looking one up by type only works once the app has registered them.
    wxPNGHandler       png;
    wxFileOutputStream stream(wxString::FromUTF8(file.string()));
    return stream.IsOk() && png.SaveFile(&picture, stream, false) && stream.Close();
}

// In place of whatever was there. A crash in between leaves no picture, never a half one.
void move_in_place(const fs::path& fresh, const fs::path& folder)
{
    fs::create_directories(folder.parent_path());
    fs::remove_all(folder);
    fs::rename(fresh, folder);
}

fs::path unfinished(const fs::path& folder) { return folder.parent_path() / (folder.filename().string() + UNFINISHED); }

} // namespace

double plate_stage_height(int stage) { return std::pow(double(std::clamp(stage, 0, PlatePictureSet::STAGES)) / PlatePictureSet::STAGES, STAGE_CURVE); }

int plate_stage_at(double printed)
{
    int stage = 0;
    while (stage < PlatePictureSet::STAGES && plate_stage_height(stage + 1) <= printed + 1e-9)
        ++stage;
    return stage;
}

std::string plate_stage_file(int stage, PictureSize size) { return (size == PictureSize::Big ? "big" : "stage") + std::to_string(stage) + ".png"; }

bool draw_plate_set(const fs::path& folder, const PlateScene& scene, PlatePictureSet set, const std::atomic<bool>& cancelled, int first_stage)
{
    const fs::path fresh = unfinished(folder);
    try {
        set.bed    = scene.bed;
        set.height = scene.height();
        fs::remove_all(fresh);
        fs::create_directories(fresh);
        for (int stage = std::max(1, first_stage); stage <= PlatePictureSet::STAGES; ++stage) {
            if (!cancelled.load()) {
                const PlateImage big = draw_plate(scene, float(plate_stage_height(stage)) * set.height, 2 * PLATE_PICTURE_WIDTH, 2 * PLATE_PICTURE_HEIGHT);
                if (write_png(fresh / plate_stage_file(stage, PictureSize::Big), big) && write_png(fresh / plate_stage_file(stage), half_size(big)))
                    continue;
            }
            fs::remove_all(fresh);
            return false;
        }
        if (first_stage <= 1 && !write_plate_model(fresh / PLATE_MODEL_FILE, scene, cancelled))
            fs::remove(fresh / PLATE_MODEL_FILE); // not half of one, the pictures do without
        fs::ofstream(fresh / SET_FILE) << json{{"title", set.title}, {"source", set.source}, {"bed", {set.bed.x(), set.bed.y()}}, {"height", set.height}, {"plates", set.plates}, {"big", true}, {"model", first_stage <= 1}}
                                              .dump(-1, ' ', false, json::error_handler_t::replace);
        move_in_place(fresh, folder);
        return true;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Plate pictures: " << ex.what();
        boost::system::error_code ec;
        fs::remove_all(fresh, ec);
        return false;
    }
}

std::optional<PlatePictureSet> read_plate_set(const fs::path& folder)
{
    fs::ifstream file(folder / SET_FILE);
    if (!file)
        return std::nullopt;
    try {
        const json      saved = json::parse(file);
        PlatePictureSet set;
        set.title  = saved.at("title").get<std::string>();
        set.source = saved.at("source").get<std::string>();
        set.bed    = Vec2f(saved.at("bed").at(0).get<float>(), saved.at("bed").at(1).get<float>());
        set.height = saved.at("height").get<float>();
        set.plates = saved.at("plates").get<int>();
        set.has_big = saved.value("big", false);
        set.tried_model = saved.value("model", false);
        return set;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Plate pictures: a set couldn't be read: " << ex.what();
        return std::nullopt;
    }
}

bool is_up_to_date(const std::optional<PlatePictureSet>& set, const std::string& source) { return set && set->has_big && set->tried_model && set->source == source; }

bool copy_plate_set(const fs::path& from, const fs::path& to)
{
    boost::system::error_code ec;
    if (!fs::exists(from / SET_FILE, ec))
        return false;
    const fs::path fresh = unfinished(to);
    try {
        fs::remove_all(fresh);
        fs::create_directories(fresh);
        for (const fs::directory_entry& entry : fs::directory_iterator(from))
            fs::copy_file(entry.path(), fresh / entry.path().filename());
        move_in_place(fresh, to);
        return true;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Plate pictures: a set couldn't be copied: " << ex.what();
        fs::remove_all(fresh, ec);
        return false;
    }
}

std::string printer_file_title(const std::string& project, int plate, int plate_count)
{
    std::string title;
    for (const char c : project) {
        const bool plain = std::isalnum(static_cast<unsigned char>(c)) != 0 && static_cast<unsigned char>(c) < 0x80;
        if (plain || c == '-')
            title += c;
        else if (!title.empty() && title.back() != '_')
            title += '_';
        if (title.size() == MAX_TITLE_LENGTH)
            break;
    }
    while (!title.empty() && title.back() == '_')
        title.pop_back();
    if (title.empty())
        title = FALLBACK_TITLE;
    return plate_count > 1 ? title + "_plate" + std::to_string(plate) : title;
}

bool is_same_job(const std::string& reported, const std::string& title)
{
    std::string name = reported.substr(reported.find_last_of("/\\") + 1);
    for (const char* ending : {".3mf", ".gcode"})
        if (boost::iends_with(name, ending))
            name.resize(name.size() - std::string(ending).size());
    return !title.empty() && boost::iequals(name, title);
}

std::string file_stamp(const fs::path& file)
{
    boost::system::error_code ec;
    const auto                time = fs::last_write_time(file, ec);
    if (ec)
        return {};
    const auto size = fs::file_size(file, ec);
    return ec ? std::string() : std::to_string(time) + "-" + std::to_string(size);
}

fs::path PlatePictureStore::project(const std::string& file) const
{
    // Windows doesn't care about the case or the kind of slash, so the same file must not get two folders.
    std::string key = boost::to_lower_copy(file);
    std::replace(key.begin(), key.end(), '\\', '/');
    return m_root / "projects" / boost::uuids::to_string(boost::uuids::name_generator_sha1(boost::uuids::ns::url())(key));
}

void PlatePictureStore::keep_projects(const std::vector<std::string>& files) const
{
    std::vector<std::string> names;
    for (const std::string& file : files)
        names.push_back(project(file).filename().string());
    keep_only(m_root / "projects", names);
}

void PlatePictureStore::keep_queued(const std::vector<std::string>& jobs) const { keep_only(m_root / "queue", jobs); }

void PlatePictureStore::keep_runs(const std::vector<std::string>& ids) const
{
    std::vector<std::string> names;
    for (const std::string& id : ids)
        names.push_back(run(id).filename().string());
    keep_only(m_root / "runs", names);
}

void PlatePictureStore::keep_only(const fs::path& folder, const std::vector<std::string>& names)
{
    boost::system::error_code ec;
    std::vector<fs::path>     old;
    if (!fs::is_directory(folder, ec))
        return;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = it->path().filename().string();
        if (boost::ends_with(name, UNFINISHED)) // somebody may be drawing it right now
            name.resize(name.size() - std::string(UNFINISHED).size());
        if (std::find(names.begin(), names.end(), name) == names.end())
            old.push_back(it->path());
    }
    for (const fs::path& path : old) {
        fs::remove_all(path, ec);
        if (ec)
            BOOST_LOG_TRIVIAL(warning) << "Plate pictures: an old set couldn't be deleted: " << ec.message();
    }
}

PlatePictureWorker::PlatePictureWorker() : m_thread([this] { run(); }) {}

PlatePictureWorker::~PlatePictureWorker()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_closing.store(true);
        m_tasks.clear();
    }
    m_wake.notify_one();
    m_thread.join();
}

void PlatePictureWorker::add(Task task)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_tasks.push_back(std::move(task));
    }
    m_wake.notify_one();
}

void PlatePictureWorker::run()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        m_wake.wait(lock, [this] { return m_closing.load() || !m_tasks.empty(); });
        if (m_closing.load())
            return;
        Task task = std::move(m_tasks.front());
        m_tasks.pop_front();
        lock.unlock();
        try {
            task(m_closing);
        } catch (const std::exception& ex) {
            BOOST_LOG_TRIVIAL(error) << "Plate pictures: " << ex.what();
        }
        task = nullptr; // it may be the last to hold a model
        lock.lock();
    }
}

}} // namespace Slic3r::GUI
