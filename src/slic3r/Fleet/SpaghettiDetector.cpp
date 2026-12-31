#include "SpaghettiDetector.hpp"

#include <onnxruntime/onnxruntime_c_api.h>

#include <algorithm>
#include <array>
#include <cmath>

#include <boost/filesystem/path.hpp>

#ifdef _WIN32
#include <windows.h>
#endif

namespace Slic3r::Fleet {

namespace {

constexpr int    MODEL_SIDE     = 416;
constexpr double MIN_CONFIDENCE = 0.08;
constexpr double SAME_STRAND    = 0.45; // overlap by which two boxes are one find
// The squares have to overlap, or a tangle on the seam is only ever seen in halves.
constexpr double SQUARE_STEP    = 0.75;
constexpr double WIDE_ENOUGH    = 1.4; // a picture that is nearly square is seen well enough as it is
constexpr int    THREADS        = 2;    // a picture takes 50 ms with two, more would only be felt in a game

double area(const Strand& s) { return std::max(0., s.right - s.left) * std::max(0., s.bottom - s.top); }

double overlap(const Strand& a, const Strand& b)
{
    Strand both;
    both.left         = std::max(a.left, b.left);
    both.top          = std::max(a.top, b.top);
    both.right        = std::min(a.right, b.right);
    both.bottom       = std::min(a.bottom, b.bottom);
    const double common = area(both);
    const double all    = area(a) + area(b) - common;
    return all > 0 ? common / all : 0;
}

} // namespace

// Squeezes the whole picture into the square, as in Obico's own code: the model was trained on such pictures.
std::vector<float> model_input(const Picture& picture, int side)
{
    std::vector<float> input(size_t(3) * side * side);
    const double       step_x = double(picture.width) / side, step_y = double(picture.height) / side;
    for (int y = 0; y < side; ++y) {
        const double at_y = std::clamp((y + 0.5) * step_y - 0.5, 0., picture.height - 1.);
        const int    y0 = int(at_y), y1 = std::min(y0 + 1, picture.height - 1);
        const double down = at_y - y0;
        for (int x = 0; x < side; ++x) {
            const double at_x = std::clamp((x + 0.5) * step_x - 0.5, 0., picture.width - 1.);
            const int    x0 = int(at_x), x1 = std::min(x0 + 1, picture.width - 1);
            const double across = at_x - x0;
            for (int channel = 0; channel < 3; ++channel) {
                const auto pixel = [&](int px, int py) { return double(picture.rgb[(size_t(py) * picture.width + px) * 3 + channel]); };
                const double upper = pixel(x0, y0) + (pixel(x1, y0) - pixel(x0, y0)) * across;
                const double lower = pixel(x0, y1) + (pixel(x1, y1) - pixel(x0, y1)) * across;
                input[(size_t(channel) * side + y) * side + x] = float((upper + (lower - upper) * down) / 255.);
            }
        }
    }
    return input;
}

std::vector<Strand> without_overlaps(std::vector<Strand> strands)
{
    std::sort(strands.begin(), strands.end(), [](const Strand& a, const Strand& b) { return a.confidence > b.confidence; });
    std::vector<Strand> kept;
    for (const Strand& strand : strands)
        if (std::none_of(kept.begin(), kept.end(), [&strand](const Strand& k) { return overlap(k, strand) > SAME_STRAND; }))
            kept.push_back(strand);
    return kept;
}

std::vector<Window> windows_of(int width, int height)
{
    std::vector<Window> windows{{0, 0, width, height}};
    const int           side = height * 3 / 4;
    if (side <= 0 || width <= side * WIDE_ENOUGH)
        return windows;
    const int steps = int(std::ceil((width - side) / (side * SQUARE_STEP)));
    for (int i = 0; i <= steps; ++i)
        windows.push_back({int(std::lround(double(i) * (width - side) / steps)), height - side, side, side});
    return windows;
}

Picture cut_out(const Picture& picture, const Window& window)
{
    Picture part{window.width, window.height, {}};
    part.rgb.reserve(size_t(window.width) * window.height * 3);
    for (int y = window.y; y < window.y + window.height; ++y) {
        const auto row = picture.rgb.begin() + std::ptrdiff_t((size_t(y) * picture.width + window.x) * 3);
        part.rgb.insert(part.rgb.end(), row, row + std::ptrdiff_t(window.width) * 3);
    }
    return part;
}

bool find_closely(StrandFinder& finder, const Picture& picture, std::vector<Strand>& strands, std::string& error)
{
    strands.clear();
    if (picture.width <= 0 || picture.height <= 0 || picture.rgb.size() != size_t(picture.width) * picture.height * 3) {
        error = "the picture is empty";
        return false;
    }
    std::vector<Strand> all;
    for (const Window& window : windows_of(picture.width, picture.height)) {
        std::vector<Strand> found;
        if (!finder.find(cut_out(picture, window), found, error))
            return false;
        for (Strand strand : found) {
            strand.left   = (window.x + strand.left * window.width) / picture.width;
            strand.right  = (window.x + strand.right * window.width) / picture.width;
            strand.top    = (window.y + strand.top * window.height) / picture.height;
            strand.bottom = (window.y + strand.bottom * window.height) / picture.height;
            all.push_back(strand);
        }
    }
    strands = without_overlaps(std::move(all));
    return true;
}

double total_confidence(const std::vector<Strand>& strands)
{
    double sum = 0;
    for (const Strand& strand : strands)
        sum += strand.confidence;
    return sum;
}

#ifdef _WIN32

// The library is loaded by hand from its full path. Windows brings an old one of the same name in System32,
// which an ordinary import could pick up.
struct SpaghettiDetector::Runtime
{
    HMODULE            library = nullptr;
    const OrtApi*      api     = nullptr;
    OrtEnv*            env     = nullptr;
    OrtSessionOptions* options = nullptr;
    OrtSession*        session = nullptr;
    OrtMemoryInfo*     memory  = nullptr;

    Runtime()                          = default;
    Runtime(const Runtime&)            = delete;
    Runtime& operator=(const Runtime&) = delete;

    ~Runtime()
    {
        if (api != nullptr) {
            if (memory != nullptr)
                api->ReleaseMemoryInfo(memory);
            if (session != nullptr)
                api->ReleaseSession(session);
            if (options != nullptr)
                api->ReleaseSessionOptions(options);
            if (env != nullptr)
                api->ReleaseEnv(env);
        }
        if (library != nullptr)
            ::FreeLibrary(library);
    }

    // False with the library's own words in `error`.
    bool ok(OrtStatus* status, std::string& error) const
    {
        if (status == nullptr)
            return true;
        error = api->GetErrorMessage(status);
        api->ReleaseStatus(status);
        return false;
    }

    bool open(const boost::filesystem::path& folder, std::string& error)
    {
        library = ::LoadLibraryExW((folder / "onnxruntime.dll").wstring().c_str(), nullptr,
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (library == nullptr) {
            error = "onnxruntime.dll didn't load, Windows error " + std::to_string(::GetLastError());
            return false;
        }
        using BaseFn    = const OrtApiBase*(ORT_API_CALL*) ();
        const auto base = reinterpret_cast<BaseFn>(::GetProcAddress(library, "OrtGetApiBase"));
        api             = base != nullptr ? base()->GetApi(ORT_API_VERSION) : nullptr;
        if (api == nullptr) {
            error = "onnxruntime.dll is the wrong version";
            return false;
        }
        return ok(api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "maelstrom", &env), error) && ok(api->DisableTelemetryEvents(env), error) &&
               ok(api->CreateSessionOptions(&options), error) && ok(api->SetIntraOpNumThreads(options, THREADS), error) &&
               // Otherwise its threads keep a core busy between the pictures.
               ok(api->AddSessionConfigEntry(options, "session.intra_op.allow_spinning", "0"), error) &&
               ok(api->CreateSession(env, (folder / "spaghetti.onnx").wstring().c_str(), options, &session), error) &&
               ok(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memory), error);
    }

    bool run(std::vector<float>& input, std::vector<Strand>& strands, std::string& error) const
    {
        const std::array<int64_t, 4> shape{1, 3, MODEL_SIDE, MODEL_SIDE};
        OrtValue*                    picture = nullptr;
        if (!ok(api->CreateTensorWithDataAsOrtValue(memory, input.data(), input.size() * sizeof(float), shape.data(), shape.size(),
                                                    ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &picture),
                error))
            return false;
        const char* const        in_name     = "input";
        const char* const        out_names[] = {"boxes", "confs"};
        std::array<OrtValue*, 2> found{};
        const OrtValue* const    pictures[] = {picture};
        const bool               ran        = ok(api->Run(session, nullptr, &in_name, pictures, 1, out_names, found.size(), found.data()), error);
        const bool               read       = ran && collect(found[0], found[1], strands, error);
        for (OrtValue* value : found)
            if (value != nullptr)
                api->ReleaseValue(value);
        api->ReleaseValue(picture);
        return read;
    }

    bool count(OrtValue* value, size_t& number, std::string& error) const
    {
        OrtTensorTypeAndShapeInfo* info = nullptr;
        if (!ok(api->GetTensorTypeAndShape(value, &info), error))
            return false;
        const bool counted = ok(api->GetTensorShapeElementCount(info, &number), error);
        api->ReleaseTensorTypeAndShapeInfo(info);
        return counted;
    }

    bool collect(OrtValue* boxes, OrtValue* confidences, std::vector<Strand>& strands, std::string& error) const
    {
        float *box = nullptr, *confidence = nullptr;
        size_t box_numbers = 0, finds = 0;
        if (!ok(api->GetTensorMutableData(boxes, reinterpret_cast<void**>(&box)), error) ||
            !ok(api->GetTensorMutableData(confidences, reinterpret_cast<void**>(&confidence)), error) || !count(boxes, box_numbers, error) ||
            !count(confidences, finds, error))
            return false;
        if (box_numbers != finds * 4) {
            error = "the model answered in a form we don't know";
            return false;
        }
        for (size_t i = 0; i < finds; ++i)
            if (confidence[i] > MIN_CONFIDENCE)
                strands.push_back({box[i * 4], box[i * 4 + 1], box[i * 4 + 2], box[i * 4 + 3], confidence[i]});
        return true;
    }
};

#else

// Only the Windows library is shipped so far.
struct SpaghettiDetector::Runtime
{
    bool open(const boost::filesystem::path&, std::string& error)
    {
        error = "not available on this system";
        return false;
    }
    bool run(std::vector<float>&, std::vector<Strand>&, std::string&) const { return false; }
};

#endif

SpaghettiDetector::SpaghettiDetector(std::unique_ptr<Runtime> runtime) : m_runtime(std::move(runtime)) {}
SpaghettiDetector::~SpaghettiDetector() = default;

std::unique_ptr<SpaghettiDetector> SpaghettiDetector::load(const std::string& folder, std::string& error)
{
    auto runtime = std::make_unique<Runtime>();
    if (!runtime->open(boost::filesystem::path(folder), error))
        return nullptr;
    return std::unique_ptr<SpaghettiDetector>(new SpaghettiDetector(std::move(runtime)));
}

bool SpaghettiDetector::find(const Picture& picture, std::vector<Strand>& strands, std::string& error)
{
    strands.clear();
    if (picture.width <= 0 || picture.height <= 0 || picture.rgb.size() != size_t(picture.width) * picture.height * 3) {
        error = "the picture is empty";
        return false;
    }
    std::vector<float>  input = model_input(picture, MODEL_SIDE);
    std::vector<Strand> all;
    if (!m_runtime->run(input, all, error))
        return false;
    strands = without_overlaps(std::move(all));
    return true;
}

} // namespace Slic3r::Fleet
