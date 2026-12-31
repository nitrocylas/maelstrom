// Runs our own exe as a command line slicer, so a plate can be sliced for another printer
// while the open project stays as it is. The command line itself lives in src/OrcaSlicer.cpp.

#include "FleetSlicer.hpp"
#include "NozzleSides.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/GCodeStatistics.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <sstream>
#include <utility>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <nlohmann/json.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <boost/nowide/convert.hpp>
#else
#include "slic3r/Utils/BoostProcessCompat.hpp"
#include <poll.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace fs = boost::filesystem;

namespace Slic3r::Fleet {

namespace {

constexpr const char* GCODE_3MF_NAME  = "plate.gcode.3mf";
constexpr const char* STDERR_NAME     = "slicer_errors.txt";
constexpr const char* SLICE_INFO_PATH = "Metadata/slice_info.config";

// The child prints its percentages at this log level and no lower.
constexpr int    CHILD_LOG_LEVEL     = 4;
constexpr const char* PERCENT_MARK   = "percent=";
// These come out of src/OrcaSlicer.cpp and Print.cpp. The second one covers both kinds of slicing warnings.
constexpr const char* WARNING_MARKS[] = {"got warnings: ", "slicing warnings: "};
constexpr const char* NO_CHECK_MARK   = ", no_check=";
constexpr const char* UNPRIMED_TEXT   = "too little room to prime";
constexpr const char* CONFLICT_MARK   = "gcode path conflicts found between ";
constexpr const char* TOWER_NAME      = "WipeTower and ";
// Writing the files still comes after the slicer says 100.
constexpr double SLICING_SHARE       = 0.95;
constexpr int    CHILD_POLL_MS       = 50;
constexpr size_t READ_CHUNK          = 64 * 1024;
constexpr size_t MAX_LINE_LENGTH     = 4 * 1024;
constexpr size_t MAX_ERROR_TAIL      = 8 * 1024;
constexpr size_t MAX_ERROR_SHOWN     = 400;
constexpr size_t MAX_SLICE_INFO_SIZE = 4 * 1024 * 1024;

// Each slice uses every core anyway and can take gigabytes on a big plate.
constexpr size_t   MAX_SLICES          = 2;
// Two jobs of one go start in the same moment, when the first one has barely asked for any memory.
// So this has to be enough for both.
constexpr uint64_t SECOND_SLICE_MEMORY = 6ull * 1024 * 1024 * 1024;

// Backslashes would be read as escapes by the ";" separated list options.
std::string forward_slashes(std::string path)
{
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

nlohmann::json read_preset(const std::string& path)
{
    boost::nowide::ifstream in(path);
    nlohmann::json          preset = nlohmann::json::parse(in, nullptr, false);
    return preset.is_object() ? preset : nlohmann::json::object();
}

std::string first_text(const nlohmann::json& preset, const char* key)
{
    const auto it = preset.find(key);
    if (it == preset.end())
        return {};
    if (it->is_string())
        return it->get<std::string>();
    if (it->is_array() && !it->empty() && it->front().is_string())
        return it->front().get<std::string>();
    return {};
}

// Follows the child's log. One progress line looks like "... percent=45, warning_step=-1, message=..."
class LogReader
{
public:
    explicit LogReader(const std::function<void(double)>& report) : m_report(report) {}

    void feed(const char* data, size_t size)
    {
        for (size_t i = 0; i < size; ++i) {
            if (data[i] == '\n') {
                read_line();
                m_line.clear();
            } else if (m_line.size() < MAX_LINE_LENGTH)
                m_line += data[i];
        }
    }

    const std::vector<std::string>& warnings() const { return m_warnings; }
    const std::string&              conflict() const { return m_conflict; }

private:
    void read_line()
    {
        if (std::string conflict = read_conflict(m_line); !conflict.empty()) {
            m_conflict = std::move(conflict);
            return;
        }
        if (std::string warning = read_warning(m_line); !warning.empty()) {
            if (std::find(m_warnings.begin(), m_warnings.end(), warning) == m_warnings.end())
                m_warnings.push_back(std::move(warning));
            return;
        }
        const size_t at = m_line.find(PERCENT_MARK);
        if (at == std::string::npos)
            return;
        const int percent = std::atoi(m_line.c_str() + at + std::char_traits<char>::length(PERCENT_MARK));
        // Warnings come with -1, and supports restart the count for a moment.
        if (percent <= m_percent || percent > 100)
            return;
        m_percent = percent;
        if (m_report)
            m_report(SLICING_SHARE * percent / 100.0);
    }

    const std::function<void(double)>& m_report;
    std::string                        m_line;
    std::string                        m_conflict;
    std::vector<std::string>           m_warnings;
    int                                m_percent = 0;
};

struct ChildResult
{
    bool        started = false;
    int         exit_code = 0;
    std::string start_error;
};

#ifdef _WIN32

struct HandleCloser
{
    void operator()(HANDLE handle) const
    {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
            ::CloseHandle(handle);
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

// The way CommandLineToArgvW takes it apart again: backslashes only count in front of a quote.
std::wstring quoted(const std::wstring& argument)
{
    if (!argument.empty() && argument.find_first_of(L" \t\"") == std::wstring::npos)
        return argument;
    std::wstring out         = L"\"";
    size_t       backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        out.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        out += c;
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');
    return out + L'"';
}

std::string windows_error()
{
    return "Windows error " + std::to_string(::GetLastError());
}

// Two slices can start at the same moment. Without an explicit list each child would also
// inherit the other one's pipe, and neither pipe would ever report its end.
class InheritedHandles
{
public:
    explicit InheritedHandles(std::vector<HANDLE> handles) : m_handles(std::move(handles))
    {
        SIZE_T size = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        m_buffer.resize(size);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(m_buffer.data());
        if (!::InitializeProcThreadAttributeList(list, 1, 0, &size))
            return;
        m_list = list;
        m_ok   = ::UpdateProcThreadAttribute(m_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, m_handles.data(),
                                             m_handles.size() * sizeof(HANDLE), nullptr, nullptr) != 0;
    }
    ~InheritedHandles()
    {
        if (m_list != nullptr)
            ::DeleteProcThreadAttributeList(m_list);
    }
    InheritedHandles(const InheritedHandles&)            = delete;
    InheritedHandles& operator=(const InheritedHandles&) = delete;

    bool                         ok() const { return m_ok; }
    LPPROC_THREAD_ATTRIBUTE_LIST get() const { return m_list; }

private:
    std::vector<HANDLE>          m_handles;
    std::vector<char>            m_buffer;
    LPPROC_THREAD_ATTRIBUTE_LIST m_list = nullptr;
    bool                         m_ok   = false;
};

void drain(HANDLE pipe, std::vector<char>& chunk, LogReader& output)
{
    DWORD waiting = 0;
    while (::PeekNamedPipe(pipe, nullptr, 0, nullptr, &waiting, nullptr) && waiting > 0) {
        DWORD read = 0;
        if (!::ReadFile(pipe, chunk.data(), std::min<DWORD>(waiting, DWORD(chunk.size())), &read, nullptr) || read == 0)
            return;
        output.feed(chunk.data(), read);
    }
}

ChildResult run_child(const std::string& exe_path, const std::vector<std::string>& arguments, const fs::path& stderr_path,
                      LogReader& output, const std::atomic<bool>& cancelled)
{
    ChildResult result;

    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE              read_end = nullptr, write_end = nullptr;
    if (!::CreatePipe(&read_end, &write_end, &inheritable, DWORD(READ_CHUNK))) {
        result.start_error = windows_error();
        return result;
    }
    UniqueHandle out_read(read_end), out_write(write_end);
    ::SetHandleInformation(out_read.get(), HANDLE_FLAG_INHERIT, 0);

    UniqueHandle err(::CreateFileW(stderr_path.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inheritable, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
    UniqueHandle in(::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, OPEN_EXISTING, 0, nullptr));
    if (err.get() == INVALID_HANDLE_VALUE || in.get() == INVALID_HANDLE_VALUE) {
        result.start_error = windows_error();
        return result;
    }

    // Closing the job ends the child, and Windows closes it for us even if this app crashes.
    UniqueHandle                         job(::CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        result.start_error = windows_error();
        return result;
    }

    InheritedHandles handles({out_write.get(), err.get(), in.get()});
    if (!handles.ok()) {
        result.start_error = windows_error();
        return result;
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb          = sizeof(startup);
    startup.StartupInfo.dwFlags     = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.StartupInfo.hStdInput   = in.get();
    startup.StartupInfo.hStdOutput  = out_write.get();
    startup.StartupInfo.hStdError   = err.get();
    startup.lpAttributeList         = handles.get();

    const std::wstring exe     = boost::nowide::widen(exe_path);
    std::wstring       command = quoted(exe);
    for (const std::string& argument : arguments)
        command += L' ' + quoted(boost::nowide::widen(argument));

    // Suspended until it sits in the job, so there is no moment in which it could outlive us.
    constexpr DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT;
    PROCESS_INFORMATION info{};
    if (!::CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, flags, nullptr, nullptr, &startup.StartupInfo, &info)) {
        result.start_error = windows_error();
        return result;
    }
    UniqueHandle process(info.hProcess), main_thread(info.hThread);
    if (!::AssignProcessToJobObject(job.get(), process.get())) {
        result.start_error = windows_error();
        ::TerminateProcess(process.get(), 1);
        return result;
    }
    ::ResumeThread(main_thread.get());
    out_write.reset();
    result.started = true;

    std::vector<char> chunk(READ_CHUNK);
    while (::WaitForSingleObject(process.get(), CHILD_POLL_MS) == WAIT_TIMEOUT) {
        if (cancelled.load()) {
            ::TerminateJobObject(job.get(), 1);
            // The caller deletes the folder next, which fails while the child still has files open.
            ::WaitForSingleObject(process.get(), INFINITE);
            return result;
        }
        drain(out_read.get(), chunk, output);
    }
    drain(out_read.get(), chunk, output);

    DWORD code = 0;
    ::GetExitCodeProcess(process.get(), &code);
    result.exit_code = int(code);
    return result;
}

#else

namespace bp = boost::process;

constexpr int CHILD_NICENESS = 10;

// Unlike on Windows, a child here keeps going to the end of its slice if this app crashes.
ChildResult run_child(const std::string& exe_path, const std::vector<std::string>& arguments, const fs::path& stderr_path,
                      LogReader& output, const std::atomic<bool>& cancelled)
{
    ChildResult result;
    try {
        bp::pipe  out;
        bp::group group;
        bp::child child(exe_path, bp::args(arguments), bp::std_in < bp::null, bp::std_out > out, bp::std_err > stderr_path.string(), group);
        ::setpriority(PRIO_PROCESS, id_t(child.id()), CHILD_NICENESS);
        // Our copy of the write end would keep the pipe open after the child is gone.
        ::close(out.native_sink());
        out.assign_sink(-1);
        result.started = true;

        std::vector<char> chunk(READ_CHUNK);
        for (;;) {
            if (cancelled.load()) {
                std::error_code ec;
                group.terminate(ec);
                child.wait(ec);
                return result;
            }
            pollfd source{out.native_source(), POLLIN, 0};
            if (::poll(&source, 1, CHILD_POLL_MS) <= 0)
                continue;
            const ssize_t read = ::read(out.native_source(), chunk.data(), chunk.size());
            if (read <= 0)
                break;
            output.feed(chunk.data(), size_t(read));
        }
        child.wait();
        // Only the low byte of the negative CLI_* codes makes it through.
        result.exit_code = child.exit_code() > 127 ? child.exit_code() - 256 : child.exit_code();
    } catch (const std::exception& ex) {
        result.start_error = ex.what();
    }
    return result;
}

#endif

// What the child had to say at the end of its error output, without the profile warnings.
std::string last_words(const fs::path& stderr_path)
{
    boost::nowide::ifstream in(stderr_path.string(), std::ios::binary | std::ios::ate);
    if (!in)
        return {};
    const std::streamoff size = in.tellg();
    in.seekg(std::max<std::streamoff>(0, size - std::streamoff(MAX_ERROR_TAIL)));

    std::string text, line;
    while (std::getline(in, line)) {
        boost::trim(line);
        if (line.empty() || boost::istarts_with(line, "warning") || boost::starts_with(line, "["))
            continue;
        if (!text.empty())
            text += ' ';
        text += line;
    }
    if (text.size() > MAX_ERROR_SHOWN) {
        text.resize(MAX_ERROR_SHOWN);
        // Don't leave half a character behind, the page would refuse the whole message.
        while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80)
            text.pop_back();
        if (!text.empty() && (static_cast<unsigned char>(text.back()) & 0x80) != 0)
            text.pop_back();
        text += "...";
    }
    return text;
}

std::string explain(int exit_code, const std::string& detail, const std::string& conflict)
{
    switch (exit_code) {
    case CLI_OUT_OF_MEMORY: return "There wasn't enough memory to slice this plate. Close some programs or slice for one printer at a time.";
    case CLI_3MF_NOT_SUPPORT_MACHINE_CHANGE:
    case CLI_3MF_NEW_MACHINE_NOT_SUPPORTED: return "This project can't be switched to that printer.";
    case CLI_PROCESS_NOT_COMPATIBLE: return "The print profile doesn't fit this printer. Pick another print profile in Prepare.";
    case CLI_POSTPROCESS_NOT_SUPPORTED: return "The print profile uses post-processing scripts, which can't run here.";
    case CLI_NO_SUITABLE_OBJECTS:
    case CLI_NO_SUITABLE_OBJECTS_AFTER_SKIP: return "Nothing on this plate fits this printer's bed.";
    case CLI_OBJECTS_PARTLY_INSIDE: return "Part of the plate hangs over the edge of this printer's bed.";
    case CLI_FILAMENT_NOT_MATCH_BED_TYPE: return "One of the filaments doesn't work with this printer's build plate.";
    case CLI_FILAMENTS_DIFFERENT_TEMP: return "The filaments on this plate need temperatures too far apart to print together.";
    case CLI_OBJECT_COLLISION_IN_SEQ_PRINT:
    case CLI_OBJECT_COLLISION_IN_LAYER_PRINT:
        if (detail.find("exclusion area") != std::string::npos)
            return "A part covers the corner this printer needs free, and the plate has no room to move it.";
        return "The objects are too close together for this printer's print head.";
    case CLI_FILAMENT_CAN_NOT_MAP: return "A part is where the nozzle with its filament can't reach. Move it closer to the middle of the plate.";
    case CLI_ONLY_ONE_TPU_SUPPORTED:
    case CLI_FILAMENTS_NOT_SUPPORTED_BY_EXTRUDER:
    case CLI_MIXED_FILAMENT_INVALID: return "This printer can't print that mix of filaments.";
    case CLI_GCODE_PATH_CONFLICTS:
        return conflict.empty() ? "Two objects, their supports or the prime tower would print into each other. Move them further apart." : conflict;
    case CLI_GCODE_PATH_IN_UNPRINTABLE_AREA: return "Part of the print lands where this printer can't reach.";
    default: break;
    }
    // Validation and slicing failures come with a sentence that was already written for people.
    if (!detail.empty())
        return detail;
    return "The slicer stopped unexpectedly (code " + std::to_string(exit_code) + ").";
}

} // namespace

std::vector<std::string> slice_arguments(const SliceRequest& request)
{
    std::vector<std::string> filaments, colors;
    for (const std::string& path : request.filament_jsons) {
        filaments.push_back(forward_slashes(path));
        colors.push_back(first_text(read_preset(path), "filament_colour"));
    }
    const std::string bed_type = first_text(read_preset(request.process_json), "curr_bed_type");

    std::vector<std::string> arguments{
        "--load-settings", escape_strings_cstyle(std::vector<std::string>{forward_slashes(request.machine_json), forward_slashes(request.process_json)}),
        "--load-filaments", escape_strings_cstyle(filaments),
        "--slice", std::to_string(request.plate),
        "--outputdir", forward_slashes(request.work_dir),
        "--export-3mf", GCODE_3MF_NAME, // relative to --outputdir
        "--min-save=1",
        // The command line refuses any project with post-processing scripts, even when the
        // profile we load has none. It never runs scripts, so nothing is skipped by this.
        "--normative-check=0",
        "--export-statistics=1", // for read_waste()
        "--debug", std::to_string(CHILD_LOG_LEVEL),
    };
    // With the same filament profile in every slot the command line takes the plate for a single
    // filament print and drops the prime tower, unless it is told the colours.
    if (!colors.empty() && std::none_of(colors.begin(), colors.end(), [](const std::string& color) { return color.empty(); })) {
        arguments.emplace_back("--filament-colour");
        arguments.push_back(escape_strings_cstyle(colors));
    }
    if (!request.heads.empty()) {
        std::string heads;
        for (const int head : request.heads)
            heads += (heads.empty() ? "" : ",") + std::to_string(head);
        arguments.insert(arguments.end(), {"--filament-map-mode", "Manual", "--filament-map", heads});
    }
    // Only the command line beats a build plate that was picked for the plate itself.
    if (!bed_type.empty())
        arguments.push_back("--curr-bed-type=" + bed_type);
    arguments.push_back(forward_slashes(request.project_path));
    return arguments;
}

bool read_slice_info(const std::string& gcode_3mf_path, int plate, SliceOutput& output)
{
    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    if (!open_zip_reader(&archive, gcode_3mf_path))
        return false;

    std::string              xml;
    mz_zip_archive_file_stat stat;
    const int                entry = mz_zip_reader_locate_file(&archive, SLICE_INFO_PATH, nullptr, 0);
    if (entry >= 0 && mz_zip_reader_file_stat(&archive, mz_uint(entry), &stat) && stat.m_uncomp_size <= MAX_SLICE_INFO_SIZE) {
        xml.resize(size_t(stat.m_uncomp_size));
        if (!mz_zip_reader_extract_to_mem(&archive, mz_uint(entry), xml.data(), xml.size(), 0))
            xml.clear();
    }
    close_zip_reader(&archive);
    if (xml.empty())
        return false;

    namespace pt = boost::property_tree;
    try {
        std::istringstream in(xml);
        pt::ptree          root;
        pt::read_xml(in, root);
        for (const auto& [tag, node] : root.get_child("config")) {
            if (tag != "plate")
                continue;
            int                          index = 0, seconds = 0;
            double                       grams = 0;
            std::vector<ProjectFilament> filaments;
            std::vector<int>             heads; // by project filament, the slicer's numbers
            std::vector<NozzleGroup>     groups;
            for (const auto& [child_tag, child] : node) {
                if (child_tag == "metadata") {
                    const std::string key = child.get("<xmlattr>.key", std::string());
                    if (key == "index")
                        index = child.get("<xmlattr>.value", 0);
                    else if (key == "prediction")
                        seconds = int(child.get("<xmlattr>.value", 0.0));
                    else if (key == "weight")
                        grams = child.get("<xmlattr>.value", 0.0);
                    else if (key == "filament_maps") {
                        std::istringstream list(child.get("<xmlattr>.value", std::string()));
                        for (int head = 0; list >> head;)
                            heads.push_back(head);
                    }
                } else if (child_tag == "nozzle") {
                    groups.push_back({child.get("<xmlattr>.id", 0), child.get("<xmlattr>.extruder_id", 0),
                                      child.get("<xmlattr>.nozzle_diameter", std::string()), child.get("<xmlattr>.volume_type", std::string())});
                } else if (child_tag == "filament") {
                    ProjectFilament filament;
                    filament.index    = child.get("<xmlattr>.id", 0) - 1; // counted from 1 in here
                    filament.material = child.get("<xmlattr>.type", std::string());
                    filament.color    = normalize_color(child.get("<xmlattr>.color", std::string()));
                    filament.grams    = child.get("<xmlattr>.used_g", 0.0);
                    filament.nozzle_group = child.get("<xmlattr>.group_id", -1); // a list of several isn't a number, so that stays -1
                    if (filament.index >= 0)
                        filaments.push_back(std::move(filament));
                }
            }
            if (index != plate)
                continue;
            for (ProjectFilament& filament : filaments)
                if (std::size_t(filament.index) < heads.size())
                    filament.head = head_from_slicer(heads[std::size_t(filament.index)]);
            output.filaments     = std::move(filaments);
            output.nozzle_groups = std::move(groups);
            output.seconds   = seconds;
            output.grams     = grams;
            return true;
        }
    } catch (const pt::ptree_error& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: can't read the slice info: " << ex.what();
    }
    return false;
}

bool read_waste(const std::string& statistics_path, SliceOutput& output)
{
    using nlohmann::json;
    boost::nowide::ifstream in(statistics_path);
    if (!in)
        return false;
    // These two have an entry for every layer and object, and only the totals are needed here.
    const auto wanted = [](int depth, json::parse_event_t event, json& parsed) {
        if (event != json::parse_event_t::key || depth != 1)
            return true;
        const std::string key = parsed.get<std::string>();
        return key != "layers" && key != "objects";
    };
    try {
        const json statistics = json::parse(in, wanted);
        const json& summary   = statistics.at("summary");
        double      waste     = 0;
        for (const json& filament : summary.at("filaments"))
            waste += filament.at("prime_tower").at("weight").get<double>() + filament.at("flush").at("weight").get<double>();
        output.filament_changes = summary.at("filament_changes").get<int>();
        output.waste_grams      = waste;
        return true;
    } catch (const json::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: can't read the slice statistics: " << ex.what();
        return false;
    }
}

std::string read_warning(const std::string& log_line)
{
    for (const char* mark : WARNING_MARKS) {
        const size_t at = log_line.find(mark);
        if (at == std::string::npos)
            continue;
        std::string text = log_line.substr(at + std::strlen(mark));
        if (const size_t end = text.rfind(NO_CHECK_MARK); end != std::string::npos)
            text.resize(end);
        // read_unprimed() has the numbers of this one, and the page words it with them.
        if (text.find(UNPRIMED_TEXT) != std::string::npos)
            return {};
        return boost::trim_copy(text);
    }
    return {};
}

std::string on_one_line(std::string text)
{
    std::replace_if(text.begin(), text.end(), [](char c) { return c == '\n' || c == '\r'; }, ' ');
    return text;
}

std::string read_conflict(const std::string& log_line)
{
    const size_t at = log_line.find(CONFLICT_MARK);
    if (at == std::string::npos)
        return {};
    const std::string names = boost::trim_copy(log_line.substr(at + std::strlen(CONFLICT_MARK)));
    if (boost::starts_with(names, TOWER_NAME))
        return "The prime tower and " + names.substr(std::strlen(TOWER_NAME)) + " would print into each other. Move them further apart.";
    // Trees grow without looking at the part next door, so parts with a gap between them can still end up here.
    return names + " would print into each other, or their supports would. Move them further apart.";
}

bool was_said(std::istream& child_errors, const char* mark)
{
    child_errors.clear();
    child_errors.seekg(0);
    for (std::string line; std::getline(child_errors, line);)
        if (boost::starts_with(line, mark))
            return true;
    return false;
}

std::string read_out_of_reach(std::istream& child_errors)
{
    child_errors.clear();
    child_errors.seekg(0);
    for (std::string line; std::getline(child_errors, line);)
        if (boost::starts_with(line, OUT_OF_REACH_MARK))
            return boost::trim_copy(line.substr(std::strlen(OUT_OF_REACH_MARK)));
    return {};
}

UnprimedChanges read_unprimed(std::istream& child_errors)
{
    UnprimedChanges found;
    child_errors.clear();
    child_errors.seekg(0);
    for (std::string line; std::getline(child_errors, line);)
        if (boost::starts_with(line, UNPRIMED_MARK)) {
            std::istringstream numbers(line.substr(std::strlen(UNPRIMED_MARK)));
            UnprimedChanges    said;
            if (numbers >> said.unprimed >> said.swaps && said.unprimed >= 0 && said.swaps >= said.unprimed)
                found = said;
        }
    return found;
}

bool may_start_slice(std::size_t running, const std::optional<std::uint64_t>& free_memory)
{
    if (running == 0)
        return true; // with too little memory even for one, the slicer says so itself
    return running < MAX_SLICES && (!free_memory || *free_memory >= SECOND_SLICE_MEMORY);
}

SliceOutput run_slice(const std::string& exe_path, const SliceRequest& request, const std::function<void(double)>& progress,
                      const std::atomic<bool>& cancelled)
{
    SliceOutput output;
    try {
        const fs::path work_dir(request.work_dir);
        const fs::path stderr_path = work_dir / STDERR_NAME;

        LogReader         reader(progress);
        const ChildResult child = run_child(exe_path, slice_arguments(request), stderr_path, reader, cancelled);
        if (cancelled.load()) {
            output.error = "Cancelled.";
            return output;
        }
        if (!child.started) {
            BOOST_LOG_TRIVIAL(error) << "Fleet: the slicer didn't start: " << child.start_error;
            output.error = "The slicer couldn't be started (" + child.start_error + ").";
            return output;
        }
        if (child.exit_code != CLI_SUCCESS) {
            const std::string detail = last_words(stderr_path);
            BOOST_LOG_TRIVIAL(error) << "Fleet: slicing ended with code " << child.exit_code << ": " << detail;
            boost::nowide::ifstream child_errors(stderr_path.string());
            const std::string       out_of_reach = read_out_of_reach(child_errors);
            output.error = out_of_reach.empty() ? explain(child.exit_code, detail, reader.conflict()) : out_of_reach;
            return output;
        }

        const fs::path gcode     = work_dir / ("plate_" + std::to_string(request.plate) + ".gcode");
        const fs::path gcode_3mf = work_dir / GCODE_3MF_NAME;
        if (!fs::exists(gcode) || !fs::exists(gcode_3mf) || !read_slice_info(gcode_3mf.string(), request.plate, output)) {
            output.error = "The slicer finished but left no usable G-code behind.";
            return output;
        }
        if (!read_waste(gcode_statistics_path(gcode.string()), output))
            BOOST_LOG_TRIVIAL(warning) << "Fleet: no figures about the waste of this slice";
        output.warnings       = reader.warnings();
        output.gcode_path     = gcode.string();
        output.layers         = LayerMap::read_gcode(output.gcode_path);
        output.tower          = trace_tower(output.gcode_path);
        boost::nowide::ifstream child_errors(stderr_path.string());
        output.tower_moved    = was_said(child_errors, TOWER_MOVED_MARK);
        output.parts_moved    = was_said(child_errors, PARTS_MOVED_MARK);
        output.unprimed       = read_unprimed(child_errors);
        output.gcode_3mf_path = gcode_3mf.string();
        output.ok             = true;
        if (progress)
            progress(1.0);
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Fleet: slicing failed: " << ex.what();
        output.error = std::string("Slicing failed: ") + ex.what();
    }
    return output;
}

bool run_project_drawing(const std::string& exe_path, const std::string& project_path, const std::string& folder, const std::atomic<bool>& cancelled)
{
    const fs::path stderr_path = folder + ".log";
    try {
        fs::create_directories(stderr_path.parent_path());
        const std::function<void(double)> nobody;
        LogReader                         nothing(nobody);
        const ChildResult child = run_child(exe_path, {DRAW_PROJECT_OPTION, project_path, folder}, stderr_path, nothing, cancelled);
        const bool        ok    = child.started && child.exit_code == CLI_SUCCESS;
        if (!ok && !cancelled.load())
            BOOST_LOG_TRIVIAL(warning) << "Fleet: a project couldn't be drawn: " << (child.started ? last_words(stderr_path) : child.start_error);
        boost::system::error_code ec;
        fs::remove(stderr_path, ec);
        return ok;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Fleet: a project couldn't be drawn: " << ex.what();
        return false;
    }
}

} // namespace Slic3r::Fleet
