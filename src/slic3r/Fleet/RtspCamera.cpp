#include "RtspCamera.hpp"

#include "VideoFrame.hpp"

#include <array>
#include <optional>

extern "C" {
#include <libavformat/avformat.h>
}

namespace Slic3r::Fleet {

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::seconds CONNECT_LIMIT{12};
constexpr std::chrono::seconds PICTURE_LIMIT{15}; // the first keyframe can take a few seconds

struct CloseInput { void operator()(AVFormatContext* f) const { avformat_close_input(&f); } };

struct Patience
{
    const std::atomic<bool>& stop;
    Clock::time_point        until;

    bool is_over() const { return stop.load() || Clock::now() >= until; }
    static int ask(void* self) { return static_cast<const Patience*>(self)->is_over() ? 1 : 0; }
};

std::string words(int error)
{
    std::array<char, AV_ERROR_MAX_STRING_SIZE> text{};
    return av_strerror(error, text.data(), text.size()) == 0 ? text.data() : "error " + std::to_string(error);
}

} // namespace

std::string watch_rtsp(const RtspSource& source, int most_width, std::chrono::milliseconds interval, const std::atomic<bool>& stop,
                       const std::function<bool(const Picture&)>& on_picture)
{
    Patience         patience{stop, Clock::now() + CONNECT_LIMIT};
    AVFormatContext* opening = avformat_alloc_context();
    if (opening == nullptr)
        return "out of memory";
    opening->interrupt_callback = {&Patience::ask, &patience};

    const std::string url = "rtsps://" + source.user + ":" + source.password + "@" + source.host + ":" + std::to_string(source.port) + source.path;
    AVDictionary*     options = nullptr;
    av_dict_set(&options, "rtsp_transport", "tcp", 0);
    const int opened = avformat_open_input(&opening, url.c_str(), nullptr, &options); // frees `opening` when it fails
    av_dict_free(&options);
    if (opened < 0)
        return stop.load() ? std::string() : patience.is_over() ? "it didn't answer" : words(opened);
    const std::unique_ptr<AVFormatContext, CloseInput> input(opening);

    // The stream's description already has all the decoder needs. avformat_find_stream_info() would first watch for seconds.
    int video = -1;
    for (unsigned i = 0; i < input->nb_streams && video < 0; ++i)
        if (input->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
            video = int(i);
    const AVCodec* decoder = video < 0 ? nullptr : avcodec_find_decoder(input->streams[video]->codecpar->codec_id);
    const Codec    codec(decoder != nullptr ? avcodec_alloc_context3(decoder) : nullptr);
    const Frame    frame(av_frame_alloc());
    const Packet   packet(av_packet_alloc());
    if (codec == nullptr || frame == nullptr || packet == nullptr)
        return "it sends no video we can read";
    if (avcodec_parameters_to_context(codec.get(), input->streams[video]->codecpar) < 0)
        return "its video settings make no sense";
    codec->thread_count = 1;
    codec->flags |= AV_CODEC_FLAG_LOW_DELAY;
    if (avcodec_open2(codec.get(), decoder, nullptr) < 0)
        return "its video can't be decoded";

    bool                             had_keyframe = false;
    std::optional<Clock::time_point> last_shown;
    Picture                          picture;
    patience.until = Clock::now() + PICTURE_LIMIT;
    while (!stop.load()) {
        const int read = av_read_frame(input.get(), packet.get());
        if (read < 0)
            return stop.load() ? std::string() : patience.is_over() ? "no picture came" : words(read);
        const bool is_ours = packet->stream_index == video;
        const int  sent    = is_ours ? avcodec_send_packet(codec.get(), packet.get()) : 0;
        av_packet_unref(packet.get());
        if (patience.is_over()) // sound or broken video can keep the line busy for good
            return stop.load() ? std::string() : "no picture came";
        if (!is_ours || sent < 0)
            continue;
        while (avcodec_receive_frame(codec.get(), frame.get()) >= 0) {
            had_keyframe = had_keyframe || (frame->flags & AV_FRAME_FLAG_KEY) != 0;
            if (!had_keyframe || !is_whole(*frame))
                continue;
            const auto now = Clock::now();
            patience.until = now + PICTURE_LIMIT;
            if (last_shown && now - *last_shown < interval)
                continue;
            if (!to_rgb(*frame, picture, most_width))
                continue;
            last_shown = now;
            if (!on_picture(picture))
                return {};
        }
    }
    return {};
}

} // namespace Slic3r::Fleet
