#include "StillCamera.hpp"

#include "PrinterLink.hpp"
#include "VideoFrame.hpp"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <utility>

#include <boost/log/trivial.hpp>

#include <curl/curl.h>
#include <rtc/rtc.hpp>

namespace Slic3r::Fleet {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

namespace {

constexpr auto   CONNECT_LIMIT    = 12s;
constexpr auto   PICTURE_LIMIT    = 8s;
constexpr auto   STALE_AFTER      = 15s; // an older keyframe says nothing about now
constexpr auto   CANCEL_CHECK     = 100ms;
constexpr int    TRIES            = 3; // on a busy network every other picture of a K2 comes damaged
constexpr int    H264_PAYLOAD     = 96;
constexpr size_t MAX_STREAM_BYTES = 8 * 1024 * 1024;

struct FreeCurl   { void operator()(CURL* c) const { curl_easy_cleanup(c); } };

bool decode_one(AVCodecID id, const std::string& data, Picture& picture)
{
    const AVCodec* decoder = avcodec_find_decoder(id);
    const Codec    codec(decoder != nullptr ? avcodec_alloc_context3(decoder) : nullptr);
    const Frame    frame(av_frame_alloc());
    const Packet   packet(av_packet_alloc());
    if (codec == nullptr || frame == nullptr || packet == nullptr || data.empty())
        return false;
    codec->thread_count = 1;
    if (avcodec_open2(codec.get(), decoder, nullptr) < 0 || av_new_packet(packet.get(), int(data.size())) < 0)
        return false;
    std::memcpy(packet->data, data.data(), data.size());
    // The null packet says nothing follows, so the decoder doesn't hold the picture back.
    if (avcodec_send_packet(codec.get(), packet.get()) < 0 || avcodec_send_packet(codec.get(), nullptr) < 0)
        return false;
    if (avcodec_receive_frame(codec.get(), frame.get()) < 0)
        return false;
    return is_whole(*frame) && to_rgb(*frame, picture);
}

// Calls fn(type, start, end) for every unit, the start code included.
template<class Fn> void each_nal_unit(const std::string& frame, Fn fn)
{
    static const std::string START("\0\0\1", 3);
    size_t code = frame.find(START);
    while (code != std::string::npos) {
        const size_t body  = code + START.size();
        const size_t next  = frame.find(START, body);
        const size_t end   = next == std::string::npos ? frame.size() : next;
        constexpr int TYPE_BITS = 0x1f;
        if (body < end)
            fn(int(uint8_t(frame[body]) & TYPE_BITS), code, end);
        code = next;
    }
}

// ---- K2 -----------------------------------------------------------------------------------------------------

class WebRtcStills : public StillCamera
{
public:
    explicit WebRtcStills(std::shared_ptr<PrinterLink> link) : m_link(std::move(link)) {}
    ~WebRtcStills() override { hang_up(); }

    bool take(Picture& picture, std::string& error, const std::atomic<bool>& cancelled) override
    {
        try {
            if (!is_connected()) {
                hang_up();
                if (!connect(error, cancelled)) {
                    hang_up();
                    return false;
                }
            }
            for (int i = 0; i < TRIES; ++i) {
                const auto  asked = Clock::now();
                std::string keyframe;
                m_track->requestKeyframe();
                {
                    std::unique_lock<std::mutex> lock(m_inbox->mutex);
                    wait(lock, *m_inbox, PICTURE_LIMIT, cancelled, [&]() { return m_inbox->arrived >= asked; });
                    if (!m_inbox->keyframe.empty() && Clock::now() - m_inbox->arrived < STALE_AFTER)
                        keyframe = m_inbox->keyframe;
                }
                if (cancelled)
                    return false;
                if (keyframe.empty()) {
                    hang_up(); // start over next time
                    error = "the camera sent no picture";
                    return false;
                }
                if (decode_h264(keyframe, picture))
                    return true;
            }
            error = "the camera's pictures arrive damaged";
            return false;
        } catch (const std::exception& ex) {
            hang_up();
            error = ex.what();
            return false;
        }
    }

private:
    // Shared with the callbacks, which can still be running when this camera is gone.
    struct Inbox
    {
        std::mutex              mutex;
        std::condition_variable changed;
        KeyframeCollector       collector;
        std::string             keyframe;
        Clock::time_point       arrived{};
        bool                    gathered = false, connected = false, broken = false;
    };

    template<class Ready>
    static bool wait(std::unique_lock<std::mutex>& lock, Inbox& inbox, Clock::duration limit, const std::atomic<bool>& cancelled, Ready ready)
    {
        const auto until = Clock::now() + limit;
        while (!ready() && !inbox.broken && !cancelled && Clock::now() < until)
            inbox.changed.wait_for(lock, CANCEL_CHECK);
        return ready();
    }

    bool is_connected() const
    {
        if (m_peer == nullptr)
            return false;
        std::lock_guard<std::mutex> lock(m_inbox->mutex);
        return m_inbox->connected && !m_inbox->broken;
    }

    bool connect(std::string& error, const std::atomic<bool>& cancelled)
    {
        m_inbox = std::make_shared<Inbox>();
        m_peer  = std::make_shared<rtc::PeerConnection>();
        m_peer->onGatheringStateChange([inbox = m_inbox](rtc::PeerConnection::GatheringState state) {
            std::lock_guard<std::mutex> lock(inbox->mutex);
            inbox->gathered = state == rtc::PeerConnection::GatheringState::Complete;
            inbox->changed.notify_all();
        });
        m_peer->onStateChange([inbox = m_inbox](rtc::PeerConnection::State state) {
            using State = rtc::PeerConnection::State;
            std::lock_guard<std::mutex> lock(inbox->mutex);
            inbox->connected = state == State::Connected;
            inbox->broken    = inbox->broken || state == State::Disconnected || state == State::Failed || state == State::Closed;
            inbox->changed.notify_all();
        });

        rtc::Description::Video video("0", rtc::Description::Direction::RecvOnly);
        video.addH264Codec(H264_PAYLOAD);
        m_track = m_peer->addTrack(video);
        m_track->setMediaHandler(std::make_shared<rtc::H264RtpDepacketizer>());
        m_track->chainMediaHandler(std::make_shared<rtc::RtcpReceivingSession>());
        m_track->onFrame([inbox = m_inbox](rtc::binary data, rtc::FrameInfo) {
            const std::string           frame(reinterpret_cast<const char*>(data.data()), data.size());
            std::lock_guard<std::mutex> lock(inbox->mutex);
            if (inbox->collector.add(frame, inbox->keyframe)) {
                inbox->arrived = Clock::now();
                inbox->changed.notify_all();
            }
        });
        m_peer->setLocalDescription(rtc::Description::Type::Offer);

        std::unique_lock<std::mutex> lock(m_inbox->mutex);
        if (!wait(lock, *m_inbox, CONNECT_LIMIT, cancelled, [this]() { return m_inbox->gathered; })) {
            error = "this PC found no way to the camera";
            return false;
        }
        lock.unlock();
        const std::optional<rtc::Description> offer = m_peer->localDescription();
        std::string                           answer;
        const Result                          result = offer ? m_link->camera_answer(std::string(*offer), answer, cancelled) :
                                                               Result::failure("the offer is missing");
        if (!result.ok) {
            error = result.error;
            return false;
        }
        m_peer->setRemoteDescription(rtc::Description(answer, rtc::Description::Type::Answer));
        lock.lock();
        if (!wait(lock, *m_inbox, CONNECT_LIMIT, cancelled, [this]() { return m_inbox->connected; })) {
            error = "the camera didn't connect";
            return false;
        }
        return true;
    }

    void hang_up()
    {
        if (m_track != nullptr)
            m_track->resetCallbacks();
        if (m_peer != nullptr) {
            m_peer->resetCallbacks();
            m_peer->close();
        }
        m_track.reset();
        m_peer.reset();
    }

    std::shared_ptr<PrinterLink>         m_link;
    std::shared_ptr<Inbox>               m_inbox;
    std::shared_ptr<rtc::PeerConnection> m_peer;
    std::shared_ptr<rtc::Track>          m_track;
};

// ---- Cameras that send one JPEG after the other -------------------------------------------------------------

class MjpegStills : public StillCamera
{
public:
    explicit MjpegStills(std::shared_ptr<PrinterLink> link) : m_link(std::move(link)) {}

    // Connects anew for every picture. Small cameras only serve a viewer or two, and one that stays would take
    // the place of somebody who wants to look.
    bool take(Picture& picture, std::string& error, const std::atomic<bool>& cancelled) override
    {
        const CameraInfo camera = m_link->camera(); // asked again each time, the printer can get a new address
        Download         download{&cancelled};
        const std::unique_ptr<CURL, FreeCurl> curl(curl_easy_init());
        if (curl == nullptr || camera.kind != CameraKind::Mjpeg) {
            error = "there is no camera to read";
            return false;
        }
        curl_easy_setopt(curl.get(), CURLOPT_URL, camera.url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_PROXY, ""); // the printer is in this house
        curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 4000L);
        curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, long(std::chrono::milliseconds(PICTURE_LIMIT).count()));
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &Download::on_data);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &download);
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, &Download::on_progress);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &download);
        const CURLcode code = curl_easy_perform(curl.get());
        if (download.jpeg.empty()) {
            error = std::string("the camera didn't send a picture: ") + curl_easy_strerror(code);
            return false;
        }
        if (decode_jpeg(download.jpeg, picture))
            return true;
        error = "the camera's picture can't be read";
        return false;
    }

private:
    struct Download
    {
        const std::atomic<bool>* cancelled;
        std::string              stream, jpeg;

        // Anything but the full size ends the download, which is what we want after one picture.
        static size_t on_data(char* data, size_t size, size_t count, void* user)
        {
            Download& self = *static_cast<Download*>(user);
            self.stream.append(data, size * count);
            self.jpeg = first_jpeg(self.stream);
            return self.jpeg.empty() && !*self.cancelled && self.stream.size() < MAX_STREAM_BYTES ? size * count : 0;
        }
        static int on_progress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
        {
            return *static_cast<Download*>(user)->cancelled ? 1 : 0;
        }
    };

    std::shared_ptr<PrinterLink> m_link;
};

// ---- P1S ----------------------------------------------------------------------------------------------------

class FrameStills : public StillCamera
{
public:
    explicit FrameStills(std::shared_ptr<PrinterLink> link) : m_link(std::move(link)) {}

    bool take(Picture& picture, std::string& error, const std::atomic<bool>& cancelled) override
    {
        const std::string jpeg = m_link->single_frame(cancelled);
        if (jpeg.empty())
            error = "the camera didn't send a picture";
        else if (decode_jpeg(jpeg, picture))
            return true;
        else
            error = "the camera's picture can't be read";
        return false;
    }

private:
    std::shared_ptr<PrinterLink> m_link;
};

} // namespace

bool KeyframeCollector::add(const std::string& frame, std::string& keyframe)
{
    constexpr int NAL_KEYFRAME = 5, NAL_SPS = 7, NAL_PPS = 8;
    bool          is_keyframe  = false;
    std::string   picture;
    each_nal_unit(frame, [&](int type, size_t start, size_t end) {
        std::string unit = frame.substr(start, end - start);
        if (type == NAL_SPS)
            m_sps = std::move(unit);
        else if (type == NAL_PPS)
            m_pps = std::move(unit);
        else if (type == NAL_KEYFRAME) {
            is_keyframe = true;
            picture += unit;
        }
    });
    if (!is_keyframe || m_sps.empty() || m_pps.empty())
        return false;
    keyframe = m_sps + m_pps + picture;
    return true;
}

bool decode_h264(const std::string& keyframe, Picture& picture) { return decode_one(AV_CODEC_ID_H264, keyframe, picture); }
bool decode_jpeg(const std::string& jpeg, Picture& picture) { return decode_one(AV_CODEC_ID_MJPEG, jpeg, picture); }

// The end mark can't appear inside the picture data, but it does in a thumbnail in the header. The cameras we
// have don't send thumbnails.
std::string first_jpeg(const std::string& stream)
{
    const size_t start = stream.find("\xff\xd8\xff");
    const size_t end   = start == std::string::npos ? start : stream.find("\xff\xd9", start);
    return end == std::string::npos ? std::string() : stream.substr(start, end + 2 - start);
}

std::unique_ptr<StillCamera> make_still_camera(std::shared_ptr<PrinterLink> link)
{
    if (link == nullptr)
        return nullptr;
    switch (link->camera().kind) {
    case CameraKind::WebRtc: return std::make_unique<WebRtcStills>(std::move(link));
    case CameraKind::Mjpeg: return std::make_unique<MjpegStills>(std::move(link));
    case CameraKind::Frames: return std::make_unique<FrameStills>(std::move(link));
    case CameraKind::None: break;
    }
    return nullptr;
}

} // namespace Slic3r::Fleet
